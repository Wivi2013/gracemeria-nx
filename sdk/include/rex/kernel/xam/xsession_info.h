#pragma once

#include <cstdint>
#include <cstring>

namespace rex::kernel::xam {

constexpr uint32_t kXSessionInfoBytes = 60;
constexpr uint32_t kXSessionInfoAddrAt = 8;
constexpr uint32_t kXSessionInfoKeyAt = 44;
constexpr uint32_t kXSessionCreateHost = 0x1;

inline bool XnkidIsZero(const uint8_t *kid) {
  for (int i = 0; i < 8; ++i)
    if (kid[i])
      return false;
  return true;
}

inline void MakeSystemLinkXnkid(uint8_t *kid, uint64_t id) {
  kid[0] = 0x0A;
  kid[1] = 0x52;
  kid[2] = 0x58;
  for (int i = 0; i < 5; ++i)
    kid[3 + i] = uint8_t(id >> (32 - 8 * i));
}

inline void MakeLoopbackXnaddr(uint8_t *addr) {
  std::memset(addr, 0, 36);
  addr[0] = 127;
  addr[3] = 1;
  std::memset(addr + 10, 0xCC, 6);
}

inline bool SessionInfoWanted(uint32_t flags, const uint8_t *info) {
  return (flags & kXSessionCreateHost) || XnkidIsZero(info);
}

inline void FillSessionInfo(uint8_t *info, uint64_t id, const uint8_t *key16) {
  MakeSystemLinkXnkid(info, id);
  MakeLoopbackXnaddr(info + kXSessionInfoAddrAt);
  std::memcpy(info + kXSessionInfoKeyAt, key16, 16);
}

inline void NonZeroKey(uint8_t *key16) {
  for (int i = 0; i < 16; ++i)
    if (key16[i])
      return;
  key16[0] = 1;
}

inline uint64_t SessionNonce(uint64_t id) { return 0x5245584E4F4E0000ull | (id & 0xFFFFull); }

}
