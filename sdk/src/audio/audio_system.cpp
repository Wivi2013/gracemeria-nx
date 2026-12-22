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

#include <fmt/format.h>

#include <rex/assert.h>
#include <rex/audio/audio_driver.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/flags.h>
#include <rex/audio/wma_player.h>
#include <rex/audio/xma/decoder.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/ring_buffer.h>
#include <rex/platform.h>
#include <rex/stream.h>
#include <rex/string/buffer.h>
#include <rex/system/thread_state.h>
#include <rex/system/xobject.h>
#include <rex/thread.h>
#include <rex/cvar.h>

REXCVAR_DEFINE_INT32(
    audio_maxqframes, 8, "Audio",
    "Max buffered audio frames (range 4-64). Lower reduces latency but may cause stuttering.");
REXCVAR_DEFINE_BOOL(audio_diag_critical_priority, false, "Audio",
                    "Diagnostic (PC only): Audio Worker and XMA Decoder at time-critical priority, "
                    "as on the Switch, where they run above the game threads and do not yield the "
                    "core while they have work");
REXCVAR_DEFINE_BOOL(audio_client_workers, true, "Audio",
                    "Each audio render client's game callback on an Audio Worker of its own, so the game's mixers "
                    "(music, effects) wait for their frames at the same time instead of one after the other; the "
                    "callbacks' own guest code still never overlaps (only their waits do). Not exact: a game whose "
                    "callback keeps state across its wait in memory another client's callback also uses would see "
                    "it changed (turn it off for that game). false = one Audio Worker calls them one after the "
                    "other, as on the 360. Read at start");

namespace rex::audio {

namespace {
constexpr std::chrono::milliseconds kWorkerShutdownTimeout{500};
std::atomic<HookBeforeFrame> g_hook_before_frame{nullptr};
std::atomic<HookAfterFrame> g_hook_after_frame{nullptr};
}

void SetHookBeforeFrame(HookBeforeFrame hook) {
  g_hook_before_frame.store(hook, std::memory_order_release);
}

void SetHookAfterFrame(HookAfterFrame hook) {
  g_hook_after_frame.store(hook, std::memory_order_release);
}

AudioSystem::AudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : memory_(function_dispatcher->memory()),
      function_dispatcher_(function_dispatcher),
      worker_running_(false) {
  std::memset(clients_, 0, sizeof(clients_));

  queued_frames_ = std::min(
      static_cast<uint32_t>(kMaximumQueuedFrames),
      std::max(static_cast<uint32_t>(REXCVAR_GET(audio_maxqframes)), static_cast<uint32_t>(4)));

  for (size_t i = 0; i < kMaximumClientCount; ++i) {
    client_semaphores_[i] = rex::thread::Semaphore::Create(0, queued_frames_);
    assert_not_null(client_semaphores_[i]);
    wait_handles_[i] = client_semaphores_[i].get();
  }
  shutdown_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(shutdown_event_);
  wait_handles_[kMaximumClientCount] = shutdown_event_.get();

  xma_decoder_ = std::make_unique<rex::audio::XmaDecoder>(function_dispatcher_);

  resume_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(resume_event_);

  wma_player_ = std::make_unique<WmaPlayer>(this);
}

AudioSystem::~AudioSystem() {
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }
}

X_STATUS AudioSystem::Setup(system::KernelState* kernel_state) {
  X_STATUS result = xma_decoder_->Setup(kernel_state);
  if (result) {
    return result;
  }

  kernel_state_ = kernel_state;
  client_workers_on_ = REXCVAR_GET(audio_client_workers);
  for (size_t i = 0; client_workers_on_ && i < kMaximumClientCount; ++i) {
    client_workers_[i].wake = rex::thread::Event::CreateAutoResetEvent(false);
    if (!client_workers_[i].wake) {
      client_workers_on_ = false;
    }
  }
  if (client_workers_on_) {
    REXLOG_INFO("[audio] audio_client_workers: each render client's callback on an Audio Worker of its own");
  }

  worker_running_ = true;
  worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state, 128 * 1024, 0, [this]() {
        WorkerThreadMain();
        return 0;
      }));

  worker_thread_->set_name("Audio Worker");
  worker_thread_->Create();
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(audio_diag_critical_priority) && worker_thread_->thread()) {
    worker_thread_->thread()->set_priority(15);
  }
