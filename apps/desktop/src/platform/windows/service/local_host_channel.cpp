#include "local_host_channel.h"

#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include "rd_log.h"
#include "file_transfer_format.h"
#include "stream_names.h"

#include <array>

namespace crossdesk {
namespace {
constexpr size_t kMaxPacket = 1024 * 1024;
constexpr size_t kMaxQueue = 8 * kMaxPacket;
struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
std::wstring ImagePath(HANDLE process) {
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  if (!QueryFullProcessImageNameW(process, 0, path.data(), &size)) return {};
  path.resize(size);
  return path;
}
std::vector<uint8_t> User(HANDLE token) {
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<uint8_t> result(size);
  if (!size || !GetTokenInformation(token, TokenUser, result.data(), size, &size))
    result.clear();
  return result;
}
}  // namespace

LocalHostChannel::LocalHostChannel(bool server) : LocalHostChannel(server, 0, 0) {
  Start();
}
LocalHostChannel::LocalHostChannel(bool server, uint64_t key, ULONG pid)
    : server_(server), lane_key_(key), owner_pid_(pid) {
  ProcessIdToSessionId(GetCurrentProcessId(), &session_);
  stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

void LocalHostChannel::Start() {
  if (stop_ && wake_ && session_) worker_ = std::thread([this] { Run(); });
}
LocalHostChannel::~LocalHostChannel() {
  if (stop_) SetEvent(stop_);
  if (worker_.joinable()) worker_.join();
  if (stop_) CloseHandle(stop_);
  if (wake_) CloseHandle(wake_);
}

bool LocalHostChannel::Authenticate(HANDLE pipe, std::string& reason) const {
  reason = "pipe peer PID unavailable";
  ULONG pid = 0;
  if (!(server_ ? GetNamedPipeClientProcessId(pipe, &pid)
                : GetNamedPipeServerProcessId(pipe, &pid))) return false;
  if (owner_pid_ && pid != owner_pid_) return false;
  DWORD session = 0;
  reason = "pipe peer belongs to another session";
  if (!ProcessIdToSessionId(pid, &session) || session != session_) return false;
  Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
  const auto expected = ImagePath(GetCurrentProcess());
  reason = "pipe peer executable does not match this installation";
  if (!process.value || expected.empty() ||
      _wcsicmp(expected.c_str(), ImagePath(process.value).c_str())) return false;
  Handle token;
  reason = "pipe peer token cannot be queried";
  if (!OpenProcessToken(process.value, TOKEN_QUERY, &token.value)) return false;
  const auto user = User(token.value);
  if (user.empty()) return false;
  const auto sid = reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;
  if (!server_) {
    reason = "pipe server is not SYSTEM";
    return IsWellKnownSid(sid, WinLocalSystemSid);
  }
  // A different elevated user must not attach to this console user's files,
  // clipboard, or host controls. The pipe DACL also excludes non-admin callers.
  Handle console_token;
  reason = "console user token unavailable";
  if (!WTSQueryUserToken(session_, &console_token.value)) return false;
  const auto console_user = User(console_token.value);
  reason = "pipe client is not the console user";
  return !console_user.empty() && EqualSid(sid,
      reinterpret_cast<const TOKEN_USER*>(console_user.data())->User.Sid);
}

LocalHostChannel::Packet LocalHostChannel::Describe(const nlohmann::json& message) {
  Packet packet;
  const auto bytes = message.find("bytes");
  if (bytes == message.end() || !bytes->is_binary()) return packet;
  if (!message.contains("op") || !message.at("op").is_string() ||
      !message.contains("id") || !message.at("id").is_string()) return packet;
  const auto& data = bytes->get_binary();
  const auto& op = message.at("op").get_ref<const std::string&>();
  if (op == "audio" || op == "microphone_pcm" || op == "camera_nv12")
    packet.audio = data.size();
  else if (op == "data" && message.contains("stream") && message["stream"].is_string()) {
    const auto& stream = message.at("stream").get_ref<const std::string&>();
    if (IsFilePayload(stream, reinterpret_cast<const char*>(data.data()), data.size())) packet.file = data.size();
  }
  if (packet.audio || packet.file) {
    packet.session = message.value("id", "");
    if (auto epoch = message.find("epoch"); epoch != message.end() && epoch->is_number_unsigned())
      packet.epoch = epoch->get<uint64_t>();
  }
  return packet;
}

void LocalHostChannel::EnableDataPipe(uint64_t attachment) {
  std::lock_guard lock(mutex_);
  if (connected_ && !lane_key_) data_key_ = attachment;
}

std::shared_ptr<LocalHostChannel> LocalHostChannel::StartDataLocked() {
  if (!data_pipe_ && data_key_ && peer_pid_) {
    data_pipe_.reset(new LocalHostChannel(server_, data_key_, peer_pid_));
    data_pipe_->Start();
  }
  return data_pipe_;
}

void LocalHostChannel::OpenDataPipe(uint64_t attachment) {
  std::lock_guard lock(mutex_);
  if (attachment && attachment == data_key_ && connected_) StartDataLocked();
}

bool LocalHostChannel::Send(const nlohmann::json& message, uint64_t expected_generation) {
  Packet packet = Describe(message);
  std::shared_ptr<LocalHostChannel> lane;
  bool announce = false;
  uint64_t attachment = 0;
  {
    std::lock_guard lock(mutex_);
    if (!connected_ || (expected_generation && expected_generation != generation_)) return false;
    expected_generation = generation_;
    if ((packet.audio || packet.file) && data_key_) {
      announce = !data_pipe_;
      attachment = data_key_;
      lane = StartDataLocked();
    }
  }
  if (announce && !Send({{"op","bulk_open"},{"attachment",attachment}}, expected_generation)) {
    Reconnect();
    return false;
  }
  // Drop obsolete audio during authentication. File senders instead wait for
  // the data pipe, leaving the control and audio paths free to make progress.
  if (lane && packet.audio && !lane->Connected()) return false;
  if (packet.file + packet.audio > kMaxPacket) return false;
  packet.bytes.reserve(sizeof(uint32_t) + packet.file + packet.audio + 128);
  packet.bytes.resize(sizeof(uint32_t));
  nlohmann::json::to_cbor(message, packet.bytes);
  const size_t payload = packet.bytes.size() - sizeof(uint32_t);
  if (!payload || payload > kMaxPacket) return false;
  const uint32_t size = static_cast<uint32_t>(payload);
  std::memcpy(packet.bytes.data(), &size, sizeof(size));
  return lane ? lane->Queue(std::move(packet), 0) : Queue(std::move(packet), expected_generation);
}

bool LocalHostChannel::Queue(Packet packet, uint64_t expected_generation) {
  std::unique_lock lock(mutex_);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  const auto stopped = [&] {
    return retired_ || WaitForSingleObject(stop_, 0) != WAIT_TIMEOUT ||
           (expected_generation && expected_generation != generation_);
  };
  if (lane_key_ && packet.file && !connected_)
    space_.wait_until(lock, deadline, [&] { return connected_ || stopped(); });
  if (!connected_ || stopped()) return false;
  if (packet.audio && lane_key_) {
    // Bound latency independently of the file queue. One slot per 10 ms frame.
    if (audio_.size() >= 8) audio_.pop_front();
    audio_.push_back(std::move(packet));
  } else {
    const auto space = [&] { return outgoing_bytes_ + packet.bytes.size() <= kMaxQueue; };
    if (!space() && (!lane_key_ || !space_.wait_until(lock, deadline,
        [&] { return !connected_ || stopped() || space(); }) || !connected_ || stopped())) return false;
    outgoing_bytes_ += packet.bytes.size();
    outgoing_.push_back(std::move(packet));
  }
  SetEvent(wake_);
  return true;
}

void LocalHostChannel::Reconnect() {
  std::lock_guard lock(mutex_);
  connected_ = false;
  SetEvent(wake_);
  space_.notify_all();
}

std::vector<nlohmann::json> LocalHostChannel::Receive() {
  std::vector<nlohmann::json> result;
  std::shared_ptr<LocalHostChannel> lane;
  {
    std::lock_guard lock(mutex_);
    result.swap(incoming_);
    incoming_bytes_ = 0;
    if (read_paused_) SetEvent(wake_);
    lane = data_pipe_;
  }
  if (lane) {
    auto data = lane->Receive();
    for (auto& item : data) {
      if (item.value("op", "") == "bulk_failed") {
        std::lock_guard lock(mutex_);
        if (data_pipe_ == lane) data_pipe_.reset();
      }
      result.push_back(std::move(item));
    }
  }
  return result;
}

bool LocalHostChannel::QueueIncoming(nlohmann::json message, size_t size) {
  const auto packet = Describe(message);
  if (lane_key_ && !packet.audio && !packet.file) return false;
  std::lock_guard lock(mutex_);
  // Respond on the pipe worker so simultaneous first file sends never wait
  // for either UI thread. Early requests still follow rtc_available in order.
  if (!lane_key_ && data_key_ && message.contains("op") && message["op"] == "bulk_open" &&
      message.contains("attachment") && message["attachment"] == data_key_) {
    StartDataLocked();
    return true;
  }
  if (incoming_bytes_ + size > kMaxQueue) return false;
  if (packet.audio || packet.file) {
    auto& totals = totals_[{packet.session, packet.epoch}];
    totals.audio_rx += packet.audio;
    totals.file_rx += packet.file;
  }
  incoming_bytes_ += size;
  incoming_.push_back(std::move(message));
  return true;
}

void LocalHostChannel::ReportPayload(const std::string& id, uint64_t epoch, const char* owner) {
  std::shared_ptr<LocalHostChannel> lane;
  Totals counters{};
  {
    std::lock_guard lock(mutex_);
    if (auto node = totals_.extract({id, epoch}); node) counters = node.mapped();
    lane = data_pipe_;
  }
  LOG_INFO("Host IPC owner={} epoch={} lane={} audio_tx={} audio_rx={} file_tx={} file_rx={}",
      owner, epoch, lane_key_ ? "data" : "control", counters.audio_tx, counters.audio_rx,
      counters.file_tx, counters.file_rx);
  if (lane) lane->ReportPayload(id, epoch, owner);
  else if (!lane_key_)
    LOG_INFO("Host IPC owner={} epoch={} lane=data state=closed", owner, epoch);
}

void LocalHostChannel::SetConnected(bool connected) {
  std::shared_ptr<LocalHostChannel> old;
  {
    std::lock_guard lock(mutex_);
    connected_ = connected;
    if (connected) {
      static std::atomic<uint64_t> next{
          static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count())};
      generation_ = ++next;
      read_paused_ = false;
    } else {
      outgoing_.clear(); audio_.clear(); outgoing_bytes_ = 0;
      incoming_.clear(); incoming_bytes_ = 0;
      data_key_ = 0;
      old.swap(data_pipe_);
      if (lane_key_) retired_ = true;
    }
    if (!lane_key_) incoming_.push_back({{"op", connected ? "attached" : "detached"}});
    else if (!connected) incoming_.push_back({{"op","bulk_failed"},{"attachment",lane_key_}});
    space_.notify_all();
  }
  if (old) {
    // A sender may still hold a reference to the old data channel.
    SetEvent(old->stop_);
    old->Reconnect();
  }
}

void LocalHostChannel::Run() {
  auto name = L"\\\\.\\pipe\\CrossDesk.Host." + std::to_wstring(session_);
  if (lane_key_) name += L".Data." + std::to_wstring(lane_key_);
  std::string last_auth_error;
  const auto deadline = GetTickCount64() + 5000;
  while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
    if (lane_key_ && GetTickCount64() >= deadline) {
      SetConnected(false);
      return;
    }
    Handle pipe;
    if (server_) {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
              L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1,
              &descriptor, nullptr)) return;
      SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
      pipe.value = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX |
          FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
          PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
          1, 65536, 65536, 0, &security);
      LocalFree(descriptor);
      if (pipe.value != INVALID_HANDLE_VALUE) {
        Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        OVERLAPPED connection{};
        connection.hEvent = event.value;
        const BOOL accepted = ConnectNamedPipe(pipe.value, &connection);
        const auto error = accepted ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_IO_PENDING) {
          HANDLE waits[] = {stop_, event.value};
          if (WaitForMultipleObjects(2, waits, FALSE, lane_key_ ? 5000 : INFINITE) != WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe.value, &connection);
            DWORD unused = 0;
            GetOverlappedResult(pipe.value, &connection, &unused, TRUE);
            if (lane_key_) SetConnected(false);
            return;
          }
        } else if (error != ERROR_SUCCESS && error != ERROR_PIPE_CONNECTED) {
          WaitForSingleObject(stop_, 250);
          continue;
        }
      }
    } else {
      pipe.value = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE,
          0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED |
          SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    }
    if (pipe.value == INVALID_HANDLE_VALUE) {
      WaitForSingleObject(stop_, lane_key_ ? 25 : 250);
      continue;
    }
    std::string auth_error;
    if (!Authenticate(pipe.value, auth_error)) {
      if (auth_error != last_auth_error)
        LOG_WARN("Local host channel authentication rejected: {}", auth_error);
      last_auth_error = auth_error;
      WaitForSingleObject(stop_, 250);
      continue;
    }
    last_auth_error.clear();
    ULONG pid = 0;
    if (!(server_ ? GetNamedPipeClientProcessId(pipe.value, &pid)
                  : GetNamedPipeServerProcessId(pipe.value, &pid))) continue;
    {
      std::lock_guard lock(mutex_);
      peer_pid_ = pid;
    }
    SetConnected(true);
    Pump(pipe.value);
    SetConnected(false);
    if (server_) DisconnectNamedPipe(pipe.value);
    if (lane_key_) return;
  }
}
void LocalHostChannel::Pump(HANDLE pipe) {
  Handle readable{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  Handle writable{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!readable.value || !writable.value) return;
  OVERLAPPED read{}, write{};
  read.hEvent = readable.value;
  write.hEvent = writable.value;
  bool reading = false, writing = false;
  ULONGLONG write_started = 0;
  std::array<uint8_t, 65536> buffer;
  std::vector<uint8_t> input;
  Packet output;
  const auto received = [&](DWORD count) {
    if (!count) return false;
    input.insert(input.end(), buffer.begin(), buffer.begin() + count);
    size_t offset = 0;
    while (input.size() - offset >= sizeof(uint32_t)) {
      uint32_t size = 0;
      std::memcpy(&size, input.data() + offset, sizeof(size));
      if (!size || size > kMaxPacket) return false;
      if (input.size() - offset - sizeof(size) < size) break;
      offset += sizeof(size);
      auto message = nlohmann::json::from_cbor(input.begin() + offset,
          input.begin() + offset + size, true, false);
      if (!message.is_object() || !QueueIncoming(std::move(message), size)) return false;
      offset += size;
    }
    input.erase(input.begin(), input.begin() + offset);
    return true;
  };
  const auto sent = [&](DWORD count) {
    if (count != output.bytes.size()) return false;
    if (output.audio || output.file) {
      std::lock_guard lock(mutex_);
      auto& totals = totals_[{output.session, output.epoch}];
      totals.audio_tx += output.audio;
      totals.file_tx += output.file;
    }
    output = {};
    return true;
  };
  while (connected_ && WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
    bool progress = false;
    DWORD count = 0;
    if (reading && GetOverlappedResult(pipe, &read, &count, FALSE)) {
      reading = false;
      if (!received(count)) break;
      progress = true;
    } else if (reading && GetLastError() != ERROR_IO_INCOMPLETE) break;
    if (!reading) {
      // A partial frame plus one more read can complete multiple packets.
      // Reserve their entire byte count and keep pumping writes while paused.
      std::lock_guard lock(mutex_);
      read_paused_ = incoming_bytes_ + input.size() + buffer.size() > kMaxQueue;
    }
    if (!reading && !read_paused_) {
      ResetEvent(read.hEvent);
      if (ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &count, &read)) {
        if (!received(count)) break;
        progress = true;
      } else if (GetLastError() == ERROR_IO_PENDING) reading = true;
      else break;
    }
    if (writing && GetOverlappedResult(pipe, &write, &count, FALSE)) {
      writing = false;
      if (!sent(count)) break;
      progress = true;
    } else if (writing && (GetLastError() != ERROR_IO_INCOMPLETE ||
                          GetTickCount64() - write_started >= 5000)) break;
    if (!writing) {
      {
        std::lock_guard lock(mutex_);
        if (!audio_.empty() && (send_audio_next_ || outgoing_.empty())) {
          output = std::move(audio_.front()); audio_.pop_front();
          send_audio_next_ = false;
        } else if (!outgoing_.empty()) {
          output = std::move(outgoing_.front()); outgoing_.pop_front();
          outgoing_bytes_ -= output.bytes.size();
          send_audio_next_ = true;
          space_.notify_all();
        }
      }
      if (!output.bytes.empty()) {
        ResetEvent(write.hEvent);
        if (WriteFile(pipe, output.bytes.data(), static_cast<DWORD>(output.bytes.size()), &count, &write)) {
          if (!sent(count)) break;
          progress = true;
        } else if (GetLastError() == ERROR_IO_PENDING) {
          writing = true;
          write_started = GetTickCount64();
        } else break;
      }
    }
    if (progress) continue;
    HANDLE waits[4]{stop_, wake_};
    DWORD total = 2;
    if (reading) waits[total++] = read.hEvent;
    if (writing) waits[total++] = write.hEvent;
    const auto wait = WaitForMultipleObjects(total, waits, FALSE, writing ? 5000 : INFINITE);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
  }
  CancelIoEx(pipe, nullptr);
  DWORD unused = 0;
  if (reading) GetOverlappedResult(pipe, &read, &unused, TRUE);
  if (writing) GetOverlappedResult(pipe, &write, &unused, TRUE);
}
}  // namespace crossdesk
