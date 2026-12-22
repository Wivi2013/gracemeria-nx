#pragma once
#include <cstring>

#include "../feedingfrenzy_hot_common.h"

namespace feedingfrenzy::hot::n_822CCD58 {

inline bool Native(PPCContext& ctx, uint8_t* base) {
  const char* needle = reinterpret_cast<const char*>(Raw(base, ctx.r4.u32));
  if (!needle[0]) return true;
  const char* haystack = reinterpret_cast<const char*>(Raw(base, ctx.r3.u32));
  const char* found = std::strstr(haystack, needle);
  ctx.r3.u64 = found ? ctx.r3.u64 + uint64_t(found - haystack) : 0;
  return true;
}

inline void Writes(const PPCContext&, const uint8_t*, feedingfrenzy::hot::Writes&) {}

}
