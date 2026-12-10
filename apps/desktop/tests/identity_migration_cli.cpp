#include <cstring>
#include <iostream>
#include "app/identity_migration.h"
#include "platform/single_instance.h"
#ifdef _WIN32
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")
#endif
// A portable fixture exercises the production maintenance entry without a GUI.
int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--hold-client-lease") == 0) {
    crossdesk::platform::SingleInstanceGuard lease;
    std::string error;
    if (lease.TryAcquire(crossdesk::platform::InstanceRole::kClient, error) !=
        crossdesk::platform::InstanceResult::kAcquired) return 4;
    std::cout << "ready\n" << std::flush;
    std::cin.get();
    return 0;
  }
  return argc > 1 && std::strcmp(argv[1], "--identity-migration") == 0
      ? crossdesk::HandleIdentityMigration(argc, argv) : 2;
}
