#pragma once

#if defined(__SWITCH__)

#include <string>

namespace os::switch_stall_watch
{
    void Start(double seconds, double quiet_seconds, bool waits);

    void OnFrame();

    uint64_t FrameCount();

    void SetStateReporter(void (*reporter)(std::string& out));
}

#endif
