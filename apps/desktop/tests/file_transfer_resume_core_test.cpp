#include <file_transfer_core.h>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <future>
#include <iostream>

namespace {
using namespace crossdesk;
using namespace crossdesk::file_transfer;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

const std::string name = "example.bin";
const Verification expected{"transfer-token", "digest", 10};
const auto now = Session::Clock::now();

std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  assert(input);
  return {std::istreambuf_iterator<char>(input), {}};
}

bool Receive(Session& receiver, uint32_t id, uint64_t offset, const std::string& bytes,
             uint64_t total = 10) {
  auto chunk = EncodeFileChunk(id, offset, total, bytes.data(), static_cast<uint32_t>(bytes.size()),
                               &name, offset == 0, offset + bytes.size() == total);
  return receiver.Receive(chunk.data(), chunk.size(), now);
}

bool Verify(const ResumePoint& point) {
  return point.digest == expected.digest && point.offset == point.total &&
         Read(point.partial) == "0123456789";
}

void Reconnect(const fs::path& root) {
  ResumePoint saved;
  Session original({}, {});
  original.SetResumeCallbacks([&](const auto& point) { saved = point; return true; }, Verify);
  fs::path reserved;
  assert(!original.ExpectVerified(7, expected));
  assert(original.ReserveDirectory(7, root, name));
  assert(original.ExpectVerified(7, expected, &reserved) && reserved == root);
  assert(!original.ExpectVerified(7, expected));
  assert(Receive(original, 7, 8, "89"));
  assert(Receive(original, 7, 0, "012345"));
  original.Interrupt();
  assert(!Receive(original, 7, 6, "67"));
  assert(saved.offset == 6 && saved.id == 7 && saved.token == expected.token);
  assert(Read(saved.partial) == "012345" && !fs::exists(root / name));

  // A transfer may lose its connection again immediately after resuming.
  Session retry({}, {});
  retry.SetResumeCallbacks([&](const auto& point) { saved = point; return true; }, Verify);
  assert(retry.ResumeReceive(8, saved));
  assert(!retry.ResumeReceive(9, saved));
  retry.InterruptReceive(8);  // The resume reply could not be queued.
  assert(saved.id == 8 && saved.offset == 6 && Read(saved.partial) == "012345");
  assert(!Receive(retry, 8, 6, "6789"));
  assert(retry.ResumeReceive(10, saved));
  retry.Interrupt();
  assert(saved.id == 10 && saved.offset == 6 && Read(saved.partial) == "012345");

  const auto source = root / "source";
  std::ofstream(source, std::ios::binary) << "0123456789";
  std::function<void()> verification;
  ReceiveState progress;
  Session* peer = nullptr;
  bool block_completion = true;
  Session receiver([&](const char*, const char* bytes, size_t size) {
    FileTransferAck ack{};
    assert(DecodeFileTransferAck(bytes, size, &ack));
    if (block_completion && ack.flags == 1) return kRetryLater;
    peer->Ack(bytes, size, now);
    return 0;
  }, {}, {}, [&](const auto& event) { progress = event; });
  receiver.SetResumeCallbacks({}, Verify);
  receiver.SetVerificationDispatcher([&](auto job) { verification = std::move(job); return true; });
  assert(receiver.ResumeReceive(9, saved));
  Session sender([&](const char*, const char* bytes, size_t size) {
    FileChunkView chunk;
    assert(DecodeFileChunk(bytes, size, &chunk));
    assert(chunk.header.offset == 6 && chunk.header.file_id == 9 && chunk.header.flags == 2);
    assert(std::string(chunk.payload, chunk.payload_size) == "6789");
    assert(receiver.Receive(bytes, size, now));
    return 0;
  }, {});
  peer = &sender;
  assert(!sender.Start(source, name, now, 9, 10));
  assert(sender.Start(source, name, now, 9, saved.offset));
  assert(sender.Snapshot().acknowledged == 6 && sender.Pump(now));
  assert(verification && sender.Snapshot().verifying && progress.verifying);
  receiver.Pump(now + 120s);
  sender.Pump(now + 120s);
  assert(sender.Sending() && !fs::exists(root / name));
  verification();
  assert(progress.status == ReceiveStatus::Completed && !progress.verifying);
  assert(sender.Sending() && receiver.HasPendingAck());
  assert(Receive(receiver, 9, 6, "6789"));
  assert(sender.Sending() && receiver.HasPendingAck());
  block_completion = false;
  receiver.Pump();
  assert(sender.Snapshot().status == Status::Completed && !sender.Snapshot().verifying);
  assert(Read(root / name) == Read(source) && !fs::exists(saved.partial.parent_path()));
}

