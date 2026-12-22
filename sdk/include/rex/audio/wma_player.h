#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/thread.h>

namespace rex::audio {

class AudioSystem;

class WmaPlayer {
 public:
  using Reader = std::function<size_t(uint8_t* out, size_t size, uint64_t offset)>;
  using SongEnded = std::function<void()>;

  explicit WmaPlayer(AudioSystem* audio);
  ~WmaPlayer();

  void Play(Reader reader, std::string name, SongEnded on_end);
  void Stop();
  void SetPaused(bool paused) { paused_.store(paused, std::memory_order_relaxed); }
  void SetVolume(float volume) { volume_.store(volume, std::memory_order_relaxed); }
  void Shutdown();

 private:
  static constexpr uint32_t kOutputRate = 48000;
  static constexpr uint32_t kChannelSamples = 256;
  static constexpr uint32_t kFrameFloats = kChannelSamples * 6;
  static constexpr uint32_t kRingFrames = kOutputRate / 2;

  static void FrameCallback(void* self);
  void OnFrame();
  void ThreadMain();
  void PlaySong(const Reader& read, const std::string& name, uint64_t generation);
  void PlayMpegAudio(const Reader& read, const std::string& name, uint64_t generation);
  void PlayOggOpus(const Reader& read, const std::string& name, uint64_t generation);
  void DrainRing(uint64_t generation);
  bool WaitForRoom(uint64_t generation);
  bool PushOutput(const float* stereo, uint32_t frames, uint64_t generation);
  void Resample(const float* left, const float* right, uint32_t count, uint64_t generation);
  bool ClientUp();

  AudioSystem* audio_;
  std::unique_ptr<rex::thread::Thread> thread_;

  std::mutex mutex_;
  std::condition_variable wake_;
  Reader next_reader_;
  std::string next_name_;
  SongEnded next_on_end_;
  std::atomic<uint64_t> generation_{0};
  std::atomic<bool> shutting_down_{false};

  std::mutex ring_mutex_;
  std::vector<float> ring_;
  uint32_t ring_read_ = 0;
  uint32_t ring_used_ = 0;

  size_t client_ = 0;
  bool client_up_ = false;
  uint32_t frame_va_ = 0;
  std::atomic<bool> paused_{false};
  std::atomic<float> volume_{1.0f};

  std::vector<float> in_left_, in_right_;
  std::vector<float> out_;
  double position_ = 1.0;
  double step_ = 1.0;
};

}
