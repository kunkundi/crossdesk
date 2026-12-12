#ifdef NDEBUG
#undef NDEBUG
#endif
#include <unistd.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include "platform/linux/headless/headless_console.h"

int main(int argc, char** argv) {
  using namespace crossdesk;
  assert(argc == 2);
  const auto root = std::filesystem::absolute(argv[1]);
  assert(!std::filesystem::exists(root));
  std::filesystem::create_directories(root);
  int input[2]; assert(pipe(input) == 0);
  const int saved_input = dup(STDIN_FILENO);
  const int saved_output = dup(STDOUT_FILENO);
  assert(dup2(input[0], STDIN_FILENO) >= 0); close(input[0]);
  const auto output_path = root / "console.txt";
  FILE* output = fopen(output_path.c_str(), "w"); assert(output);
  assert(dup2(fileno(output), STDOUT_FILENO) >= 0);
  auto& console = HeadlessConsole::Instance();
  assert(console.Enable(root));
  console.SetIdentity("123456789@abcd12");
  int choices = 0;
  std::string action, server, id;
  std::string state = R"({"state":"confirmation_required"})";
  console.BindIdentity([&] { return state; },
      [&](bool reuse, const std::string& endpoint, const std::string& device) {
        ++choices; action = reuse ? "reuse" : "new"; server = endpoint; id = device;
        state = R"({"state":"choice_saved"})";
        return true;
      });
  const auto poll = [&](const std::string& command, bool online = false) {
    if (!command.empty()) assert(write(input[1], command.data(), command.size()) == static_cast<ssize_t>(command.size()));
    console.Poll(online, [](const std::string&) { assert(false); }, [] { assert(false); }, [] {});
  };
  poll("identity status\nidentity reuse a.example:443 123456789\n");
  assert(choices == 1 && action == "reuse" && server == "a.example:443" && id == "123456789");
  poll("identity new a.example:443 123456789 extra\nidentity reuse\n");
  assert(choices == 1);
  poll("settings\nidentity new a.example:443 123456789\nback\n");
  assert(choices == 1); // Do not interpret a setting value as an identity choice.
  poll("password\nidentity new a.example:443 123456789\n", true);
  assert(choices == 1); // Nor a password input.
  poll("identity new b.example:443 123456789\n");
  assert(choices == 2 && action == "new" && server == "b.example:443");
  close(input[1]); poll(""); poll(""); // EOF must not stop status publication.
  state = R"({"state":"identity_rejected"})";
  poll("");
  console.BindIdentity({}, {});
  const std::string text = [&] { std::ifstream file(output_path); return std::string(std::istreambuf_iterator<char>(file), {}); }();
  assert(text.find("confirmation_required") != std::string::npos);
  assert(text.find("identity_rejected") != std::string::npos);
  assert(text.find("abcd12") == std::string::npos); // Noninteractive output hides passwords.
  assert(dup2(saved_input, STDIN_FILENO) >= 0); close(saved_input);
  assert(dup2(saved_output, STDOUT_FILENO) >= 0); close(saved_output);
  fclose(output);
  std::cout << "headless console: real stdin parser, identity choices, menus, password input, EOF and hidden password passed\n";
}