void MultipleWindows(const fs::path& root) {
  // Exceed both the ordinary send window and the write buffer, and resume
  // at an offset not aligned to either the chunk or the send window.
  const std::string bytes(37 * kFileChunkSize + 1, 'x');
  Session initial({}, {});
  ResumePoint point;
  initial.SetResumeCallbacks([&](const auto& p) { point = p; return true; }, Verify);
  assert(initial.ReserveVerified(1, root, name, {"token", "digest", bytes.size()}));
  assert(Receive(initial, 1, 0, "xxx", bytes.size()));
  initial.Interrupt();
  assert(point.offset == 3);
  const auto source = root / "source";
  std::ofstream(source, std::ios::binary) << bytes;
  std::vector<std::string> chunks;
  Session sender([&](const char*, const char* p, size_t n) { chunks.emplace_back(p, n); return 0; }, {});
  Session receiver([&](const char*, const char* p, size_t n) { sender.Ack(p, n); return 0; }, {});
  receiver.SetResumeCallbacks({}, [&](const auto& p) { return Read(p.partial) == bytes; });
  assert(receiver.ResumeReceive(2, point));
  assert(sender.Start(source, name, now, 2, point.offset));
  while (sender.Sending()) {
    assert(sender.Pump());
    for (auto it = chunks.rbegin(); it != chunks.rend(); ++it)
      assert(receiver.Receive(it->data(), it->size()));
    chunks.clear();
  }
  assert(sender.Snapshot().status == Status::Completed && Read(root / name) == bytes);
}

void AsyncCancel(const fs::path& root) {
  std::promise<void> started, unblock;
  std::future<void> worker;
  Session receiver({}, {});
  receiver.SetVerificationDispatcher([&](auto job) {
    worker = std::async(std::launch::async, std::move(job));
    return true;
  });
  receiver.SetResumeCallbacks({}, [&](const ResumePoint& point) {
    started.set_value();
    unblock.get_future().wait();
    assert(*point.cancelled);
    return true;
  });
  assert(receiver.ReserveVerified(1, root, name, expected));
  assert(Receive(receiver, 1, 0, "0123456789"));
  assert(started.get_future().wait_for(5s) == std::future_status::ready);
  receiver.CancelReceive(1);
  unblock.set_value();
  worker.get();
  assert(fs::is_empty(root));
}

void RejectUnsafeResume(const fs::path& root) {
  Session receiver({}, {});
  receiver.SetResumeCallbacks({}, Verify);
  const auto folder = root / ".crossdesk-test";
  const auto partial = folder / ".partial";
  fs::create_directories(folder);
  ResumePoint point{partial, root, name, expected.token, expected.digest, expected.total, 6};
  assert(!receiver.ResumeReceive(1, point));
  std::ofstream(partial) << "01234567";
  assert(!receiver.ResumeReceive(1, point));
  fs::resize_file(partial, 6);
  point.name = "../outside";
  assert(!receiver.ResumeReceive(1, point));
  point.name = name;
  point.directory = folder;
  assert(!receiver.ResumeReceive(1, point));
  point.directory = root;
  fs::create_hard_link(partial, root / "other");
  assert(!receiver.ResumeReceive(1, point));
#ifndef _WIN32
  fs::remove(partial);
  fs::create_symlink(root / "other", partial);
  assert(!receiver.ResumeReceive(1, point));
  fs::remove(partial);
  fs::rename(root / "other", partial);
  fs::rename(folder, root / "moved");
  fs::create_directory_symlink(root / "moved", folder);
  assert(!receiver.ResumeReceive(1, point));
#endif
}

void InterruptionPolicy(const fs::path& root) {
  for (const std::string mode : {"cancel", "close", "refused", "timeout", "hole", "legacy"}) {
    const auto dir = root / mode;
    bool called = false;
    FileTransferAck ack{};
    Session receiver([&](const char*, const char* data, size_t size) {
      assert(DecodeFileTransferAck(data, size, &ack));
      return 0;
    }, {});
    receiver.SetResumeCallbacks([&](const auto& point) {
      assert(Read(point.partial) == "012345");
      called = true;
      return mode == "timeout";
    }, Verify);
    assert(receiver.ReserveDirectory(1, dir));
    if (mode != "legacy") assert(receiver.ExpectVerified(1, expected));
    if (mode == "hole") assert(Receive(receiver, 1, 6, "6789"));
    else assert(Receive(receiver, 1, 0, "012345"));
    if (mode == "cancel") receiver.CancelReceive(1);
    else if (mode == "close") receiver.Cancel();
    else if (mode == "timeout") receiver.Pump(now + 31s);
    else receiver.Interrupt();
    if (mode == "timeout") assert(ack.flags == kFileTimeoutAck);
    assert(!Receive(receiver, 1, 6, "6789"));
    assert(called == (mode == "refused" || mode == "timeout"));
    assert(fs::is_empty(dir) == (mode != "timeout"));
  }
}

