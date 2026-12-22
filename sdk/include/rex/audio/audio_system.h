/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>

#include <rex/kernel.h>
#include <rex/memory.h>
#include <rex/system/interfaces/audio.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>
#include <rex/thread/mutex.h>

namespace rex::stream {
class ByteStream;
}

namespace rex::audio {

constexpr memory::fourcc_t kAudioSaveSignature = memory::make_fourcc("XAUD");

class AudioDriver;
class WmaPlayer;
class XmaDecoder;

using HookBeforeFrame = void (*)(size_t client_index);
void SetHookBeforeFrame(HookBeforeFrame hook);
using HookAfterFrame = void (*)(size_t client_index);
void SetHookAfterFrame(HookAfterFrame hook);

class AudioSystem : public system::IAudioSystem {
 public:
  virtual ~AudioSystem();

  memory::Memory* memory() const { return memory_; }
  runtime::FunctionDispatcher* function_dispatcher() const { return function_dispatcher_; }
  XmaDecoder* xma_decoder() const { return xma_decoder_.get(); }

  virtual X_STATUS Setup(system::KernelState* kernel_state);
  virtual void Shutdown();

  using HostFrameCallback = void (*)(void* arg);
  X_STATUS RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index,
                          HostFrameCallback host_callback = nullptr, void* host_arg = nullptr);
  X_STATUS RegisterHostClient(HostFrameCallback callback, void* arg, size_t* out_index);
  WmaPlayer* wma_player() const { return wma_player_.get(); }
  void UnregisterClient(size_t index);
  void SubmitFrame(size_t index, uint32_t samples_ptr);

  bool Save(stream::ByteStream* stream);
  bool Restore(stream::ByteStream* stream);

  bool is_paused() const { return paused_.load(); }
  void Pause();
  void Resume();

 protected:
  explicit AudioSystem(runtime::FunctionDispatcher* function_dispatcher);

  virtual void Initialize();

  void WorkerThreadMain();
  void ClientWorkerMain(size_t index);
  bool StartClientWorker(size_t index);
  void RunClientCallback(system::XHostThread* thread, size_t index, uint32_t& diag_pump_count, bool own_worker);
  void ParkClientWorker();
  bool CallbackRunningElsewhere(size_t index) const;

  virtual X_STATUS CreateDriver(size_t index, rex::thread::Semaphore* semaphore,
                                AudioDriver** out_driver) = 0;
  virtual void DestroyDriver(AudioDriver* driver) = 0;

  static constexpr size_t kMaximumQueuedFrames = 64;

  memory::Memory* memory_ = nullptr;
  runtime::FunctionDispatcher* function_dispatcher_ = nullptr;
  std::unique_ptr<XmaDecoder> xma_decoder_;
  std::unique_ptr<WmaPlayer> wma_player_;
  uint32_t queued_frames_;

  std::atomic<bool> worker_running_ = {false};
  system::object_ref<system::XHostThread> worker_thread_;

  rex::thread::global_critical_region global_critical_region_;
  static const size_t kMaximumClientCount = 8;
  struct {
    AudioDriver* driver;
    uint32_t callback;
    uint32_t callback_arg;
    uint32_t wrapped_callback_arg;
    bool in_use;
    HostFrameCallback host_callback;
    void* host_arg;
  } clients_[kMaximumClientCount];

  int FindFreeClient();

  std::atomic<int> dispatching_client_ = {-1};
  std::thread::id dispatch_thread_;

  bool client_workers_on_ = false;
  system::KernelState* kernel_state_ = nullptr;
  struct ClientWorker {
    system::object_ref<system::XHostThread> thread;
    std::unique_ptr<rex::thread::Event> wake;
  };
  ClientWorker client_workers_[kMaximumClientCount];
  std::atomic<bool> own_worker_[kMaximumClientCount] = {};
  std::atomic<bool> own_dispatching_[kMaximumClientCount] = {};
  std::thread::id own_dispatch_thread_[kMaximumClientCount];
  std::mutex client_callback_mutex_[kMaximumClientCount];
  std::mutex guest_callback_mutex_;
  std::mutex workers_mutex_;
  std::mutex park_mutex_;
  std::condition_variable park_cv_;
  size_t parked_ = 0, client_worker_count_ = 0;

  std::unique_ptr<rex::thread::Semaphore> client_semaphores_[kMaximumClientCount];
  std::unique_ptr<rex::thread::Event> shutdown_event_;
  rex::thread::WaitHandle* wait_handles_[kMaximumClientCount + 1];

  std::atomic<bool> paused_ = {false};
  rex::thread::Fence pause_fence_;
  std::unique_ptr<rex::thread::Event> resume_event_;
};

}