#endif

  return X_STATUS_SUCCESS;
}

void AudioSystem::WorkerThreadMain() {
  Initialize();

  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    rex::thread::WaitHandle* own_list[kMaximumClientCount + 1];
    size_t own_clients[kMaximumClientCount + 1];
    size_t own_count = 0;
    if (client_workers_on_) {
      for (size_t i = 0; i < kMaximumClientCount; ++i) {
        if (!own_worker_[i].load(std::memory_order_acquire)) {
          own_list[own_count] = client_semaphores_[i].get();
          own_clients[own_count++] = i;
        }
      }
      own_list[own_count] = shutdown_event_.get();
      own_clients[own_count] = kMaximumClientCount;
    }
    auto result = client_workers_on_
                      ? rex::thread::WaitAny(own_list, own_count + 1, true, std::chrono::milliseconds(500))
                      : rex::thread::WaitAny(wait_handles_, rex::countof(wait_handles_), true,
                                             std::chrono::milliseconds(500));
    if (client_workers_on_ && result.first == rex::thread::WaitResult::kSuccess && result.second <= own_count) {
      result.second = own_clients[result.second];
    }
    if (result.first == rex::thread::WaitResult::kFailed) {
      REXAPU_WARN("AudioWorker: WaitAny failed");
      continue;
    }

    if (result.first == rex::thread::WaitResult::kTimeout) {
      if (diag_pump_count < 5) {
        REXAPU_NOISY_DEBUG("AudioWorker: WaitAny timed out (no semaphore signals)");
      }
    }

    if (result.first == thread::WaitResult::kSuccess && result.second == kMaximumClientCount) {
      if (paused_) {
        pause_fence_.Signal();
        thread::Wait(resume_event_.get(), false);
      }

      continue;
    }

    bool pumped = false;
    if (result.first == rex::thread::WaitResult::kSuccess) {
      RunClientCallback(worker_thread_.get(), result.second, diag_pump_count, false);
      pumped = true;
    }

    if (!worker_running_) {
      break;
    }

    if (!pumped) {
      SCOPE_profile_cpu_i("apu", "Sleep");
      rex::thread::Sleep(std::chrono::milliseconds(500));
    }
  }
  worker_running_ = false;

}

void AudioSystem::RunClientCallback(system::XHostThread* thread, size_t index, uint32_t& diag_pump_count,
                                    bool own_worker) {
  if (index >= kMaximumClientCount || !thread) {
    return;
  }
  std::unique_lock<std::mutex> client_lock(client_callback_mutex_[index], std::defer_lock);
  if (client_workers_on_) {
    client_lock.lock();
  }
  auto global_lock = global_critical_region_.Acquire();
  uint32_t client_callback = clients_[index].callback;
  uint32_t client_callback_arg = clients_[index].wrapped_callback_arg;
  const HostFrameCallback host_callback = clients_[index].host_callback;
  void* const host_arg = clients_[index].host_arg;
  if (client_callback || host_callback) {
    if (own_worker) {
      own_dispatch_thread_[index] = std::this_thread::get_id();
      own_dispatching_[index].store(true, std::memory_order_release);
    } else {
      dispatch_thread_ = std::this_thread::get_id();
      dispatching_client_.store(int(index), std::memory_order_release);
    }
  }
  global_lock.unlock();

  if (host_callback) {
    host_callback(host_arg);
    if (own_worker) {
      own_dispatching_[index].store(false, std::memory_order_release);
    } else {
      dispatching_client_.store(-1, std::memory_order_release);
    }
    return;
  }
  if (!client_callback) {
    REXAPU_DEBUG("AudioWorker: semaphore signaled for client {} but callback is 0", index);
    return;
  }
  if (diag_pump_count < 10) {
    REXAPU_DEBUG("AudioWorker: dispatching callback {:08X} with arg {:08X} for client {}", client_callback,
                 client_callback_arg, index);
  }
  if (const HookBeforeFrame hook = g_hook_before_frame.load(std::memory_order_acquire)) {
    hook(index);
  }
  {
    SCOPE_profile_cpu_i("apu", "rex::audio::AudioSystem->client_callback");
    uint64_t args[] = {client_callback_arg};
    std::unique_lock<std::mutex> guest_lock(guest_callback_mutex_, std::defer_lock);
    if (client_workers_on_) {
      guest_lock.lock();
      system::SetMutexReleasedDuringGuestWaits(&guest_callback_mutex_);
    }
    function_dispatcher_->Execute(thread->thread_state(), client_callback, args, rex::countof(args));
    if (client_workers_on_) {
      system::SetMutexReleasedDuringGuestWaits(nullptr);
    }
  }
  if (const HookAfterFrame hook = g_hook_after_frame.load(std::memory_order_acquire)) {
    hook(index);
  }
  if (own_worker) {
    own_dispatching_[index].store(false, std::memory_order_release);
  } else {
    dispatching_client_.store(-1, std::memory_order_release);
  }
  if (diag_pump_count < 10) {
    REXAPU_DEBUG("AudioWorker: callback returned for client {}", index);
  }
  diag_pump_count++;
}

