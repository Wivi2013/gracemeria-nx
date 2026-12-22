/**
 * @file        rex/input/rumble_shaper.h
 * @brief       Turns the Xbox 360's two vibration motors into HD rumble values
 *
 * Port 543 (wwe2k14-nx v1.0.1, its a79e8407 + 71c3dd35, retuned in 0906b13f; hardened): used by the Switch driver
 * only with input_rumble_shaped (off). Its defaults are WWE 2K14's 1.0.1 values (felt on the console as a hit that
 * lands, then goes quiet); input_rumble_* in input_system.cpp are the same numbers in percent / Hz / ms.
 * Checked by tools/tests/rumble_shaper_test.cpp.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rex::input {

struct RumbleTuning {
  float strength = 1.00f;
  float low_hz = 160.0f;
  float low_hz_hit = 120.0f;
  float high_hz = 260.0f;
  float high_hz_hit = 320.0f;
  float blend = 0.15f;
  float other_hand = 0.70f;
  float kick = 0.40f;
  float kick_ms = 80.0f;
  float sustain = 0.60f;
  float fade_ms = 450.0f;
  float fade_floor = 0.0f;
  float gate = 0.04f;
  float floor = 0.10f;
  float cap = 0.65f;
  float gamma = 1.6f;
  float release_ms = 30.0f;
};

struct RumbleValue {
  float amp_low = 0.0f;
  float freq_low = 160.0f;
  float amp_high = 0.0f;
  float freq_high = 320.0f;

  bool operator==(const RumbleValue& o) const {
    return amp_low == o.amp_low && freq_low == o.freq_low && amp_high == o.amp_high && freq_high == o.freq_high;
  }
  bool operator!=(const RumbleValue& o) const { return !(*this == o); }
  bool silent() const { return amp_low == 0.0f && amp_high == 0.0f; }
};

struct RumbleFrame {
  RumbleValue hand[2];
  RumbleValue single;

  bool operator==(const RumbleFrame& o) const {
    return hand[0] == o.hand[0] && hand[1] == o.hand[1] && single == o.single;
  }
  bool operator!=(const RumbleFrame& o) const { return !(*this == o); }
  bool silent() const { return hand[0].silent() && hand[1].silent() && single.silent(); }
};

RumbleTuning RumbleTuningFromCvars();

uint32_t RumbleHoldMs();

class RumbleShaper {
 public:
  void Step(uint16_t left, uint16_t right, uint16_t peak_left, uint16_t peak_right, float dt_ms,
            const RumbleTuning& t) {
    dt_ms = dt_ms > 0.0f ? std::min(dt_ms, 1000.0f) : 0.0f;
    heavy_.Step(left, std::max(left, peak_left), dt_ms, t);
    light_.Step(right, std::max(right, peak_right), dt_ms, t);
  }

  void Reset() {
    heavy_ = {};
    light_ = {};
  }

  bool idle() const { return heavy_.idle() && light_.idle(); }

  RumbleFrame Output(const RumbleTuning& t) const {
    const float h = heavy_.Amp(t);
    const float l = light_.Amp(t);
    const float fh = Lerp(t.low_hz, t.low_hz_hit, heavy_.Energy());
    const float fl = Lerp(t.high_hz, t.high_hz_hit, light_.Energy());
    const float blend = std::clamp(t.blend, 0.0f, 1.0f);
    const float other = std::clamp(t.other_hand, 0.0f, 1.0f);
    RumbleFrame frame;
    frame.hand[0] = Mix(h, l * other, fh, fl, blend);
    frame.hand[1] = Mix(h * other, l, fh, fl, blend);
    frame.single = Mix(h, l, fh, fl, blend);
    return frame;
  }

 private:
  struct Envelope {
    float level = 0.0f;
    float kick = 0.0f;
    float held = 0.0f;

    void Step(uint16_t raw, uint16_t peak, float dt_ms, const RumbleTuning& t) {
      const float target = Curve(raw, t);
      const float top = Curve(peak, t);
      kick *= Decay(dt_ms, t.kick_ms);
      const float floor = std::clamp(t.fade_floor, 0.0f, 1.0f);
      held = t.fade_ms > 0.0f ? floor + (held - floor) * Decay(dt_ms, t.fade_ms) : 1.0f;
      if (top > level) {
        const float rise = top - level;
        const float retrigger = kRetrigger * std::max(0.05f, std::clamp(t.cap, 0.0f, 1.0f));
        kick = std::max(kick, rise);
        held = level == 0.0f ? 1.0f : std::max(held, std::min(1.0f, rise / retrigger));
        level = top;
      }
      if (target < level) {
        const float fall = Decay(dt_ms, t.release_ms);
        level += (target - level) * (1.0f - fall);
        kick *= fall;
      }
      if (level < kFloor) level = 0.0f;
      if (kick < kFloor) kick = 0.0f;
    }
    float Amp(const RumbleTuning& t) const {
      const float a =
          level * held * std::clamp(t.sustain, 0.0f, 1.0f) + kick * std::clamp(t.kick, 0.0f, 1.0f);
      return std::min(1.0f, a) * std::clamp(t.strength, 0.0f, 1.0f);
    }
    float Energy() const { return std::min(1.0f, level + kick); }
    bool idle() const { return level == 0.0f && kick == 0.0f; }
  };

  static constexpr float kFloor = 0.01f;
  static constexpr float kRetrigger = 0.25f;

  static float Curve(uint16_t raw, const RumbleTuning& t) {
    const float gate = std::clamp(t.gate, 0.0f, 0.95f);
    const float x = (float(raw) / 65535.0f - gate) / (1.0f - gate);
    if (x <= 0.0f) return 0.0f;
    const float cap = std::clamp(t.cap, 0.0f, 1.0f);
    const float floor = std::clamp(t.floor, 0.0f, cap);
    const float gamma = std::clamp(t.gamma, 0.2f, 5.0f);
    return floor + (cap - floor) * std::pow(std::min(1.0f, x), gamma);
  }
  static float Decay(float dt_ms, float tau_ms) {
    return tau_ms > 0.0f ? std::exp(-dt_ms / tau_ms) : 0.0f;
  }
  static float Lerp(float a, float b, float x) { return a + (b - a) * x; }
  static float Round(float v, float step) { return std::round(v / step) * step; }

  static RumbleValue Mix(float heavy, float light, float fh, float fl, float blend) {
    const float low_main = heavy, low_side = light * blend;
    const float high_main = light, high_side = heavy * blend;
    RumbleValue v;
    v.amp_low = Round(std::min(1.0f, low_main + low_side), 0.01f);
    v.amp_high = Round(std::min(1.0f, high_main + high_side), 0.01f);
    if (v.amp_low > 0.0f) {
      const float f = (low_main * fh + low_side * fl * 0.5f) / (low_main + low_side);
      v.freq_low = Round(std::clamp(f, 41.0f, 626.0f), 1.0f);
    }
    if (v.amp_high > 0.0f) {
      const float f = (high_main * fl + high_side * fh * 2.0f) / (high_main + high_side);
      v.freq_high = Round(std::clamp(f, 82.0f, 1252.0f), 1.0f);
    }
    return v;
  }

  Envelope heavy_;
  Envelope light_;
};

}
