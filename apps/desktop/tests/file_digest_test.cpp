#include "features/file_transfer/file_digest.h"

#include <chrono>
#include <fstream>
#include <iostream>

namespace {
bool Check(bool ok, const char* message) {
  if (!ok) std::cerr << message << '\n';
  return ok;
}
}  // namespace

int main() {
  namespace fs = std::filesystem;
  using crossdesk::file_transfer::HashFile;
  using crossdesk::file_transfer::RandomToken;

  const auto token = RandomToken();
  if (!Check(token.size() == 32 && token.find_first_not_of("0123456789abcdef") == std::string::npos &&
                 token != RandomToken(), "run IDs must be random 128-bit lowercase hex")) return 1;
  const auto root = fs::temp_directory_path() / ("crossdesk-digest-" + token);
  if (!fs::create_directory(root)) return 1;
  const auto path = root / ".partial";
  bool ok = Check(!HashFile(root) && !HashFile(path), "directories and missing files must fail");

  { std::ofstream empty(path, std::ios::binary); }
  const auto empty = HashFile(path);
  ok &= Check(empty && !empty->size && empty->prefix.empty() &&
                  empty->full == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
              "empty files must produce the empty SHA-256");

  // Several buffers of binary data, including NULs, with a short last read.
  {
    std::ofstream output(path, std::ios::binary);
    for (int i = 0; i < 262400; ++i) output.put(static_cast<char>(i & 255));
  }
  const auto digest = HashFile(path, 65537);
  ok &= Check(digest && digest->size == 262400 &&
                  digest->full == "85e1298a87a2077b5de87c6ea60e77be9ceba06f955c51b73676ee5a71f1187f" &&
                  digest->prefix == "2deb0bd2129a9d3aed91e3cff58b3993752be549642890a3e853ec1065f9b617",
              "the prefix and whole-file SHA-256 must match at an unaligned offset");
  const auto entire = HashFile(path, 262400);
  ok &= Check(entire && entire->full == entire->prefix && !HashFile(path, 262401),
              "the prefix can end at EOF but cannot extend past it");

  int polls = 0;
  ok &= Check(!HashFile(path, 0, [&] { return ++polls == 3; }),
              "cancelling during a scan must return no digest");
  const auto modified = fs::last_write_time(path);
  polls = 0;
  ok &= Check(!HashFile(path, 0, [&] {
                if (++polls == 3) fs::last_write_time(path, modified - std::chrono::hours(1));
                return false;
              }), "a changed modification time must invalidate even a same-size scan");
  polls = 0;
  ok &= Check(!HashFile(path, 0, [&] {
                if (++polls == 3) std::ofstream(path, std::ios::binary | std::ios::app).put('x');
                return false;
              }), "the scan must reject a file that grows during hashing");
  polls = 0;
  ok &= Check(!HashFile(path, 0, [&] {
                if (++polls == 3) fs::resize_file(path, 17);
                return false;
              }), "the scan must reject a short read after truncation");
  fs::remove_all(root);
  return ok ? 0 : 1;
}