void AudioSystem::ClientWorkerMain(size_t index) {
  rex::thread::WaitHandle* handles[2] = {client_semaphores_[index].get(), client_workers_[index].wake.get()};
  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    if (paused_.load()) {
      ParkClientWorker();
      continue;
    }
    auto result = rex::thread::WaitAny(handles, 2, true, std::chrono::milliseconds(500));
    if (result.first != rex::thread::WaitResult::kSuccess || result.second != 0) {
      continue;
    }
    RunClientCallback(client_workers_[index].thread.get(), index, diag_pump_count, true);
  }
}

void AudioSystem::ParkClientWorker() {
  std::unique_lock<std::mutex> lock(park_mutex_);
  ++parked_;
  park_cv_.notify_all();
  park_cv_.wait(lock, [this] { return !paused_.load() || !worker_running_; });
  --parked_;
}

bool AudioSystem::StartClientWorker(size_t index) {
  if (!client_workers_on_ || index >= kMaximumClientCount) {
    return false;
  }
  std::lock_guard<std::mutex> workers_lock(workers_mutex_);
  if (client_workers_[index].thread) {
    return true;
  }
  if (!worker_running_ || !kernel_state_) {
    return false;
  }
  auto thread = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state_, 128 * 1024, 0, [this, index]() {
        ClientWorkerMain(index);
        return 0;
      }));
  thread->set_name(fmt::format("Audio Worker c{}", index));
  client_workers_[index].thread = thread;
  {
    std::lock_guard<std::mutex> park_lock(park_mutex_);
    ++client_worker_count_;
  }
  if (XFAILED(thread->Create())) {
    REXLOG_WARN("[audio] audio_client_workers: client {}'s worker could not be started; the Audio Worker serves it",
                index);
    client_workers_[index].thread.reset();
    std::lock_guard<std::mutex> park_lock(park_mutex_);
    --client_worker_count_;
    park_cv_.notify_all();
    return false;
  }
#if REX_PLATFORM_WIN32
  if (REXCVAR_GET(audio_diag_critical_priority) && thread->thread()) {
    thread->thread()->set_priority(15);
  }
#endif
  own_worker_[index].store(true, std::memory_order_release);
  shutdown_event_->Set();
  REXLOG_INFO("[audio] audio_client_workers: render driver client {} has an Audio Worker of its own", index);
  return true;
}

bool AudioSystem::CallbackRunningElsewhere(size_t index) const {
  const auto self = std::this_thread::get_id();
  if (dispatching_client_.load(std::memory_order_acquire) == int(index) && self != dispatch_thread_) {
    return true;
  }
  return index < kMaximumClientCount && own_dispatching_[index].load(std::memory_order_acquire) &&
         self != own_dispatch_thread_[index];
}

int AudioSystem::FindFreeClient() {
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      return i;
    }
  }

  return -1;
}

void AudioSystem::Initialize() {}

