namespace inflate_host {
struct Done {
  uint32_t consumed, produced, adler;
};
bool Decode(const uint8_t* in, uint32_t in_n, uint8_t* out, uint32_t out_n, uint32_t wbits, Done& d);
bool VerifyTake();
void VerifyCheck(const uint8_t* in, uint32_t in_n, const uint8_t* guest_out, uint32_t avail_out, uint32_t wbits,
                 int32_t guest_ret, const uint32_t* strm_before, const uint32_t* state_before,
                 const uint32_t* strm_after, const uint32_t* state_after);
}

namespace n_821B12D0 {

inline constexpr uint32_t kHead = 0, kDone = 26;
inline thread_local bool t_inner = false;

[[gnu::always_inline]] inline bool Apart(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return uint64_t(a) + n <= b || uint64_t(b) + m <= a;
}

template <class C, class S>
inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!On(kN821B12D0)) [[unlikely]] return false;
  if constexpr (!std::is_same_v<S, ::banjo::hot::Fast>) {
    return false;
  } else {
    using pgr3::LdW;
    using pgr3::StW;
    if (t_inner) [[unlikely]] return false;
    const uint32_t strm = ctx.r3.u32;
    if (!strm || !detail::Straight(strm, 56)) return false;
    const uint32_t state = LdW(base, strm + 28);
    if (!state || !detail::Straight(state, 56)) return false;
    const uint32_t next_in = LdW(base, strm + 0), avail_in = LdW(base, strm + 4);
    const uint32_t next_out = LdW(base, strm + 12), avail_out = LdW(base, strm + 16);
    if (!next_in || !avail_in || !next_out || !avail_out) return false;
    if (LdW(base, state + 0) != kHead || LdW(base, state + 8) != 1u || LdW(base, state + 32) != 0) return false;
    const uint32_t wbits = LdW(base, state + 28);
    if (wbits < 8 || wbits > 15) return false;
    if (!detail::Straight(next_in, avail_in) || !detail::Straight(next_out, avail_out)) return false;
    if (!Apart(next_in, avail_in, next_out, avail_out) || !Apart(strm, 56, next_out, avail_out) ||
        !Apart(state, 56, next_out, avail_out) || !Apart(strm, 56, state, 56))
      return false;

    if (inflate_host::VerifyTake()) [[unlikely]] {
      uint32_t sb[14], stb[14], sa[14], sta[14];
      for (uint32_t i = 0; i < 14; ++i) {
        sb[i] = LdW(base, strm + 4 * i);
        stb[i] = LdW(base, state + 4 * i);
      }
      t_inner = true;
      C::__imp__sub_821B12D0(ctx, base, s);
      t_inner = false;
      for (uint32_t i = 0; i < 14; ++i) {
        sa[i] = LdW(base, strm + 4 * i);
        sta[i] = LdW(base, state + 4 * i);
      }
      inflate_host::VerifyCheck(::banjo::hot::Raw(base, next_in), avail_in, ::banjo::hot::Raw(base, next_out),
                                avail_out, wbits, int32_t(ctx.r3.u32), sb, stb, sa, sta);
      return true;
    }

    inflate_host::Done d;
    if (!inflate_host::Decode(::banjo::hot::Raw(base, next_in), avail_in, ::banjo::hot::Raw(base, next_out),
                              avail_out, wbits, d))
      return false;
    s.Hand(kN821B12D0, d.produced);
    if (d.produced) ::banjo::hot::Card(base, next_out, d.produced);
    StW(base, strm + 0, next_in + d.consumed);
    StW(base, strm + 4, avail_in - d.consumed);
    StW(base, strm + 8, LdW(base, strm + 8) + d.consumed);
    StW(base, strm + 12, next_out + d.produced);
    StW(base, strm + 16, avail_out - d.produced);
    StW(base, strm + 20, LdW(base, strm + 20) + d.produced);
    StW(base, strm + 44, 64);
    StW(base, strm + 48, d.adler);
    StW(base, state + 0, kDone);
    StW(base, state + 4, 1);
    StW(base, state + 16, 0);
    StW(base, state + 20, d.adler);
    StW(base, state + 24, LdW(base, state + 24) + d.produced);
    StW(base, state + 48, 0);
    StW(base, state + 52, 0);
    ctx.r3.u64 = 1;
    return true;
  }
}

}
