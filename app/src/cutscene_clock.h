#pragma once
#include <algorithm>
#include <cstdint>

namespace gracemeria {

// AC6 moves a story cutscene on by a fixed 1/29.97 s per drawn frame, while its voices and subtitles run in real time:
// each late frame leaves the picture further behind. This counts the time since the voice started and says how many
// scene steps a drawn frame needs to keep up.
class CutsceneClock {
 public:
  // now_us: a steady clock. played_us: how much sound the console has played (it moves in steps of a buffer). frame: a
  // count of all drawn frames, those without a scene step too.
  int Steps(int64_t now_us, int64_t played_us, uint32_t frame, bool voice_started) {
    int64_t passed = now_us - last_us_;
    // A long frame is either the game's own (shaders compiled: the voices ran on) or the console's (HOME menu, sleep:
    // they stood still). What was played tells.
    if (passed > kLongFrameUs)
      passed = std::min(passed, played_us - last_played_us_);
    const uint32_t frames = frame - last_frame_;
    last_us_ = now_us;
    last_played_us_ = played_us;
    last_frame_ = frame;
    if (!voice_started || !running_) {
      running_ = voice_started;
      behind_us_ = 0;
      return 1;
    }
    // Frames drawn without the scene: the game was paused, and the voice with it.
    if (frames > kPausedFrames)
      return 1;
    behind_us_ += passed;
    const int due = int(std::max<int64_t>(behind_us_, 0) / kStepUs);
    // A late frame or two: a little faster for a few frames. After a freeze: to its place at once.
    const int steps = std::clamp(due, 1, 1 + (behind_us_ > kLongFrameUs ? kMostStepsAfterFreeze : kMostExtraSteps));
    behind_us_ -= steps * kStepUs;
    return steps;
  }

 private:
  static constexpr int64_t kStepUs = 33'367;  // 1001 / 30000 s
  static constexpr int64_t kLongFrameUs = 500'000;
  static constexpr uint32_t kPausedFrames = 3;
  static constexpr int kMostExtraSteps = 2;
  static constexpr int kMostStepsAfterFreeze = 30;

  int64_t last_us_ = 0;
  int64_t last_played_us_ = 0;
  int64_t behind_us_ = 0;
  uint32_t last_frame_ = 0;
  bool running_ = false;
};

}