void AudioSystem::Shutdown() {
  if (wma_player_) {
    wma_player_->Shutdown();
  }
  if (!worker_running_) {
    return;
  }

  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }

  worker_running_ = false;
  shutdown_event_->Set();
  if (worker_thread_) {
    rex::thread::Thread* host_thread = worker_thread_->thread();
    bool exited = host_thread && rex::thread::Wait(host_thread, false, kWorkerShutdownTimeout) ==
                                     rex::thread::WaitResult::kSuccess;
    if (!exited) {
      REXAPU_WARN("Audio worker did not exit within {} ms; terminating",
                  kWorkerShutdownTimeout.count());
      worker_thread_->Terminate(0);
    }
    worker_thread_.reset();
  }
  if (client_workers_on_) {
    {
      std::lock_guard<std::mutex> park_lock(park_mutex_);
    }
    park_cv_.notify_all();
    std::lock_guard<std::mutex> workers_lock(workers_mutex_);
    for (auto& w : client_workers_) {
      if (w.thread && w.wake) {
        w.wake->Set();
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + kWorkerShutdownTimeout;
    for (size_t i = 0; i < kMaximumClientCount; ++i) {
      auto& w = client_workers_[i];
      if (!w.thread) {
        continue;
      }
      const auto now = std::chrono::steady_clock::now();
      const auto left = now < deadline ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                                       : std::chrono::milliseconds(0);
      rex::thread::Thread* host_thread = w.thread->thread();
      const bool exited =
          host_thread && rex::thread::Wait(host_thread, false, left) == rex::thread::WaitResult::kSuccess;
      if (!exited) {
        REXAPU_WARN("Audio worker of client {} did not exit in time; terminating", i);
        w.thread->Terminate(0);
      }
      w.thread.reset();
      own_worker_[i].store(false, std::memory_order_release);
    }
  }

  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      DestroyDriver(clients_[i].driver);
      if (clients_[i].wrapped_callback_arg) {
        memory()->SystemHeapFree(clients_[i].wrapped_callback_arg);
      }
      clients_[i] = {nullptr, 0, 0, 0, false};
    }
  }
}

X_STATUS AudioSystem::RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index,
                                     HostFrameCallback host_callback, void* host_arg) {
  REXAPU_DEBUG("AudioSystem::RegisterClient: callback={:08X} callback_arg={:08X}", callback,
               callback_arg);
  auto global_lock = global_critical_region_.Acquire();

  auto index = FindFreeClient();
  assert_true(index >= 0);
  REXAPU_DEBUG("AudioSystem::RegisterClient: using client index={} queued_frames={}", index,
               queued_frames_);

  auto client_semaphore = client_semaphores_[index].get();
  auto ret = client_semaphore->Release(queued_frames_, nullptr);
  assert_true(ret);

  AudioDriver* driver;
  auto result = CreateDriver(index, client_semaphore, &driver);
  if (XFAILED(result)) {
    return result;
  }
  assert_not_null(driver);

  uint32_t ptr = memory()->SystemHeapAlloc(0x4);
  memory::store_and_swap<uint32_t>(memory()->TranslateVirtual(ptr), callback_arg);

  clients_[index] = {driver, callback, callback_arg, ptr, true, host_callback, host_arg};
  REXLOG_INFO("[audio] render driver client {} registered (callback {:08X})", index, callback);

  if (out_index) {
    *out_index = index;
  }
  global_lock.unlock();
  if (client_workers_on_) {
    StartClientWorker(size_t(index));
  }

  return X_STATUS_SUCCESS;
}

X_STATUS AudioSystem::RegisterHostClient(HostFrameCallback callback, void* arg, size_t* out_index) {
  return RegisterClient(0, 0, out_index, callback, arg);
}

void AudioSystem::SubmitFrame(size_t index, uint32_t samples_ptr) {
  SCOPE_profile_cpu_f("apu");

  static uint32_t submit_count = 0;
  if (submit_count < 10) {
    REXAPU_DEBUG("AudioSystem::SubmitFrame called: index={} samples_ptr={:08X}", index,
                 samples_ptr);
    submit_count++;
  }

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  if (index >= kMaximumClientCount || clients_[index].driver == nullptr) [[unlikely]] {
    static std::atomic<uint32_t> dropped{0};
    if (dropped.fetch_add(1, std::memory_order_relaxed) < 8)
      REXLOG_WARN("[audio] frame for render driver client {} dropped: it is not registered", index);
    return;
  }
  (clients_[index].driver)->SubmitFrame(samples_ptr);
}

