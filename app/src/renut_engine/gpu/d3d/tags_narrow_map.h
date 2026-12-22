#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace renut::gpu::native {

struct TagsNarrowMap {
  uint64_t tags = 0;
  uint64_t chunks[64] = {};
};

namespace tags_narrow_detail {
inline std::string_view Trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}
inline bool Number(std::string_view s, uint64_t *out) {
  s = Trim(s);
  uint64_t base = 10;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s.remove_prefix(2);
  }
  if (s.empty() || s.size() > 10) return false;
  uint64_t v = 0;
  for (char c : s) {
    uint64_t d;
    if (c >= '0' && c <= '9') d = uint64_t(c - '0');
    else if (base == 16 && c >= 'a' && c <= 'f') d = uint64_t(c - 'a' + 10);
    else if (base == 16 && c >= 'A' && c <= 'F') d = uint64_t(c - 'A' + 10);
    else return false;
    v = v * base + d;
  }
  if (v > 0xFFFFFFFFull) return false;
  *out = v;
  return true;
}
}

template <class TouchBitsFn>
bool ParseTagsNarrowMap(std::string_view text, TouchBitsFn touch_bits, uint32_t limit, TagsNarrowMap *out,
                        std::string *error) {
  using tags_narrow_detail::Number;
  using tags_narrow_detail::Trim;
  TagsNarrowMap map;
  auto fail = [&](std::string why) {
    *out = TagsNarrowMap{};
    *error = std::move(why);
    return false;
  };
  text = Trim(text);
  while (!text.empty()) {
    const size_t semi = text.find(';');
    const std::string_view entry = Trim(text.substr(0, semi));
    text = semi == std::string_view::npos ? std::string_view() : text.substr(semi + 1);
    if (entry.empty()) continue;
    const size_t eq = entry.find('=');
    uint64_t tag = 0;
    if (eq == std::string_view::npos || !Number(entry.substr(0, eq), &tag))
      return fail("an entry without TAG=: '" + std::string(entry) + "'");
    if (tag > 63) return fail("tag " + std::to_string(tag) + " is above 63");
    if (map.tags & (uint64_t(1) << tag)) return fail("tag " + std::to_string(tag) + " named twice");
    uint64_t chunks = 0;
    std::string_view ranges = entry.substr(eq + 1);
    if (Trim(ranges).empty()) return fail("tag " + std::to_string(tag) + " has no range");
    while (!ranges.empty()) {
      const size_t comma = ranges.find(',');
      const std::string_view range = Trim(ranges.substr(0, comma));
      ranges = comma == std::string_view::npos ? std::string_view() : ranges.substr(comma + 1);
      const size_t plus = range.find('+');
      uint64_t offset = 0, size = 0;
      if (plus == std::string_view::npos || !Number(range.substr(0, plus), &offset) ||
          !Number(range.substr(plus + 1), &size))
        return fail("tag " + std::to_string(tag) + ": not OFFSET+SIZE: '" + std::string(range) + "'");
      if (size == 0 || offset + size > limit)
        return fail("tag " + std::to_string(tag) + ": range '" + std::string(range) + "' is empty or past the device");
      const uint64_t bits = touch_bits(uint32_t(offset), uint32_t(size));
      if (bits == 0)
        return fail("tag " + std::to_string(tag) + ": range '" + std::string(range) + "' holds no chunk");
      chunks |= bits;
    }
    map.tags |= uint64_t(1) << tag;
    map.chunks[tag] = chunks;
  }
  *out = map;
  error->clear();
  return true;
}

}
