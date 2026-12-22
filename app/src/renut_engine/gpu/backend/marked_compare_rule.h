#pragma once

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace renut::gpu::marked_compare {

template <typename OnBad>
uint64_t ParseBits(std::string_view text, const uint16_t (&at)[64], uint64_t read_bits, OnBad &&on_bad) {
  uint64_t bits = 0;
  size_t i = 0;
  while (i < text.size()) {
    size_t end = text.find_first_of(", ;", i);
    if (end == std::string_view::npos)
      end = text.size();
    const std::string item(text.substr(i, end - i));
    i = end + 1;
    if (item.empty())
      continue;
    char *stop = nullptr;
    const unsigned long offset = std::strtoul(item.c_str(), &stop, 0);
    uint64_t bit = 0;
    if (stop && *stop == '\0' && offset <= 0xFFFFu)
      for (uint32_t b = 0; b < 64; ++b)
        if (((read_bits >> b) & 1) && at[b] == offset)
          bit = uint64_t(1) << b;
    if (!bit) {
      on_bad(item);
      continue;
    }
    bits |= bit;
  }
  return bits;
}

inline bool LearnFits(uint64_t learned_before, uint64_t bit, int cap) {
  return cap > 0 && std::popcount(learned_before | bit) <= cap;
}

inline std::string ListText(uint64_t bits, const uint16_t (&at)[64]) {
  static const char digits[] = "0123456789ABCDEF";
  std::string text;
  for (uint64_t m = bits; m; m &= m - 1) {
    const uint32_t offset = at[std::countr_zero(m)];
    text += text.empty() ? "0x" : ",0x";
    bool begun = false;
    for (int shift = 12; shift >= 0; shift -= 4) {
      const uint32_t d = (offset >> shift) & 15u;
      if (d || begun || !shift) {
        text += digits[d];
        begun = true;
      }
    }
  }
  return text;
}

}
