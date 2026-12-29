#ifndef CROSSDESK_COMMON_RECENT_SHORTCUT_H_
#define CROSSDESK_COMMON_RECENT_SHORTCUT_H_

#include <string_view>

namespace crossdesk::shortcut {

inline constexpr std::string_view kArgument = "--recent-shortcut";

inline bool ValidToken(std::string_view token) {
  return token.size() == 32 && token.find_first_not_of("0123456789abcdef") == token.npos;
}

// Keep the shortcut invocation exclusive of service, daemon and CLI modes.
inline bool ParseArguments(int argc, const char* const argv[], std::string_view& token) {
  token = {};
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg.substr(0, kArgument.size()) != kArgument) continue;
    if (arg != kArgument) return false;
    if (i != 1 || argc != 3 || !ValidToken(argv[2])) return false;
    token = argv[2];
    break;
  }
  return true;
}

}  // namespace crossdesk::shortcut

#endif
