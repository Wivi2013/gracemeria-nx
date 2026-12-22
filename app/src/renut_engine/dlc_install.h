#pragma once

#include <filesystem>

namespace rex {
class Runtime;
}

namespace renut::dlc {

void SetUserDataRoot(const std::filesystem::path &root);

void InstallPackages(rex::Runtime *runtime);

}
