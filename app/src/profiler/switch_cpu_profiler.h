#pragma once

#if defined(__SWITCH__)

#include <cstddef>
#include <cstdint>
#include <string>

namespace os::switch_cpu_profiler
{
    void RegisterCurrentThread(const char* name);
    void RegisterCurrentThreadWithAddress(const char* prefix, uint32_t guestAddress);
    void UnregisterCurrentThread();
    void RegisterThread(uint32_t handle, const char* name);
    void UnregisterThread(uint32_t handle);

    void Start(bool sampler);

    void SetSlowFrameThreshold(uint32_t milliseconds);
    void FrameWorkEnd();
    void FrameWorkStart();

    void AppendThreadCpuUsage(std::string& out);

    struct ThreadInfo
    {
        uint32_t handle;
        char name[48];
    };
    size_t CopyThreads(ThreadInfo* out, size_t capacity);

    uint64_t TotalThreadTicks();
    uint64_t CurrentThreadTicks();
    uint32_t CurrentThreadHandle();
    uint64_t ThreadTicksOfHandle(uint32_t handle);

    bool TryGetCurrentThreadName(char* out, size_t size);

    uint64_t ModuleBase();
    uint64_t ModuleSize();

    void WriteLog(const char* text, size_t size);
    inline void WriteLog(const std::string& text) { WriteLog(text.data(), text.size()); }
    void WriteLogF(const char* format, ...) __attribute__((format(printf, 1, 2)));
}

#endif
