#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
__declspec(dllexport)
#endif
uint64_t fnv1a64(const unsigned char *data, size_t size) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < size; ++i) {
    h ^= data[i];
    h *= 0x100000001b3ull;
  }
  return h;
}