void VerificationPolicy(const fs::path& root) {
  for (const std::string mode : {"corrupt", "size", "cancel", "interrupt", "dispatch", "retry"}) {
    const auto dir = root / mode;
    FileTransferAck ack{};
    ReceiveState state;
    Session receiver([&](const char*, const char* data, size_t size) {
      assert(DecodeFileTransferAck(data, size, &ack));
      return 0;
    }, {}, {}, [&](const auto& event) { state = event; });
    receiver.SetResumeCallbacks({}, [&](const ResumePoint& point) {
      assert(!fs::exists(dir / name));
      if (mode == "cancel") receiver.CancelReceive(point.id);
      if (mode == "interrupt") receiver.Interrupt();
      if (*point.cancelled) return true;  // Late "success" may never publish.
      return Verify(point);
    });
    if (mode == "dispatch") receiver.SetVerificationDispatcher([](auto) { return false; });
    assert(receiver.ReserveVerified(1, dir, name, expected));
    if (mode == "size") assert(!Receive(receiver, 1, 0, "123", 3));
    else assert(!Receive(receiver, 1, 0, mode == "cancel" || mode == "interrupt" ?
                          "0123456789" : "012345678X"));
    assert(!fs::exists(dir / name));
    if (mode != "size") assert(fs::is_empty(dir));
    if (mode == "cancel") assert(state.status == ReceiveStatus::Cancelled);
    else if (mode != "interrupt") {
      assert(ack.flags == kFileVerificationFailedAck && std::string(state.failure) == "verification");
      assert(!Receive(receiver, 1, 0, "0123456789"));
    }
    if (mode == "retry") {
      assert(receiver.ReserveVerified(2, dir, name, expected));
      assert(Receive(receiver, 2, 0, "0123456789"));
      assert(state.status == ReceiveStatus::Completed && Read(dir / name) == "0123456789");
    }
  }
}

void PreserveExistingFile(const fs::path& root) {
  fs::create_directories(root);
  std::ofstream(root / name) << "keep me";
  Session receiver({}, {});
  receiver.SetResumeCallbacks({}, Verify);
  assert(receiver.ReserveVerified(1, root, name, expected));
  assert(Receive(receiver, 1, 0, "0123456789"));
  assert(Read(root / name) == "keep me");
  size_t copies = 0;
  for (const auto& file : fs::directory_iterator(root)) {
    if (file.path() == root / name) continue;
    assert(file.is_regular_file() && Read(file.path()) == "0123456789");
    ++copies;
  }
  assert(copies == 1);
}

void SenderCompatibility(const fs::path& root) {
  fs::create_directories(root);
  const auto file = root / name;
  std::ofstream(file) << "0123456789";
  for (bool interrupted : {false, true}) {
    Session sender([](const char*, const char*, size_t) { return 0; }, {});
    assert(sender.Start(file, name, now, 4, 0, true));
    if (interrupted) sender.Interrupt();
    else sender.Cancel();
    assert(std::string(sender.Snapshot().failure) == (interrupted ? "interrupted" : "disconnected"));
  }
  for (auto flags : {kFileTimeoutAck, kFileVerificationFailedAck}) {
    const auto ack = EncodeFileTransferAck({kFileAckMagic, 4, 0, 10, flags});
    Session sender([](const char*, const char*, size_t) { return 0; }, {});
    assert(sender.Start(file, name, now, 4));
    sender.Ack(ack.data(), ack.size(), now);
    assert(sender.Sending());
    sender.CancelSend();
    assert(sender.Start(file, name, now, 4, 0, true));
    sender.Ack(ack.data(), ack.size(), now);
    const auto state = sender.Snapshot();
    assert(state.status == Status::Failed);
    assert(std::string(state.failure) == (flags == kFileTimeoutAck ? "data_timeout" : "verification"));
  }
}
}  // namespace

int main() {
  const auto root = fs::canonical(fs::temp_directory_path()) /
      ("crossdesk-transfer-resume-" + std::to_string(now.time_since_epoch().count()));
  assert(fs::create_directory(root));
  Reconnect(root / "reconnect");
  MultipleWindows(root / "multiple-windows");
  AsyncCancel(root / "async-cancel");
  RejectUnsafeResume(root / "unsafe");
  InterruptionPolicy(root / "interruption");
  VerificationPolicy(root / "verification");
  PreserveExistingFile(root / "existing");
  SenderCompatibility(root / "sender");
  fs::remove_all(root);
  std::cout << "PASS: verified file resume, timeout, cancellation, publication and legacy ACKs\n";
}
