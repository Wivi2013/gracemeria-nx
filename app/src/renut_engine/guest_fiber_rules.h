#pragma once

#include <cstdint>
#include <string_view>

namespace renut::guest_fibers {

inline bool PlausibleGuestAddress(uint32_t a) {
  return a >= 0x10000u && a < 0xFFFF0000u && (a & 3u) == 0;
}

inline uint32_t ParseGuestAddress(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
    s.remove_suffix(1);
  if (s.size() > 4 && (s.substr(0, 4) == "sub_" || s.substr(0, 4) == "SUB_"))
    s.remove_prefix(4);
  else if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    s.remove_prefix(2);
  if (s.empty() || s.size() > 8)
    return 0;
  uint32_t v = 0;
  for (char c : s) {
    uint32_t d;
    if (c >= '0' && c <= '9')
      d = uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = uint32_t(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      d = uint32_t(c - 'A' + 10);
    else
      return 0;
    v = (v << 4) | d;
  }
  return PlausibleGuestAddress(v) ? v : 0;
}

inline bool ContextRemade(bool have_record, uint64_t stored_r1, uint64_t guest_r1) {
  return have_record && stored_r1 != guest_r1;
}

inline bool ChooseStart(uint32_t entry, uint32_t stub, uint32_t stub_call, uint32_t *run) {
  if (stub && stub_call && entry == stub) {
    *run = stub_call;
    return true;
  }
  *run = PlausibleGuestAddress(entry) ? entry : 0;
  return false;
}

}
