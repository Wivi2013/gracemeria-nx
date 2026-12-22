#include "rex/filesystem/cache_id_rule.h"

#include <cstdio>
#include <string>

using rex::filesystem::CacheIdKey;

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
  const std::string rel = "info/catalog.dlc";
  const std::string a = "content/0000000000000001/info/catalog.dlc";
  const std::string b = "content/0000000000000002/info/catalog.dlc";
  Check(CacheIdKey(true, rel, a) == a && CacheIdKey(true, rel, b) == b && CacheIdKey(true, rel, a) != CacheIdKey(true, rel, b),
        "on: two packages' same name are two keys");
  Check(CacheIdKey(false, rel, a) == rel && CacheIdKey(false, rel, b) == rel, "off: the name within the device");
  Check(CacheIdKey(true, rel, std::string()) == rel, "on, no absolute path: the relative one");
  Check(CacheIdKey(false, rel, std::string()) == rel, "off, no absolute path: the relative one");
  if (failures) {
    std::printf("cache_id_rule: %d failed\n", failures);
    return 1;
  }
  std::printf("cache_id_rule: all pass\n");
  return 0;
}
