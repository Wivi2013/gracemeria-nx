#include <rex/kernel/xam/wsa_wait_rule.h>

#include <cstdio>

namespace ww = rex::kernel::xam::wsa_wait;

static int g_failed = 0;
#define CHECK(c)                                                  \
  do {                                                            \
    if (!(c)) {                                                   \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);            \
      ++g_failed;                                                 \
    }                                                             \
  } while (0)

int main() {
  CHECK(ww::NtWaitType(1) == 0 && ww::NtWaitType(0) == 1 && ww::NtWaitType(7) == 0);
  CHECK(ww::SliceMs(true, 0) == 10 && ww::SliceMs(false, 25) == 10 && ww::SliceMs(false, 3) == 3);

  uint32_t left = 25;
  ww::Step s = ww::OnStatus(ww::kStatusTimeout, false, left, ww::SliceMs(false, left));
  CHECK(!s.done && left == 15);
  s = ww::OnStatus(ww::kStatusTimeout, false, left, ww::SliceMs(false, left));
  CHECK(!s.done && left == 5);
  s = ww::OnStatus(ww::kStatusTimeout, false, left, ww::SliceMs(false, left));
  CHECK(s.done && !s.failed && s.value == ww::kWaitTimeout && left == 0);
  left = 0;
  s = ww::OnStatus(ww::kStatusTimeout, false, left, ww::SliceMs(false, left));
  CHECK(s.done && s.value == ww::kWaitTimeout);
  left = ww::kInfinite;
  s = ww::OnStatus(ww::kStatusTimeout, true, left, ww::kSliceMs);
  CHECK(!s.done && left == ww::kInfinite);

  left = 100;
  CHECK(ww::OnStatus(0, false, left, 10).value == 0 && ww::OnStatus(5, false, left, 10).value == 5);
  CHECK(ww::OnStatus(63, false, left, 10).done && ww::OnStatus(63, false, left, 10).value == 63);
  CHECK(ww::OnStatus(0x80 + 3, false, left, 10).value == 0x83);
  CHECK(ww::OnStatus(ww::kStatusUserApc, false, left, 10).value == ww::kWaitIoCompletion);
  CHECK(ww::OnStatus(ww::kStatusAlerted, false, left, 10).value == ww::kWaitIoCompletion);
  const ww::Step f = ww::OnStatus(0xC0000008u, false, left, 10);
  CHECK(f.done && f.failed && f.value == ww::kWaitFailed);
  CHECK(left == 100);

  if (g_failed == 0)
    std::printf("wsa_wait_rule_test: PASS\n");
  return g_failed ? 1 : 0;
}
