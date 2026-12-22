#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace blur_copy {

[[gnu::always_inline]] inline void Copy64s(void* dst, const void* src, size_t len) {
#if defined(__aarch64__) && !defined(BLUR_BLOCK_COPY_LIBC)
  if ((len & 63) == 0) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; i += 64) {
      const uint8x16_t a = vld1q_u8(s + i), b = vld1q_u8(s + i + 16), c = vld1q_u8(s + i + 32), e = vld1q_u8(s + i + 48);
      vst1q_u8(d + i, a);
      vst1q_u8(d + i + 16, b);
      vst1q_u8(d + i + 32, c);
      vst1q_u8(d + i + 48, e);
    }
    return;
  }
#endif
  std::memcpy(dst, src, len);
}

}
