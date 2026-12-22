// Compiles a list of shader variants into the console's cache (deko3d_shaders.bin, version 1), with the compiler and
// the rules of the console's renderer (plume_deko3d.cpp loadVariant, banjo_renut_deko3d.cpp LoadCache).
// Usage: shader-cache <GLSL folder> <variant list> <cache>
// A line of the list is "<vs|ps>_<hash> <constant>=<value>,...", as deko3d_variants_prepare.txt has it.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>

#include "uam_api.h"

static const char kHead[] = "BDKC\1\0\0\0uam110-sw8-bnx7";  // with its final 0: magic, version, the compiler's tag
static const std::string kDefine = "#define SPIRV_CROSS_CONSTANT_ID_";

static std::map<uint32_t, uint32_t> defaults(const std::string &glsl) {
  std::map<uint32_t, uint32_t> found;
  for (size_t at = glsl.find(kDefine); at != std::string::npos; at = glsl.find(kDefine, at)) {
    char *end;
    const uint32_t id = uint32_t(strtoul(glsl.c_str() + at + kDefine.size(), &end, 10));
    found[id] = uint32_t(strtoul(end, &end, 0));
    at = size_t(end - glsl.c_str());
  }
  return found;
}

static uint64_t key_of(const std::string &text) {
  uint64_t hash = 0xcbf29ce484222325ull;
  for (const char c : text)
    hash = (hash ^ uint8_t(c)) * 0x100000001b3ull;
  return hash;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "Usage: shader-cache <GLSL folder> <variant list> <cache>\n");
    return 1;
  }
  std::ifstream list(argv[2]);
  std::ofstream cache(argv[3], std::ios::binary);
  cache.write(kHead, sizeof(kHead));
  uam::init(true);
  std::set<uint64_t> written;
  std::string line;
  while (std::getline(list, line)) {
    if (line.empty())
      continue;
    const size_t space = line.find(' ');
    const std::string name = line.substr(0, space);
    std::ifstream file(std::string(argv[1]) + "/" + name + ".glsl", std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    const size_t first_line = text.find('\n');
    if (first_line == std::string::npos) {
      fprintf(stderr, "%s: no GLSL\n", line.c_str());
      return 1;
    }
    std::map<uint32_t, uint32_t> wanted;
    const char *at = space == std::string::npos ? "" : line.c_str() + space + 1;
    while (*at) {
      char *end;
      const uint32_t id = uint32_t(strtoul(at, &end, 10));
      if (*end != '=')
        break;
      wanted[id] = uint32_t(strtoul(end + 1, &end, 10));
      at = *end == ',' ? end + 1 : end;
    }
    std::string defines;
    for (const auto &[id, value] : defaults(text))
      if (const auto it = wanted.find(id); it != wanted.end() && it->second != value)
        defines += kDefine + std::to_string(id) + " " + std::to_string(it->second) + "u\n";
    text.insert(first_line + 1, defines);

    const uint64_t key = key_of(text);
    if (!written.insert(key).second)
      continue;
    const uam::Result result =
        uam::compile(name.compare(0, 2, "vs") == 0 ? uam::Stage::Vertex : uam::Stage::Fragment, text.c_str());
    if (!result.ok) {
      fprintf(stderr, "%s: %s\n", line.c_str(), result.log.c_str());
      return 1;
    }
    const uint32_t size = uint32_t(result.dksh.size());
    cache.write(reinterpret_cast<const char *>(&key), 8);
    cache.write(reinterpret_cast<const char *>(&size), 4);
    cache.write(reinterpret_cast<const char *>(result.dksh.data()), size);
  }
  cache.close();
  return cache ? 0 : 1;
}
