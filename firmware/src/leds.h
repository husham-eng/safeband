// Non-blocking red/green LED patterns.
#pragma once

#include <stdint.h>

enum class LedPattern : uint8_t {
  Off = 0,
  GreenOn,
  RedOn,
  GreenBlinkSlow,   // waiting for the parent's phone
  GreenHeartbeat,   // connected, all good (short blink every 2 s)
  RedBlinkSlow,     // weak signal, child is getting far
  RedBlinkFast,     // connection lost
  BothAlternate,    // find-me / attention
  BothOn,
};

namespace Leds {
void begin();
// Pattern chosen by the firmware from the band's state.
void setAuto(LedPattern p);
// Pattern forced by the parent's app; LedPattern count (0xFF) returns to auto.
void setOverride(LedPattern p, uint32_t durationMs = 0);
void clearOverride();
bool overridden();
// Brief red blink on top of the current pattern (low battery reminder).
void flashRed(uint16_t ms = 80);
void update();  // call often from loop()
}  // namespace Leds