void AudioSystem::UnregisterClient(size_t index) {
  SCOPE_profile_cpu_f("apu");

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  if (CallbackRunningElsewhere(index)) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    bool returned = false;
    for (;;) {
      global_lock.unlock();
      rex::thread::Sleep(std::chrono::microseconds(200));
      global_lock.lock();
      if (!CallbackRunningElsewhere(index)) {
        returned = true;
        break;
      }
      if (std::chrono::steady_clock::now() >= deadline) break;
    }
    REXLOG_INFO("[audio] render driver client {}: unregistered while its callback was running; {}", index,
                returned ? "waited for it to return" : "it did not return within 250 ms");
  }
  REXLOG_INFO("[audio] render driver client {} unregistered (callback {:08X}, driver {})", index,
              clients_[index].callback, clients_[index].driver ? "present" : "none");
  if (clients_[index].driver == nullptr) {
    clients_[index] = {nullptr, 0, 0, 0, false};
    return;
  }
  DestroyDriver(clients_[index].driver);
  memory()->SystemHeapFree(clients_[index].wrapped_callback_arg);
  clients_[index] = {nullptr, 0, 0, 0, false};

  auto client_semaphore = client_semaphores_[index].get();
  rex::thread::WaitResult wait_result;
  do {
    wait_result = rex::thread::Wait(client_semaphore, false, std::chrono::milliseconds(0));
  } while (wait_result == rex::thread::WaitResult::kSuccess);
  assert_true(wait_result == rex::thread::WaitResult::kTimeout);
}

bool AudioSystem::Save(stream::ByteStream* stream) {
  stream->Write(kAudioSaveSignature);

  uint32_t used_clients = 0;
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      used_clients++;
    }
  }

  stream->Write(used_clients);
  for (uint32_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      continue;
    }

    stream->Write(i);
    stream->Write(client.callback);
    stream->Write(client.callback_arg);
    stream->Write(client.wrapped_callback_arg);
  }

  return true;
}

bool AudioSystem::Restore(stream::ByteStream* stream) {
  if (stream->Read<uint32_t>() != kAudioSaveSignature) {
    REXAPU_ERROR("AudioSystem::Restore - Invalid magic value!");
    return false;
  }

  uint32_t num_clients = stream->Read<uint32_t>();
  for (uint32_t i = 0; i < num_clients; i++) {
    auto id = stream->Read<uint32_t>();
    assert_true(id < kMaximumClientCount);

    auto& client = clients_[id];

    if (client.driver) {
      UnregisterClient(id);
    }

    client.callback = stream->Read<uint32_t>();
    client.callback_arg = stream->Read<uint32_t>();
    client.wrapped_callback_arg = stream->Read<uint32_t>();

    client.in_use = true;

    auto client_semaphore = client_semaphores_[id].get();
    auto ret = client_semaphore->Release(queued_frames_, nullptr);
    assert_true(ret);

    AudioDriver* driver = nullptr;
    auto status = CreateDriver(id, client_semaphore, &driver);
    if (XFAILED(status)) {
      REXAPU_ERROR(
          "AudioSystem::Restore - Call to CreateDriver failed with status "
          "{:08X}",
          status);
      return false;
    }

    assert_not_null(driver);
    client.driver = driver;
  }

  return true;
}

void AudioSystem::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  shutdown_event_->Set();
  pause_fence_.Wait();
  if (client_workers_on_) {
    {
      std::lock_guard<std::mutex> workers_lock(workers_mutex_);
      for (auto& w : client_workers_) {
        if (w.thread && w.wake) {
          w.wake->Set();
        }
      }
    }
    std::unique_lock<std::mutex> park_lock(park_mutex_);
    park_cv_.wait_for(park_lock, std::chrono::seconds(2),
                      [this] { return parked_ >= client_worker_count_ || !worker_running_; });
  }

  xma_decoder_->Pause();
}

void AudioSystem::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;

  resume_event_->Set();
  if (client_workers_on_) {
    {
      std::lock_guard<std::mutex> park_lock(park_mutex_);
    }
    park_cv_.notify_all();
  }

  xma_decoder_->Resume();
}

}
