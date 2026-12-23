/**
 * @file        rex/input/switch/analog_trigger.h
 * @brief       Combines a digital ZL/ZR button with an optional analog trigger value
 *
 * Copyright (C) 2026 Wivi2013
 * Analog trigger support from ProStreet NX: https://github.com/Wivi2013/prostreet-nx
 *
 * @license     GNU General Public License version 3, with additional terms under
 *              sections 7(b) and 7(c) that require credit to the author.
 *              See ANALOG_TRIGGERS_LICENSE.md in the SDK root.
 */

#pragma once

#include <cstdint>

namespace rex::input::nx {

class AnalogTrigger {
 public:
  uint8_t Resolve(bool pressed, bool has_analog, uint16_t value, uint16_t raw, uint64_t now,
                  uint64_t grace) {
    if (!has_analog) {
      waiting_ = false;
      return pressed ? 0xFF : 0;
    }
    if (!pressed || raw != 0) {
      waiting_ = false;
      return static_cast<uint8_t>(value >> 8);
    }
    if (!waiting_) {
      waiting_ = true;
      since_ = now;
    }
    return now - since_ >= grace ? 0xFF : static_cast<uint8_t>(value >> 8);
  }

 private:
  bool waiting_ = false;
  uint64_t since_ = 0;
};

}  // namespace rex::input::nx
