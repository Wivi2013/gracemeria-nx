#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include <cxxabi.h>
#include <malloc.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <new>

#include <switch.h>

extern "C" void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack,
                                  u64 pc);

extern "C" {
extern char *fake_heap_start, *fake_heap_end;
extern void* __malloc_av_[];
}

namespace {

char* g_heap_initial_end = nullptr;

void AppendHeapFigures(char* reason, size_t cap) {
  const struct mallinfo mi = mallinfo();
  char* const brk = static_cast<char*>(sbrk(0));
  char* const end = fake_heap_end;
  char* const top = static_cast<char*>(__malloc_av_[2]);
  const double mb = 1.0 / (1024.0 * 1024.0);
  const double room = (brk && end > brk) ? double(end - brk) * mb : 0.0;
  const long long top_end_vs_break =
      (top && brk) ? (long long)((top + mi.keepcost) - brk) : 0;
  const double region = (g_heap_initial_end && g_heap_initial_end > end) ? double(g_heap_initial_end - end) * mb : 0.0;
  const double whole = (g_heap_initial_end && fake_heap_start) ? double(g_heap_initial_end - fake_heap_start) * mb : 0.0;
  const size_t used = std::strlen(reason);
  if (used + 1 >= cap) return;
  std::snprintf(reason + used, cap - used,
                "\nheap at the failure: room %.1f MB (the heap's end minus the break); malloc's arena %.1f MB, in use "
                "%.1f MB, free pieces %.1f MB, top chunk %.1f MB ending at the break %+lld bytes; GPU region %.1f MB "
                "of the heap's %.1f MB",
                room, double(mi.arena) * mb, double(mi.uordblks) * mb, double(mi.fordblks) * mb,
                double(mi.keepcost) * mb, top_end_vs_break, region, whole);
}

[[noreturn]] void RexSwitchTerminate() {
  char reason[768] = "std::terminate without an active exception";
  if (std::exception_ptr current = std::current_exception()) {
    const std::type_info* type = abi::__cxa_current_exception_type();
    int status = -1;
    char* demangled = type ? abi::__cxa_demangle(type->name(), nullptr, nullptr, &status) : nullptr;
    const char* type_name = demangled ? demangled : (type ? type->name() : "?");
    try {
      std::rethrow_exception(current);
    } catch (const std::bad_alloc& e) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s: %s", type_name, e.what());
      AppendHeapFigures(reason, sizeof(reason));
    } catch (const std::exception& e) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s: %s", type_name, e.what());
    } catch (...) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s", type_name);
    }
    std::free(demangled);
  }
  RexSwitchCrashLog(reason, nullptr, reinterpret_cast<u64>(__builtin_frame_address(0)),
                    reinterpret_cast<u64>(__builtin_return_address(0)));
  diagAbortWithResult(MAKERESULT(Module_Libnx, 104));
}

__attribute__((constructor(101))) void RexSwitchInstallTerminate() {
  std::set_terminate(RexSwitchTerminate);
}

}

extern "C" {

u32 __nx_applet_type = AppletType_Application;

size_t __nx_heap_size = 1024ull * 1024 * 1024;

void __libnx_initheap(void) {
  void* addr = nullptr;
  size_t size = 0;
  if (envHasHeapOverride()) {
    addr = envGetHeapOverrideAddr();
    size = envGetHeapOverrideSize();
  } else {
    u64 available = 0, used = 0;
    svcGetInfo(&available, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    if (available > used + 0x200000) size = (available - used - 0x200000) & ~size_t(0x1FFFFF);
    if (size < __nx_heap_size) size = __nx_heap_size;
    Result rc = svcSetHeapSize(&addr, size);
    if (R_FAILED(rc) && size != __nx_heap_size) {
      size = __nx_heap_size;
      rc = svcSetHeapSize(&addr, size);
    }
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }
  fake_heap_start = static_cast<char*>(addr);
  fake_heap_end = static_cast<char*>(addr) + size;
  g_heap_initial_end = fake_heap_end;
}

}
