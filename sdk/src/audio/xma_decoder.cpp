/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/audio/xma/context.h>
#include <rex/audio/xma/decoder.h>
#include <rex/cvar.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <rex/math.h>
#include <rex/memory/ring_buffer.h>
#include <rex/platform.h>
#include <rex/string/buffer.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/thread_state.h>
#include <rex/system/xthread.h>

#include <atomic>
#include <chrono>
#if defined(__SWITCH__)
#include <switch.h>
extern "C" int RexSwitchSystemCoreDutyCapPct(void);
extern "C" void RexSwitchThrottleSystemCoreSlice(uint64_t active_ticks);
#endif

extern "C" {
#include "libavutil/cpu.h"
#include "libavutil/log.h"
}

REXCVAR_DEFINE_BOOL(ffmpeg_verbose, false, "Audio", "Verbose FFmpeg output (debug and above)");
REXCVAR_DEFINE_BOOL(audio_ffmpeg_simd, true, "Audio",
                    "Diagnostic: false = the FFmpeg XMA decoder uses C code only, without "
                    "NEON or SSE (to compare the audio)");
REXCVAR_DECLARE(bool, audio_diag_critical_priority);
#if REX_PLATFORM_SWITCH
#define REX_XMA_IN_WORKER_BY_DEFAULT 1
#else
#define REX_XMA_IN_WORKER_BY_DEFAULT 0
#endif
REXCVAR_DEFINE_BOOL(audio_xma_kick_wake_idle_only, false, "Audio",
                    "XMA (audio_xma_in_worker 1 or 2): a kick signals the XMA Decoder thread only when it waits; a busy "
                    "worker finds the kick's marks in its next pass (no wake is lost: a handshake on the marks). The "
                    "same decodes, fewer signals")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(audio_xma_in_worker, REX_XMA_IN_WORKER_BY_DEFAULT, "Audio",
                     "Who decodes the XMA when a kick arrives (XMAEnableContext): 0 = the requesting thread, "
                     "as before; 1 = the XMA Decoder thread, which on the Switch runs at 0x2B and is not preempted by "
                     "the GPU ring; 2 = the worker, and the thread that requests the kick only finishes the "
                     "contexts the worker has not picked up (for the PC, where those priorities do not exist); "
                     "3 = inline on the requesting thread without waking the XMA Decoder worker (for Switch Core 3 audio offload where mixer and worker share Core 3, eliminating ~65k ctx switches/10s)");

namespace rex::audio {

XmaDecoder::XmaDecoder(runtime::FunctionDispatcher* function_dispatcher)
    : memory_(function_dispatcher->memory()), function_dispatcher_(function_dispatcher) {}

XmaDecoder::~XmaDecoder() = default;

void av_log_callback(void* avcl, int level, const char* fmt, va_list va) {
  if (!REXCVAR_GET(ffmpeg_verbose) && level > AV_LOG_WARNING) {
    return;
  }

  string::StringBuffer buff;
  buff.AppendVarargs(fmt, va);
  auto msg = buff.to_string_view();

  switch (level) {
    case AV_LOG_ERROR:
      REXAPU_ERROR("ffmpeg: {}", msg);
      break;
    case AV_LOG_WARNING:
      REXAPU_WARN("ffmpeg: {}", msg);
      break;
    case AV_LOG_INFO:
      REXAPU_INFO("ffmpeg: {}", msg);
      break;
    case AV_LOG_VERBOSE:
    case AV_LOG_DEBUG:
    default:
      REXAPU_DEBUG("ffmpeg: {}", msg);
      break;
  }
}

X_STATUS XmaDecoder::Setup(system::KernelState* kernel_state) {
  av_log_set_callback(av_log_callback);
  if (!REXCVAR_GET(audio_ffmpeg_simd)) {
    av_force_cpu_flags(0);
    REXAPU_INFO("XMA: FFmpeg without SIMD (audio_ffmpeg_simd = false)");
  }

  memory()->AddVirtualMappedRange(
      0x7FEA0000,
      0xFFFF0000,
      0x0000FFFF,
      this,
      reinterpret_cast<runtime::MMIOReadCallback>(MMIOReadRegisterThunk),
      reinterpret_cast<runtime::MMIOWriteCallback>(MMIOWriteRegisterThunk));
  REXAPU_DEBUG("XMA: Registered MMIO handlers at 0x7FEA0000-0x7FEAFFFF");

  context_data_first_ptr_ = memory()->SystemHeapAlloc(sizeof(XMA_CONTEXT_DATA) * kContextCount, 256,
                                                      memory::kSystemHeapPhysical);
  context_data_last_ptr_ = context_data_first_ptr_ + (sizeof(XMA_CONTEXT_DATA) * kContextCount - 1);
  register_file_[XmaRegister::ContextArrayAddress] =
      memory()->GetPhysicalAddress(context_data_first_ptr_);

  for (size_t i = 0; i < kContextCount; ++i) {
    uint32_t guest_ptr = context_data_first_ptr_ + i * sizeof(XMA_CONTEXT_DATA);
    XmaContext& context = contexts_[i];
    if (context.Setup(i, memory(), guest_ptr)) {
      assert_always();
    }
  }
  register_file_[XmaRegister::NextContextIndex] = 1;
  context_bitmap_.Resize(kContextCount);

  worker_running_ = true;
  work_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(work_event_);
  worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state, 128 * 1024, 0, [this]() {
        WorkerThreadMain();
        return 0;
      }));
  worker_thread_->set_name("XMA Decoder");

  worker_thread_->Create();
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(audio_diag_critical_priority) && worker_thread_->thread()) {
    worker_thread_->thread()->set_priority(15);
  }
