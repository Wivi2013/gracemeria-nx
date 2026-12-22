/**
 * @file        rex/audio/switch/switch_audio_system.h
 * @brief       Audio output for Nintendo Switch through libnx audout
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <memory>
#include <mutex>
#include <queue>
#include <stack>
#include <vector>

#include <rex/audio/audio_driver.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/downmix.h>
#include <rex/thread.h>

namespace rex::audio::nx {

class SwitchAudioDriver final : public AudioDriver {
 public:
  static constexpr uint32_t kChannels = 6;
  static constexpr uint32_t kChannelSamples = 256;
  static constexpr uint32_t kFrameSamples = kChannels * kChannelSamples;

  SwitchAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore);
  ~SwitchAudioDriver() override;

  void SubmitFrame(uint32_t frame_ptr) override;

  bool MixFrameInto(float* stereo_out, const StereoFold& fold, float gain, bool release);

  size_t QueuedFrames();
  void RequestFrame();
  bool DropOldestFrame();

 private:
  rex::thread::Semaphore* semaphore_;
  std::mutex frames_mutex_;
  std::queue<float*> frames_queued_;
  std::stack<float*> frames_unused_;
};

class SwitchAudioSystem final : public AudioSystem {
 public:
  explicit SwitchAudioSystem(runtime::FunctionDispatcher* function_dispatcher);
  ~SwitchAudioSystem() override;

  static bool IsAvailable() { return true; }
  static std::unique_ptr<AudioSystem> Create(runtime::FunctionDispatcher* function_dispatcher);

  X_STATUS CreateDriver(size_t index, rex::thread::Semaphore* semaphore,
                        AudioDriver** out_driver) override;
  void DestroyDriver(AudioDriver* driver) override;

 private:
  struct Output;

  bool StartOutput();
  void StopOutput();
  void OutputThreadMain();
  void FillAndAppend(size_t buffer_index);
  void RetryUnappended();
  void PumpTick();

  std::unique_ptr<Output> output_;
  std::mutex drivers_mutex_;
  std::vector<SwitchAudioDriver*> drivers_;
};

}
