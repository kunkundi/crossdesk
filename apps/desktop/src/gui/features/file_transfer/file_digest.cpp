#include "file_digest.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>

namespace crossdesk::file_transfer {
namespace {

using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

std::string Hex(const unsigned char* bytes, size_t length) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result(length * 2, '0');
  for (size_t i = 0; i < length; ++i) {
    result[2 * i] = digits[bytes[i] >> 4];
    result[2 * i + 1] = digits[bytes[i] & 15];
  }
  return result;
}

bool Finish(const Context& context, std::string& result) {
  unsigned char bytes[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (EVP_DigestFinal_ex(context.get(), bytes, &length) != 1) return false;
  result = Hex(bytes, length);
  return true;
}

}  // namespace

std::optional<FileDigest> HashFile(const std::filesystem::path& path, uint64_t prefix,
                                   const std::function<bool()>& cancelled) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if ((cancelled && cancelled()) || !fs::is_regular_file(path, ec)) return std::nullopt;
  const auto modified = fs::last_write_time(path, ec);
  if (ec) return std::nullopt;
  const auto size = fs::file_size(path, ec);
  if (ec || size > INT64_MAX || prefix > size) return std::nullopt;

  std::ifstream input(path, std::ios::binary);
  Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!input || !context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1)
    return std::nullopt;

  FileDigest result;
  std::array<char, 64 * 1024> buffer;
  while (result.size < size) {
    if (cancelled && cancelled()) return std::nullopt;
    const auto end = result.size < prefix ? prefix : size;
    const auto count = (std::min<uint64_t>)(buffer.size(), end - result.size);
    if (!input.read(buffer.data(), static_cast<std::streamsize>(count)) ||
        EVP_DigestUpdate(context.get(), buffer.data(), static_cast<size_t>(count)) != 1)
      return std::nullopt;
    result.size += count;
    if (result.size == prefix) {
      // Finalize a copy at the boundary without reading or hashing any bytes twice.
      Context snapshot(EVP_MD_CTX_new(), EVP_MD_CTX_free);
      if (!snapshot || EVP_MD_CTX_copy_ex(snapshot.get(), context.get()) != 1 ||
          !Finish(snapshot, result.prefix)) return std::nullopt;
    }
  }
  if ((cancelled && cancelled()) || input.peek() != std::char_traits<char>::eof() || input.bad() ||
      fs::file_size(path, ec) != size || ec || fs::last_write_time(path, ec) != modified || ec ||
      !Finish(context, result.full)) return std::nullopt;
  return result;
}

std::string RandomToken() {
  unsigned char bytes[16];
  if (RAND_bytes(bytes, sizeof(bytes)) != 1) return {};
  return Hex(bytes, sizeof(bytes));
}

}  // namespace crossdesk::file_transfer
