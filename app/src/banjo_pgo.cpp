#include "banjo_pgo.h"

#if defined(BANJO_PGO_GENERATE)

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

extern "C" {
#include <gcov.h>
}

#include <rex/filesystem.h>
#if defined(__SWITCH__) && !defined(BANJO_PGO_STD_THREAD)
#define BANJO_PGO_LIBNX_THREAD 1
#include <switch.h>
#endif

extern "C" const struct gcov_info* const __start_gcov_info[];
extern "C" const struct gcov_info* const __stop_gcov_info[];

namespace banjo::pgo {
namespace {

constexpr auto kPeriod = std::chrono::minutes(2);

std::mutex g_dump_mutex;
std::filesystem::path g_file;
std::mutex g_thread_mutex;
std::condition_variable g_wake;
bool g_stop = false;
std::thread g_thread;
#if defined(BANJO_PGO_LIBNX_THREAD)
Thread *g_libnx_thread = nullptr;
#endif

struct Stream {
  std::FILE* file = nullptr;
  bool ok = true;
  std::vector<std::unique_ptr<unsigned char[]>> allocations;
};

void Write(const void* data, unsigned length, void* arg) {
  auto* s = static_cast<Stream*>(arg);
  if (s->ok && length && std::fwrite(data, 1, length, s->file) != length) s->ok = false;
}

void Filename(const char* name, void* arg) {
  __gcov_filename_to_gcfn(name, Write, arg);
}

void* Allocate(unsigned length, void* arg) {
  auto* s = static_cast<Stream*>(arg);
  s->allocations.push_back(std::make_unique<unsigned char[]>(length ? length : 1));
  return s->allocations.back().get();
}

}

void DumpNow() {
  std::lock_guard<std::mutex> lock(g_dump_mutex);
  if (g_file.empty()) return;
  std::filesystem::path temporary = g_file;
  temporary += ".tmp";
  Stream stream;
  stream.file = std::fopen(temporary.string().c_str(), "wb");
  if (!stream.file) return;
  static std::vector<char> buffer(1 << 20);
  std::setvbuf(stream.file, buffer.data(), _IOFBF, buffer.size());
  const gcov_info* const* info = __start_gcov_info;
  const gcov_info* const* const end = __stop_gcov_info;
  __asm__("" : "+r"(info));
  for (; info != end && stream.ok; ++info) {
    if (*info) __gcov_info_to_gcda(*info, Filename, Write, Allocate, &stream);
  }
  const bool closed = std::fclose(stream.file) == 0;
  if (!stream.ok || !closed) return;
  std::error_code ec;
  std::filesystem::rename(temporary, g_file, ec);
  if (ec) {
    std::filesystem::remove(g_file, ec);
    std::filesystem::rename(temporary, g_file, ec);
  }
}

void Loop() {
  std::unique_lock<std::mutex> lock(g_thread_mutex);
  while (!g_wake.wait_for(lock, kPeriod, [] { return g_stop; })) {
    lock.unlock();
    DumpNow();
    lock.lock();
  }
}

void Start() {
  const std::filesystem::path folder = rex::filesystem::GetExecutableFolder() / "pgo";
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  for (int n = 1; n < 100000; ++n) {
    const std::filesystem::path candidate = folder / ("banjo_pgo_" + std::to_string(n) + ".stream");
    std::filesystem::path temporary = candidate;
    temporary += ".tmp";
    if (!std::filesystem::exists(candidate, ec) && !std::filesystem::exists(temporary, ec)) {
      g_file = candidate;
      break;
    }
  }
  if (g_file.empty()) return;
#if defined(BANJO_PGO_LIBNX_THREAD)
  static Thread thread;
  if (R_SUCCEEDED(threadCreate(&thread, [](void *) { Loop(); }, nullptr, nullptr, 0x10000, 0x3B, -2))) {
    if (R_SUCCEEDED(threadStart(&thread))) {
      g_libnx_thread = &thread;
      return;
    }
    threadClose(&thread);
  }
#endif
  g_thread = std::thread(Loop);
}

void Stop() {
  {
    std::lock_guard<std::mutex> lock(g_thread_mutex);
    g_stop = true;
  }
  g_wake.notify_all();
  if (g_thread.joinable()) g_thread.join();
#if defined(BANJO_PGO_LIBNX_THREAD)
  if (g_libnx_thread) {
    threadWaitForExit(g_libnx_thread);
    threadClose(g_libnx_thread);
    g_libnx_thread = nullptr;
  }
#endif
  DumpNow();
}

}

#else

namespace banjo::pgo {
void Start() {}
void DumpNow() {}
void Stop() {}
}

#endif
