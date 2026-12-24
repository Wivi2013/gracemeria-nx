/**
 * @file        audio/switch/switch_audio_system.cpp
 * @brief       Audio output for Nintendo Switch through libnx audout
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/audio/switch/switch_audio_system.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include <rex/assert.h>
#include <rex/audio/conversion.h>
#include <rex/audio/flags.h>
#include <rex/audio/played_clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#include <switch.h>

extern "C" bool RexSwitchMoveCurrentThreadToSystemCore(int priority);
extern "C" void RexSwitchSampleCoreIdle(void);

extern "C" void RexSwitchPerfAdd(unsigned id, u64 value);
extern "C" void RexSwitchPerfMax(unsigned id, u64 value);
extern "C" bool RexSwitchPerfAddOn(void);

REXCVAR_DEFINE_BOOL(audio_mute, false, "Audio", "Mute audio output");
REXCVAR_DEFINE_BOOL(audio_gap_counter, true, "Audio",
                    "Counts, for the profiler's audio line, the silent gaps (up to 256 ms) between sound in the game's "
                    "own mix: a voice that starves (a movie's audio not fed in time) shows there while 'requests "
                    "without data' stays 0. Counting only, the sound is not touched; it scans the mixed frames only "
                    "while the profiler writes its report (log_level not off, or stack sampling). false = not "
                    "counted; read when the audio is opened")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(audio_switch_pump, true, "Audio",
                    "Ask the game for one frame every 5.333 ms (187.5 Hz pump, like "
                    "MarathonRecomp-NX) instead of 4 in a row when each audout buffer is consumed, which "
                    "left the game's audio server voice without a packet (robotic audio); "
                    "read when the audio is opened");
REXCVAR_DEFINE_BOOL(audio_switch_pump_pairs, false, "Audio",
                    "With audio_switch_pump: ask the game for two frames back to back every 10.667 ms instead of one "
                    "every 5.333 ms. The title's callback waits for its audio engine to render each frame, so the "
                    "engine renders the second right after the first, its voices' and effects' state still in the "
                    "caches. One more frame of latency (5.3 ms); the game's audio parameters take effect at 10.7 ms "
                    "steps; read when the audio is opened");
REXCVAR_DEFINE_INT32(audio_switch_pump_frames, 0, "Audio",
                     "With audio_switch_pump: frames asked back to back per tick, 1-4 (0: audio_switch_pump_pairs "
                     "decides, 2 or 1); read when the audio is opened");
REXCVAR_DEFINE_INT32(audio_switch_frames_in_queue, 10, "Audio",
                     "With audio_switch_pump: game frames kept queued before audout "
                     "(cushion; 10 = 53 ms, 6 up to build 105). A longer queue lets the game wait without cutting the "
                     "output, at the cost of latency: masseffect_audio_wait_server_ms waits up to 30 ms; read "
                     "when the audio is opened");
REXCVAR_DEFINE_INT32(blur_audout_fail_inject, 0, "Blur/Debug",
                     "Switch: every this many audout appends, one is refused here as audout did (0x1099) before it is "
                     "sent, so the buffer goes the way of a refused one (0: off; a test boot only)")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::audio::nx {

namespace {

constexpr uint32_t kFramesPerBuffer = 4;
constexpr uint32_t kBufferCount = 3;
constexpr uint32_t kBufferSamples = kFramesPerBuffer * SwitchAudioDriver::kChannelSamples;
constexpr uint32_t kBufferBytes = kBufferSamples * 2 * sizeof(s16);
constexpr uint32_t kBufferAllocBytes = (kBufferBytes + 0xFFF) & ~0xFFFu;

constexpr int kOutputThreadPriority = 0x2B;
constexpr size_t kOutputThreadStack = 0x10000;
constexpr u64 kWaitTimeoutNs = 100'000'000;
constexpr u64 kPumpIntervalNs = 1'000'000'000ull * SwitchAudioDriver::kChannelSamples / 48000;
constexpr size_t kTargetQueuedFrames = 6;
constexpr size_t kMinQueuedFrames = 2;
constexpr uint32_t kStalledTicksBeforeDrop = 64;

}

SwitchAudioDriver::SwitchAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore)
    : AudioDriver(memory), semaphore_(semaphore) {}

SwitchAudioDriver::~SwitchAudioDriver() {
  std::lock_guard<std::mutex> guard(frames_mutex_);
  while (!frames_unused_.empty()) {
    delete[] frames_unused_.top();
    frames_unused_.pop();
  }
  while (!frames_queued_.empty()) {
    delete[] frames_queued_.front();
    frames_queued_.pop();
  }
}

void SwitchAudioDriver::SubmitFrame(uint32_t frame_ptr) {
  const auto input_frame = memory_->TranslateVirtual<float*>(frame_ptr);
  float* output_frame;
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    if (frames_unused_.empty()) {
      output_frame = new float[kFrameSamples];
    } else {
      output_frame = frames_unused_.top();
      frames_unused_.pop();
    }
  }
  std::memcpy(output_frame, input_frame, kFrameSamples * sizeof(float));
  std::lock_guard<std::mutex> guard(frames_mutex_);
  frames_queued_.push(output_frame);
}

bool SwitchAudioDriver::MixFrameInto(float* stereo_out, const StereoFold& fold, float gain,
                                     bool release) {
  float* frame;
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    if (frames_queued_.empty()) {
      return false;
    }
    frame = frames_queued_.front();
    frames_queued_.pop();
  }
  std::array<float, kChannelSamples * 2> folded;
  bool rest_silent = false;
  uint32_t non_finite = 0;
  const float frame_gain = gain * StereoFrameGain(frame, kChannelSamples, &rest_silent);
  if (rest_silent) {
    conversion::front_2_of_6_BE_to_interleaved_2_LE(folded.data(), frame, kChannelSamples,
                                                    fold.scale * frame_gain, &non_finite);
  } else {
    conversion::sequential_6_BE_to_interleaved_2_LE(folded.data(), frame, kChannelSamples, fold,
                                                    frame_gain, &non_finite);
  }
  if (non_finite != 0) [[unlikely]] {
    RexSwitchPerfAdd(59, non_finite);
  }
  for (size_t i = 0; i < folded.size(); ++i) {
    stereo_out[i] += folded[i];
  }
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    frames_unused_.push(frame);
  }
  if (release) {
    auto released = semaphore_->Release(1, nullptr);
    assert_true(released);
  }
  return true;
}

size_t SwitchAudioDriver::QueuedFrames() {
  std::lock_guard<std::mutex> guard(frames_mutex_);
  return frames_queued_.size();
}

bool SwitchAudioDriver::DropOldestFrame() {
  std::lock_guard<std::mutex> guard(frames_mutex_);
  if (frames_queued_.empty()) {
    return false;
  }
  frames_unused_.push(frames_queued_.front());
  frames_queued_.pop();
  return true;
}

void SwitchAudioDriver::RequestFrame() {
  semaphore_->Release(1, nullptr);
}

struct SwitchAudioSystem::Output {
  Thread thread{};
  bool thread_created = false;
  std::atomic<bool> running{false};
  bool pump = false;
  uint32_t frames_per_tick = 1;
  uint32_t stalled_ticks = 0;
  uint64_t dropped_frames = 0;
  size_t frames_in_queue = kTargetQueuedFrames;
  bool audout_initialized = false;
  bool audout_started = false;
  std::array<AudioOutBuffer, kBufferCount> buffers{};
  std::array<s16*, kBufferCount> samples{};
  std::array<float, kBufferSamples * 2> mix{};
  bool gap_counter = true;
  bool last_frame_sounding = false;
  uint32_t gap_frames = 0;
  uint32_t unappended = 0;
  uint64_t append_failures = 0, append_retried = 0;
  uint32_t fail_inject = 0;
  uint64_t appends = 0;
  uint64_t unappended_since = 0;
};

std::unique_ptr<AudioSystem> SwitchAudioSystem::Create(
    runtime::FunctionDispatcher* function_dispatcher) {
  return std::make_unique<SwitchAudioSystem>(function_dispatcher);
}

SwitchAudioSystem::SwitchAudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : AudioSystem(function_dispatcher) {}

SwitchAudioSystem::~SwitchAudioSystem() {
  StopOutput();
}

X_STATUS SwitchAudioSystem::CreateDriver([[maybe_unused]] size_t index,
                                         rex::thread::Semaphore* semaphore,
                                         AudioDriver** out_driver) {
  assert_not_null(out_driver);
  if (!output_ && !StartOutput()) {
    return X_STATUS_UNSUCCESSFUL;
  }
  auto driver = new SwitchAudioDriver(memory_, semaphore);
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    drivers_.push_back(driver);
  }
  *out_driver = driver;
  return X_STATUS_SUCCESS;
}

void SwitchAudioSystem::DestroyDriver(AudioDriver* driver) {
  assert_not_null(driver);
  auto switch_driver = static_cast<SwitchAudioDriver*>(driver);
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    drivers_.erase(std::remove(drivers_.begin(), drivers_.end(), switch_driver), drivers_.end());
  }
  delete switch_driver;
}

bool SwitchAudioSystem::StartOutput() {
  auto output = std::make_unique<Output>();
  output->pump = REXCVAR_GET(audio_switch_pump);
  output->gap_counter = REXCVAR_GET(audio_gap_counter);
  output->fail_inject = static_cast<uint32_t>(std::max(REXCVAR_GET(blur_audout_fail_inject), 0));
  output->frames_per_tick = REXCVAR_GET(audio_switch_pump_pairs) ? 2 : 1;
  if (const int32_t n = REXCVAR_GET(audio_switch_pump_frames); n >= 1) {
    output->frames_per_tick = uint32_t(n > 4 ? 4 : n);
  }
  output->frames_in_queue = static_cast<size_t>(std::clamp(REXCVAR_GET(audio_switch_frames_in_queue), 2, 32));
  REXLOG_INFO("SwitchAudioSystem: 187.5 Hz pump {}{}, {} frames queued", output->pump ? "active" : "off",
              output->frames_per_tick == 2   ? " (two frames every 10.7 ms: audio_switch_pump_pairs)"
              : output->frames_per_tick > 2 ? " (frames back to back per tick: audio_switch_pump_frames)"
                                            : "",
              output->frames_in_queue);

  Result rc = audoutInitialize();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: audoutInitialize failed: 0x{:08X}", rc);
    return false;
  }
  output->audout_initialized = true;
  REXLOG_INFO("SwitchAudioSystem: audout {} Hz, {} channels, PCM format {}",
              audoutGetSampleRate(), audoutGetChannelCount(), int(audoutGetPcmFormat()));
  if (audoutGetSampleRate() != 48000 || audoutGetChannelCount() != 2 ||
      audoutGetPcmFormat() != PcmFormat_Int16) {
    REXLOG_ERROR("SwitchAudioSystem: unexpected audout format");
    audoutExit();
    return false;
  }

  for (size_t i = 0; i < kBufferCount; ++i) {
    output->samples[i] = static_cast<s16*>(memalign(0x1000, kBufferAllocBytes));
    if (!output->samples[i]) {
      REXLOG_ERROR("SwitchAudioSystem: out of memory for audio buffers");
      output_ = std::move(output);
      StopOutput();
      return false;
    }
    std::memset(output->samples[i], 0, kBufferAllocBytes);
    AudioOutBuffer& buffer = output->buffers[i];
    buffer.next = nullptr;
    buffer.buffer = output->samples[i];
    buffer.buffer_size = kBufferAllocBytes;
    buffer.data_size = kBufferBytes;
    buffer.data_offset = 0;
  }

  rc = audoutStartAudioOut();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: audoutStartAudioOut failed: 0x{:08X}", rc);
    output_ = std::move(output);
    StopOutput();
    return false;
  }
  output->audout_started = true;

  output_ = std::move(output);
  output_->running = true;
  rc = threadCreate(
      &output_->thread,
      [](void* arg) { static_cast<SwitchAudioSystem*>(arg)->OutputThreadMain(); }, this, nullptr,
      kOutputThreadStack, kOutputThreadPriority, -2);
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: threadCreate failed: 0x{:08X}", rc);
    output_->running = false;
    StopOutput();
    return false;
  }
  output_->thread_created = true;
  rc = threadStart(&output_->thread);
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: threadStart failed: 0x{:08X}", rc);
    output_->running = false;
    StopOutput();
    return false;
  }
  return true;
}

void SwitchAudioSystem::StopOutput() {
  if (!output_) {
    return;
  }
  output_->running = false;
  if (output_->thread_created) {
    threadWaitForExit(&output_->thread);
    threadClose(&output_->thread);
  }
  if (output_->audout_started) {
    audoutStopAudioOut();
  }
  if (output_->audout_initialized) {
    audoutExit();
  }
  for (s16* samples : output_->samples) {
    std::free(samples);
  }
  output_.reset();
}

static void NoteGuestGap(bool& last_frame_sounding, uint32_t& gap_frames, const float* frame, bool not_the_guest) {
  if (not_the_guest) {
    last_frame_sounding = false;
    gap_frames = 0;
    return;
  }
  bool sounding = false;
  for (size_t i = 0; i < SwitchAudioDriver::kChannelSamples * 2; ++i) {
    if (frame[i] != 0.0f) {
      sounding = true;
      break;
    }
  }
  if (sounding) {
    if (gap_frames > 0 && gap_frames <= 48) {
      RexSwitchPerfAdd(33, gap_frames);
      RexSwitchPerfAdd(34, 1);
    }
    gap_frames = 0;
    last_frame_sounding = true;
  } else if (last_frame_sounding || gap_frames > 0) {
    last_frame_sounding = false;
    if (++gap_frames > 48) {
      gap_frames = 0;
    }
  }
}

void SwitchAudioSystem::FillAndAppend(size_t buffer_index) {
  Output& output = *output_;
  output.mix.fill(0.0f);
  const StereoFold fold = GetStereoFold();
  const float gain = GetOutputGain();
  uint32_t frames_mixed = 0;
  uint32_t frames_missing = 0;
  const bool track_gaps = output.gap_counter && RexSwitchPerfAddOn();
  if (!track_gaps) {
    output.last_frame_sounding = false;
    output.gap_frames = 0;
  }
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    for (uint32_t frame = 0; frame < kFramesPerBuffer; ++frame) {
      float* out = output.mix.data() + frame * SwitchAudioDriver::kChannelSamples * 2;
      bool frame_missing = false;
      for (SwitchAudioDriver* driver : drivers_) {
        if (driver->MixFrameInto(out, fold, gain, !output.pump)) {
          ++frames_mixed;
        } else {
          ++frames_missing;
          frame_missing = true;
        }
      }
      if (track_gaps) NoteGuestGap(output.last_frame_sounding, output.gap_frames, out, frame_missing || drivers_.empty());
    }
  }
  s16* samples = output.samples[buffer_index];
  bool pcm_nonzero = false;
  float pico = 0.0f;
  uint32_t saturated = 0;
  uint32_t extra_non_finite = 0;
  if (REXCVAR_GET(audio_mute)) {
    std::memset(samples, 0, kBufferBytes);
  } else {
    for (size_t i = 0; i < output.mix.size(); ++i) {
      float value = output.mix[i];
      if (!std::isfinite(value)) [[unlikely]] {
        ++extra_non_finite;
        value = 0.0f;
      }
      const float magnitude = std::fabs(value);
      pico = std::max(pico, magnitude);
      saturated += magnitude > 1.0f ? 1 : 0;
      samples[i] = static_cast<s16>(std::lrint(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
      pcm_nonzero |= samples[i] != 0;
    }
  }
  if (extra_non_finite != 0) [[unlikely]] {
    RexSwitchPerfAdd(59, extra_non_finite);
  }
  RexSwitchPerfAdd(21, saturated);
  RexSwitchPerfAdd(22, pico >= 0.98f ? 1 : 0);
  RexSwitchPerfMax(23, static_cast<u64>(std::min(pico, 100.0f) * 10000.0f));
  output.buffers[buffer_index].data_size = kBufferBytes;
  output.buffers[buffer_index].data_offset = 0;
  ++output.appends;
  Result rc = (output.fail_inject && output.appends % output.fail_inject == 0)
                  ? MAKERESULT(153, 8)
                  : audoutAppendAudioOutBuffer(&output.buffers[buffer_index]);
  RexSwitchPerfAdd(24, frames_mixed);
  RexSwitchPerfAdd(25, frames_missing);
  if (R_SUCCEEDED(rc)) {
    g_played_samples.fetch_add(kBufferSamples, std::memory_order_relaxed);
    RexSwitchPerfAdd(26, pcm_nonzero ? 1 : 0);
    RexSwitchPerfAdd(27, 1);
  }
  static uint32_t played_ask = 0;
  if ((++played_ask & 15) == 0) {
    static u64 last_played = 0;
    u64 played = 0;
    if (R_SUCCEEDED(audoutGetAudioOutPlayedSampleCount(&played))) {
      if (last_played && played >= last_played) RexSwitchPerfAdd(57, played - last_played);
      last_played = played;
    }
  }
  if (R_FAILED(rc)) {
    if (!output.unappended) output.unappended_since = armGetSystemTick();
    output.unappended |= 1u << buffer_index;
    const uint64_t n = ++output.append_failures;
    if (n <= 8 || (n & 255) == 0) {
      REXLOG_ERROR("SwitchAudioSystem: audoutAppendAudioOutBuffer failed: 0x{:08X} (failure {}; buffers waiting to be "
                   "appended again: 0x{:X})",
                   rc, n, output.unappended);
    }
  }
}

void SwitchAudioSystem::RetryUnappended() {
  Output& output = *output_;
  for (size_t i = 0; i < kBufferCount && output.unappended; ++i) {
    if (!(output.unappended & (1u << i))) continue;
    if (R_FAILED(audoutAppendAudioOutBuffer(&output.buffers[i]))) {
      ++output.append_failures;
      return;
    }
    output.unappended &= ~(1u << i);
    ++output.append_retried;
    if (!output.unappended) {
      REXLOG_WARN("SwitchAudioSystem: audout takes buffers again, {:.0f} ms after the first refusal ({} refusals, {} "
                  "buffers appended on a later try so far)",
                  double(armTicksToNs(armGetSystemTick() - output.unappended_since)) / 1e6, output.append_failures,
                  output.append_retried);
    }
  }
}

void SwitchAudioSystem::PumpTick() {
  std::lock_guard<std::mutex> guard(drivers_mutex_);
  for (SwitchAudioDriver* driver : drivers_) {
    const size_t queued_at_tick = driver->QueuedFrames();
    for (uint32_t k = 0; k < output_->frames_per_tick; ++k) {
      const size_t queued = queued_at_tick + k;
      if (queued <= output_->frames_in_queue) {
        driver->RequestFrame();
        output_->stalled_ticks = 0;
      } else if (++output_->stalled_ticks >= kStalledTicksBeforeDrop && driver->DropOldestFrame()) {
        driver->RequestFrame();
        if (output_->dropped_frames++ == 0) {
          REXLOG_WARN("SwitchAudioSystem: audout stopped consuming frames; dropping the oldest to keep the game's "
                      "audio running");
        }
      }
    }
    if (queued_at_tick < kMinQueuedFrames) {
      driver->RequestFrame();
    }
  }
}

void SwitchAudioSystem::OutputThreadMain() {
  Output& output = *output_;
  const bool on_system_core = RexSwitchMoveCurrentThreadToSystemCore(kOutputThreadPriority - 1);
  for (size_t i = 0; i < kBufferCount; ++i) {
    FillAndAppend(i);
  }
  const u64 interval = armNsToTicks(kPumpIntervalNs * output.frames_per_tick);
  u64 deadline = armGetSystemTick() + interval;
  while (output.running.load(std::memory_order_relaxed)) {
    if (on_system_core) RexSwitchSampleCoreIdle();
    if (output.unappended) RetryUnappended();
    u64 timeout_ns = output.unappended ? 5'000'000ull : kWaitTimeoutNs;
    if (output.pump) {
      const u64 now = armGetSystemTick();
      if (now >= deadline) {
        PumpTick();
        deadline += interval;
        if (now >= deadline) {
          deadline = now + interval;
        }
        continue;
      }
      const u64 to_deadline = armTicksToNs(deadline - now);
      if (to_deadline < timeout_ns) timeout_ns = to_deadline;
    }
    AudioOutBuffer* released = nullptr;
    u32 released_count = 0;
    Result rc = audoutWaitPlayFinish(&released, &released_count, timeout_ns);
    uint32_t released_in_wake = 0;
    while (R_SUCCEEDED(rc) && released && released_count) {
      ++released_in_wake;
      const ptrdiff_t index = released - output.buffers.data();
      if (index >= 0 && index < ptrdiff_t(kBufferCount)) {
        FillAndAppend(size_t(index));
      }
      released = nullptr;
      released_count = 0;
      rc = audoutGetReleasedAudioOutBuffer(&released, &released_count);
    }
    if (released_in_wake >= kBufferCount) RexSwitchPerfAdd(58, 1);
  }
}

}
