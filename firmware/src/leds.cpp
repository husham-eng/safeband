#include "leds.h"

#include <Arduino.h>

#include "config.h"

namespace {
LedPattern autoPattern = LedPattern::GreenBlinkSlow;
LedPattern overridePattern = LedPattern::Off;
bool overrideActive = false;
uint32_t overrideUntil = 0;  // 0 = no timeout
uint32_t flashUntil = 0;

void write(bool green, bool red) {
  digitalWrite(PIN_LED_GREEN, green ? HIGH : LOW);
  digitalWrite(PIN_LED_RED, red ? HIGH : LOW);
}

// Returns true when `now` falls in the "on" part of a period.
bool phase(uint32_t now, uint32_t period, uint32_t onTime) {
  return (now % period) < onTime;
}
}  // namespace

namespace Leds {

void begin() {
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  write(false, false);
}

void setAuto(LedPattern p) { autoPattern = p; }

void setOverride(LedPattern p, uint32_t durationMs) {
  overridePattern = p;
  overrideActive = true;
  overrideUntil = durationMs ? millis() + durationMs : 0;
}

void clearOverride() { overrideActive = false; }

bool overridden() {
  return overrideActive && !(overrideUntil && (int32_t)(millis() - overrideUntil) >= 0);
}

void flashRed(uint16_t ms) { flashUntil = millis() + ms; }

void update() {
  const uint32_t now = millis();
  if (overrideActive && overrideUntil && (int32_t)(now - overrideUntil) >= 0) {
    overrideActive = false;
  }
  const LedPattern p = overrideActive ? overridePattern : autoPattern;

  bool g = false, r = false;
  switch (p) {
    case LedPattern::Off: break;
    case LedPattern::GreenOn: g = true; break;
    case LedPattern::RedOn: r = true; break;
    case LedPattern::BothOn: g = r = true; break;
    case LedPattern::GreenBlinkSlow: g = phase(now, 1000, 500); break;
    case LedPattern::GreenHeartbeat: g = phase(now, 2000, 100); break;
    case LedPattern::RedBlinkSlow: r = phase(now, 1000, 500); break;
    case LedPattern::RedBlinkFast: r = phase(now, 250, 125); break;
    case LedPattern::BothAlternate:
      g = phase(now, 400, 200);
      r = !g;
      break;
  }
  if ((int32_t)(flashUntil - now) > 0) r = true;
  write(g, r);
}

}  // namespace Leds