#endif

  return X_STATUS_SUCCESS;
}

namespace {

struct alignas(64) MeasurementXma {
  std::atomic<uint64_t> kicks{0};
  std::atomic<uint64_t> kick_contexts{0};
  std::atomic<uint64_t> kick_ns{0};
  std::atomic<uint64_t> kick_max_ns{0};
  std::atomic<uint64_t> locks{0};
  std::atomic<uint64_t> lock_contexts{0};
  std::atomic<uint64_t> lock_ns{0};
  std::atomic<uint64_t> lock_max_ns{0};
  std::atomic<uint64_t> contexts_backup{0};
};

struct alignas(64) MeasurementXmaReport {
  std::atomic<int64_t> last_ms{0};
  std::atomic<uint32_t> report_epoch{0};
  std::atomic<uint64_t> seen_contexts{0}, seen_work_ns{0}, seen_latency_ns{0}, seen_latency_n{0};
};

struct alignas(64) MeasurementXmaWorker {
  std::atomic<uint64_t> contexts_worker{0};
  std::atomic<uint64_t> work_ns{0};
  std::atomic<uint64_t> work_max_ns{0};
  std::atomic<uint64_t> latency_ns{0};
  std::atomic<uint64_t> latency_max_ns{0};
  std::atomic<uint64_t> latency_n{0};
  uint32_t epoch = 0;
};

MeasurementXma g_measurement_xma;
MeasurementXmaReport g_measurement_xma_report;
MeasurementXmaWorker g_measurement_xma_worker;

void AddOwn(std::atomic<uint64_t>& counter, uint64_t value) {
  counter.store(counter.load(std::memory_order_relaxed) + value, std::memory_order_relaxed);
}

void MaxOwn(std::atomic<uint64_t>& max, uint64_t value) {
  if (value > max.load(std::memory_order_relaxed)) {
    max.store(value, std::memory_order_relaxed);
  }
}

void WorkerPeriod() {
  MeasurementXmaWorker& w = g_measurement_xma_worker;
  const uint32_t epoch = g_measurement_xma_report.report_epoch.load(std::memory_order_relaxed);
  if (epoch != w.epoch) {
    w.epoch = epoch;
    w.work_max_ns.store(0, std::memory_order_relaxed);
    w.latency_max_ns.store(0, std::memory_order_relaxed);
  }
}

constexpr uint32_t kPendingWords = 10;
std::atomic<uint32_t> g_pending[kPendingWords];
std::atomic<int64_t> g_pending_from_ns{0};

std::atomic<bool> g_worker_waiting{false};
std::atomic<uint64_t> g_kick_wakes_skipped{0};

bool AnyPending() {
  for (uint32_t word = 0; word < kPendingWords; ++word)
    if (g_pending[word].load(std::memory_order_seq_cst)) return true;
  return false;
}

int64_t NowNs() {
#if defined(__SWITCH__)
  return int64_t(armTicksToNs(armGetSystemTick()));
#else
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
#endif
}

void MarkPending(uint32_t context_id) {
  g_pending[context_id / 32].fetch_or(1u << (context_id % 32), std::memory_order_seq_cst);
}

bool TakePending(uint32_t context_id) {
  const uint32_t bit = 1u << (context_id % 32);
  return (g_pending[context_id / 32].fetch_and(~bit, std::memory_order_acquire) & bit) != 0;
}

int64_t NowMsXma() {
  return NowNs() / 1000000;
}

uint64_t FromNs(int64_t before) {
  return uint64_t(NowNs() - before);
}

void MaxXma(std::atomic<uint64_t>& max, uint64_t value) {
  uint64_t previous = max.load(std::memory_order_relaxed);
  while (value > previous && !max.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {
  }
}

void ReportXma() {
  const int64_t now = NowMsXma();
  int64_t last = g_measurement_xma_report.last_ms.load(std::memory_order_relaxed);
  if (last == 0) {
    g_measurement_xma_report.last_ms.compare_exchange_strong(last, now, std::memory_order_relaxed);
    return;
  }
  if (now - last < 10000 ||
      !g_measurement_xma_report.last_ms.compare_exchange_strong(last, now, std::memory_order_acq_rel)) {
    return;
  }
  const uint64_t kicks = g_measurement_xma.kicks.exchange(0, std::memory_order_relaxed);
  const uint64_t kick_contexts = g_measurement_xma.kick_contexts.exchange(0, std::memory_order_relaxed);
  const uint64_t kick_ns = g_measurement_xma.kick_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t kick_max = g_measurement_xma.kick_max_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t locks = g_measurement_xma.locks.exchange(0, std::memory_order_relaxed);
  const uint64_t lock_contexts = g_measurement_xma.lock_contexts.exchange(0, std::memory_order_relaxed);
  const uint64_t lock_ns = g_measurement_xma.lock_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t lock_max = g_measurement_xma.lock_max_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t of_the_backup = g_measurement_xma.contexts_backup.exchange(0, std::memory_order_relaxed);
  MeasurementXmaWorker& w = g_measurement_xma_worker;
  MeasurementXmaReport& r = g_measurement_xma_report;
  const auto since = [](const std::atomic<uint64_t>& total, std::atomic<uint64_t>& seen) {
    const uint64_t now_total = total.load(std::memory_order_relaxed);
    return now_total - seen.exchange(now_total, std::memory_order_relaxed);
  };
  const uint64_t of_the_worker = since(w.contexts_worker, r.seen_contexts);
  const uint64_t work_ns = since(w.work_ns, r.seen_work_ns);
  const uint64_t latency_ns = since(w.latency_ns, r.seen_latency_ns);
  const uint64_t latency_n = since(w.latency_n, r.seen_latency_n);
  const uint64_t work_max = w.work_max_ns.load(std::memory_order_relaxed);
  const uint64_t latency_max = w.latency_max_ns.load(std::memory_order_relaxed);
  r.report_epoch.fetch_add(1, std::memory_order_relaxed);
  REXLOG_INFO("[xma] on the calling thread, {:.1f} s: kicks {} with {} contexts decoded, {:.1f} ms (max "
              "{:.2f} ms); locks {} with {} contexts, {:.1f} ms waiting (max {:.2f} ms)",
              double(now - last) / 1000.0, kicks, kick_contexts, double(kick_ns) / 1e6, double(kick_max) / 1e6,
              locks, lock_contexts, double(lock_ns) / 1e6, double(lock_max) / 1e6);
  REXLOG_INFO("[xma] split (mode {}): worker {} contexts in {:.1f} ms (max {:.2f} ms), fallback of the "
              "kick thread {}; from the kick to the data ready mean {:.0f} us and max {:.2f} ms ({} measurements); "
              "kick wakes skipped (the worker not waiting: audio_xma_kick_wake_idle_only) {}",
              REXCVAR_GET(audio_xma_in_worker), of_the_worker, double(work_ns) / 1e6,
              double(work_max) / 1e6, of_the_backup,
              latency_n ? double(latency_ns) / double(latency_n) / 1e3 : 0.0, double(latency_max) / 1e6,
              latency_n, g_kick_wakes_skipped.exchange(0, std::memory_order_relaxed));
}

}

void XmaDecoder::WorkerThreadMain() {
#if defined(__SWITCH__)
  static const bool duty_cap = RexSwitchSystemCoreDutyCapPct() > 0;
#endif
  while (worker_running_) {
#if defined(__SWITCH__)
    const u64 slice_t0 = duty_cap ? armGetSystemTick() : 0;
#endif
    bool did_work = false;
    bool pending_was = false;
    for (uint32_t word = 0; word < kPendingWords && worker_running_; ++word) {
      uint32_t bits = g_pending[word].load(std::memory_order_acquire);
      uint32_t index = 0;
      while (rex::bit_scan_forward(bits, &index)) {
        const uint32_t n = word * 32 + index;
        bits &= ~(1u << index);
        if (!TakePending(n)) {
          continue;
        }
        pending_was = true;
        const int64_t before = NowNs();
        XmaContext& context = contexts_[n];
        const bool worked = context.Work();
        const uint64_t ns = FromNs(before);
        if (worked) {
          context.SignalWorkDone();
          PROFILE_XMA_FRAME_DECODED();
          WorkerPeriod();
          AddOwn(g_measurement_xma_worker.contexts_worker, 1);
          AddOwn(g_measurement_xma_worker.work_ns, ns);
          MaxOwn(g_measurement_xma_worker.work_max_ns, ns);
        }
        did_work = did_work || worked;
      }
    }
    if (pending_was) {
      const int64_t from = g_pending_from_ns.load(std::memory_order_acquire);
      const int64_t now_ns = NowNs();
      if (from && now_ns >= from) {
        const uint64_t latency = uint64_t(now_ns - from);
        WorkerPeriod();
        AddOwn(g_measurement_xma_worker.latency_ns, latency);
        AddOwn(g_measurement_xma_worker.latency_n, 1);
        MaxOwn(g_measurement_xma_worker.latency_max_ns, latency);
      }
    }
    if (!pending_was) {
#if !defined(BLUR_XMA_SWEEP_ALL)
      for (uint32_t word = 0; word < kContextCount / 32 && worker_running_; ++word) {
        uint32_t bits = XmaEnabledWord(word);
        uint32_t index = 0;
        while (bits && rex::bit_scan_forward(bits, &index)) {
          bits &= ~(1u << index);
          XmaContext& context = contexts_[word * 32 + index];
#else
      for (uint32_t n = 0; n < kContextCount && worker_running_; n++) {
        {
          XmaContext& context = contexts_[n];
#endif
          bool worked = context.Work();
          if (worked) {
            context.SignalWorkDone();
            PROFILE_XMA_FRAME_DECODED();
          }
          did_work = did_work || worked;
        }
      }
    }

    if (paused_) {
      pause_fence_.Signal();
      resume_fence_.Wait();
    }

#if defined(__SWITCH__)
    if (duty_cap && did_work) {
      RexSwitchThrottleSystemCoreSlice(armGetSystemTick() - slice_t0);
    }
#endif

    if (did_work) {
      continue;
    }
    g_worker_waiting.store(true, std::memory_order_seq_cst);
    if (AnyPending()) {
      g_worker_waiting.store(false, std::memory_order_relaxed);
      continue;
    }
    rex::thread::Wait(work_event_.get(), false);
    g_worker_waiting.store(false, std::memory_order_relaxed);
  }
}

void XmaDecoder::Shutdown() {
  if (!worker_thread_) {
    return;
  }

  worker_running_ = false;

  if (work_event_) {
    work_event_->Set();
  }

  if (paused_) {
    Resume();
  }

  auto result = rex::thread::Wait(worker_thread_->thread(), false, std::chrono::milliseconds(2000));
  if (result == rex::thread::WaitResult::kTimeout) {
    REXAPU_WARN("XMA: Worker thread did not exit within 2s, abandoning");
  }
  worker_thread_.reset();

  if (context_data_first_ptr_) {
    memory()->SystemHeapFree(context_data_first_ptr_);
  }

  context_data_first_ptr_ = 0;
  context_data_last_ptr_ = 0;
}

int XmaDecoder::GetContextId(uint32_t guest_ptr) {
  static_assert_size(XMA_CONTEXT_DATA, 64);
  if (guest_ptr < context_data_first_ptr_ || guest_ptr > context_data_last_ptr_) {
    return -1;
  }
  assert_zero(guest_ptr & 0x3F);
  return (guest_ptr - context_data_first_ptr_) >> 6;
}

uint32_t XmaDecoder::AllocateContext() {
  size_t index = context_bitmap_.Acquire();
  if (index == -1) {
    return 0;
  }

  XmaContext& context = contexts_[index];
  assert_false(context.is_allocated());
  context.set_is_allocated(true);
  return context.guest_ptr();
}

void XmaDecoder::ReleaseContext(uint32_t guest_ptr) {
  auto context_id = GetContextId(guest_ptr);
  assert_true(context_id >= 0);

  XmaContext& context = contexts_[context_id];
  assert_true(context.is_allocated());
  context.Release();
  context_bitmap_.Release(context_id);
}

bool XmaDecoder::BlockOnContext(uint32_t guest_ptr, bool poll) {
  auto context_id = GetContextId(guest_ptr);
  assert_true(context_id >= 0);

  XmaContext& context = contexts_[context_id];
  return context.Block(poll);
}

uint32_t XmaDecoder::ReadRegister(uint32_t addr) {
  auto r = (addr & 0xFFFF) / 4;

  assert_true(r < XmaRegisterFile::kRegisterCount);

  switch (r) {
    case XmaRegister::ContextArrayAddress:
      break;
    case XmaRegister::CurrentContextIndex: {
      uint32_t& current_context_index = register_file_[XmaRegister::CurrentContextIndex];
      uint32_t& next_context_index = register_file_[XmaRegister::NextContextIndex];
      current_context_index = next_context_index;
      next_context_index = (next_context_index + 1) % kContextCount;
      break;
    }
    default:
      const auto register_info = register_file_.GetRegisterInfo(r);
      if (register_info) {
        REXAPU_DEBUG("XMA: Read from unhandled register ({:04X}, {})", r, register_info->name);
      } else {
        REXAPU_DEBUG("XMA: Read from unknown register ({:04X})", r);
      }
      break;
  }

  return rex::byte_swap(register_file_[r]);
}

void XmaDecoder::WriteRegister(uint32_t addr, uint32_t value) {
  SCOPE_profile_cpu_f("apu");

  uint32_t r = (addr & 0xFFFF) / 4;
  value = rex::byte_swap(value);

  assert_true(r < XmaRegisterFile::kRegisterCount);
  register_file_[r] = value;

  if (r >= XmaRegister::Context0Kick && r <= XmaRegister::Context9Kick) {

    uint32_t base_context_id = (r - XmaRegister::Context0Kick) * 32;
    uint32_t kicked_value = value;
    for (int i = 0; value && i < 32; ++i, value >>= 1) {
      if (value & 1) {
        uint32_t context_id = base_context_id + i;
        auto& context = contexts_[context_id];
        context.Enable();
      }
    }
    const int32_t worker_mode = REXCVAR_GET(audio_xma_in_worker);
    const int64_t kick_before = NowNs();
    uint64_t kick_contexts = 0;
    if (worker_mode == 1 || worker_mode == 2) {
      uint32_t marked = kicked_value;
      for (int i = 0; marked && i < 32; ++i, marked >>= 1) {
        if (marked & 1) {
          MarkPending(base_context_id + i);
        }
      }
      g_pending_from_ns.store(NowNs(), std::memory_order_release);
      static const bool idle_only = REXCVAR_GET(audio_xma_kick_wake_idle_only);
      if (!idle_only || g_worker_waiting.load(std::memory_order_seq_cst)) {
        work_event_->Set();
      } else {
        g_kick_wakes_skipped.fetch_add(1, std::memory_order_relaxed);
      }
    }
    for (int i = 0; kicked_value && i < 32; ++i, kicked_value >>= 1) {
      if (kicked_value & 1) {
        uint32_t context_id = base_context_id + i;
        auto& context = contexts_[context_id];
        if (worker_mode == 1) {
          continue;
        }
        if (worker_mode == 2 && !TakePending(context_id)) {
          continue;
        }
        ++kick_contexts;
        if (worker_mode == 1 || worker_mode == 2) {
          g_measurement_xma.contexts_backup.fetch_add(1, std::memory_order_relaxed);
        }
        if (context.Work()) {
          context.SignalWorkDone();
        }
      }
    }
    const uint64_t kick_ns = FromNs(kick_before);
    g_measurement_xma.kicks.fetch_add(1, std::memory_order_relaxed);
    g_measurement_xma.kick_contexts.fetch_add(kick_contexts, std::memory_order_relaxed);
    g_measurement_xma.kick_ns.fetch_add(kick_ns, std::memory_order_relaxed);
    MaxXma(g_measurement_xma.kick_max_ns, kick_ns);
    if (worker_mode == 0) {
      work_event_->Set();
    }
    ReportXma();
  } else if (r >= XmaRegister::Context0Lock && r <= XmaRegister::Context9Lock) {
    uint32_t base_context_id = (r - XmaRegister::Context0Lock) * 32;
    const int64_t lock_before = NowNs();
    const int32_t worker_mode = REXCVAR_GET(audio_xma_in_worker);
    uint64_t lock_contexts = 0;
    for (int i = 0; value && i < 32; ++i, value >>= 1) {
      if (value & 1) {
        uint32_t context_id = base_context_id + i;
        auto& context = contexts_[context_id];
        ++lock_contexts;
        if (worker_mode == 1 || worker_mode == 2) {
          const bool took = TakePending(context_id);
          if (context.Work()) {
            context.SignalWorkDone();
            if (took) {
              g_measurement_xma.contexts_backup.fetch_add(1, std::memory_order_relaxed);
            }
          }
        }
        context.Disable();
        context.Block(false);
      }
    }
    const uint64_t lock_ns = FromNs(lock_before);
    g_measurement_xma.locks.fetch_add(1, std::memory_order_relaxed);
    g_measurement_xma.lock_contexts.fetch_add(lock_contexts, std::memory_order_relaxed);
    g_measurement_xma.lock_ns.fetch_add(lock_ns, std::memory_order_relaxed);
    MaxXma(g_measurement_xma.lock_max_ns, lock_ns);
    ReportXma();
  } else if (r >= XmaRegister::Context0Clear && r <= XmaRegister::Context9Clear) {
    uint32_t base_context_id = (r - XmaRegister::Context0Clear) * 32;
    for (int i = 0; value && i < 32; ++i, value >>= 1) {
      if (value & 1) {
        uint32_t context_id = base_context_id + i;
        XmaContext& context = contexts_[context_id];
        context.Clear();
      }
    }
  } else {
    switch (r) {
      default: {
        const auto register_info = register_file_.GetRegisterInfo(r);
        if (register_info) {
          REXAPU_DEBUG("XMA: Write to unhandled register ({:04X}, {}): {:08X}", r,
                       register_info->name, value);
        } else {
          REXAPU_DEBUG("XMA: Write to unknown register ({:04X}): {:08X}", r, value);
        }
        break;
      }
#pragma warning(suppress : 4065)
    }
  }
}

void XmaDecoder::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  if (work_event_) {
    work_event_->Set();
  }
  pause_fence_.Wait();
}

void XmaDecoder::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;

  resume_fence_.Signal();
}

}
