#include "rex/system/module_name_rule.h"

#include <cstdio>

using rex::system::ModuleFileName;
using rex::system::SameModuleFile;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

}

int main() {
  constexpr char kBack = 0x5C;
  const char game[] = {'G', 'A', 'M', 'E', ':', kBack, 'z', '0', '1', '6', '0', '.', 'x', 'e', 'x', 0};
  Check(ModuleFileName(game) == "z0160.xex", "a backslash path's file name");
  Check(ModuleFileName("game:/zone/z0160.xex") == "z0160.xex", "a slash path's file name");
  Check(ModuleFileName("z0160.xex") == "z0160.xex", "a bare name");
  Check(SameModuleFile(game, "game:/data/Z0160.XEX"), "another folder, another case: the same module");
  Check(!SameModuleFile(game, "game:/z0161.xex"), "another zone: not");
  Check(!SameModuleFile("game:/z0160.xex", "game:/z0160.xexp"), "another extension: not");
  Check(!SameModuleFile("game:/", "game:/"), "an empty name never matches");
  Check(!SameModuleFile("", ""), "empty paths never match");
  if (failures) {
    std::printf("module_name_rule: %d failed\n", failures);
    return 1;
  }
  std::printf("module_name_rule: all pass\n");
  return 0;
}
