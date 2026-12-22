#pragma once

#include <cstdint>

namespace banjo::hot::merged_loads {

[[gnu::always_inline]] inline simde__m128i RightBytesMask(uint32_t a) {
  return simde_mm_cmpgt_epi8(simde_mm_set1_epi8(int8_t(a & 0xFu)),
                             simde_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}

#if defined(RENUT_HOT_MERGED_LOADS_VERIFY)
bool VerifyKey();
void Checked(bool same, uint32_t e1);
#endif

[[gnu::always_inline]] inline void Check([[maybe_unused]] uint8_t* base, [[maybe_unused]] uint32_t e1,
                                         [[maybe_unused]] simde__m128i w) {
#if defined(RENUT_HOT_MERGED_LOADS_VERIFY)
  if (!VerifyKey()) [[likely]]
    return;
  const uint32_t e2 = e1 + 16u;
  const simde__m128i l = REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(e1 & ~0xFu)),
                                           &VectorMaskL[(e1 & 0xFu) * 16]);
  const simde__m128i r = (e2 & 0xFu) ? REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(e2 & ~0xFu)),
                                                         &VectorMaskR[(e2 & 0xFu) * 16])
                                     : simde_mm_setzero_si128();
  const simde__m128i m = RightBytesMask(e1);
  auto same = [](simde__m128i a, simde__m128i b) {
    return simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(a, b)) == 0xFFFF;
  };
  Checked(same(simde_mm_or_si128(l, r), w) && same(l, simde_mm_andnot_si128(m, w)) &&
              same(r, simde_mm_and_si128(m, w)),
          e1);
#endif
}

}
