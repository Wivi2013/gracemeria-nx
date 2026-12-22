#include <cstdint>
#include <ctime>

#include <rex/platform.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

namespace rex::kernel::xboxkrnl {

int32_t HostTimeZoneBiasMinutes() {
#if REX_PLATFORM_SWITCH
  u64 now = 0;
  if (R_FAILED(timeGetCurrentTime(TimeType_Default, &now)))
    now = static_cast<u64>(std::time(nullptr));
  TimeCalendarTime cal{};
  TimeCalendarAdditionalInfo info{};
  if (R_SUCCEEDED(timeToCalendarTimeWithMyRule(now, &cal, &info)))
    return -(info.offset / 60);
#endif
  return 0;
}

}
