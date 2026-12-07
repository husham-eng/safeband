// SafeBand: screenless child wristband.
//
// The parent's Android app connects over Bluetooth Low Energy and can:
//   * play a stored voice instruction ("I see you, don't go far"...)
//   * upload new recordings in the parent's own voice
//   * set the red/green LEDs, change volume, ring the band to find it
// When the phone is lost (child out of range) the band blinks red and,
// after LOST_ALERT_AFTER_MS, plays a "come back" clip or alert beep.

#include <Arduino.h>
#include <NimBLEDevice.h>

#include "audio_player.h"
#include "battery.h"
#include "ble_link.h"
#include "clip_store.h"
#include "config.h"
#include "leds.h"

namespace {
enum class LinkState : uint8_t { WaitingFirstConnection, Connected, Lost };

volatile LinkState linkState = LinkState::WaitingFirstConnection;
volatile uint32_t lostSince = 0;
uint32_t lastLostAlert = 0;
uint32_t findMeUntil = 0;
uint32_t lastRssiPoll = 0;
uint32_t lastBatteryRead = 0;
uint32_t lastLowBatteryFlash = 0;
uint8_t weakSamples = 0;
bool weakSignal = false;
bool lowBattery = false;

void onConnected() {
  linkState = LinkState::Connected;
  weakSamples = 0;
  weakSignal = false;
}

void onDisconnected() {
  linkState = LinkState::Lost;
  lostSince = millis();
  lastLostAlert = 0;
}

void onFindMe() {
  findMeUntil = millis() + FIND_ME_DURATION_MS;
  Leds::setOverride(LedPattern::BothAlternate, FIND_ME_DURATION_MS);
  Audio::playBeep(Beep::FindMe);
  BleLink::setFindMeActive(true);
}

void onAudioStateChange() { BleLink::notifyStatus(); }

// Holding the button while powering on for RESET_HOLD_MS forgets paired phones.
void checkFactoryReset() {
  pinMode(PIN_RESET_BUTTON, INPUT_PULLUP);
  if (digitalRead(PIN_RESET_BUTTON) != LOW) return;
  const uint32_t start = millis();
  while (digitalRead(PIN_RESET_BUTTON) == LOW) {
    Leds::setAuto(LedPattern::RedBlinkFast);
    Leds::update();
    if (millis() - start >= RESET_HOLD_MS) {
      NimBLEDevice::deleteAllBonds();
      Serial.println("[main] all paired phones forgotten");
      Leds::setAuto(LedPattern::BothOn);
      Leds::update();
      delay(1000);
      return;
    }
    delay(10);
  }
}

void updateLinkLeds(uint32_t now) {
  switch (linkState) {
    case LinkState::WaitingFirstConnection:
      Leds::setAuto(LedPattern::GreenBlinkSlow);
      break;
    case LinkState::Connected:
      Leds::setAuto(weakSignal ? LedPattern::RedBlinkSlow : LedPattern::GreenHeartbeat);
      break;
    case LinkState::Lost:
      Leds::setAuto(LedPattern::RedBlinkFast);
      break;
  }

  if (linkState == LinkState::Connected && now - lastRssiPoll >= RSSI_POLL_MS) {
    lastRssiPoll = now;
    const int8_t r = BleLink::rssi();
    // Need 3 readings in a row to change state, to avoid flicker.
    if (r != 0 && r < RSSI_WEAK_DBM) {
      if (weakSamples < 3) weakSamples++;
    } else if (weakSamples > 0) {
      weakSamples--;
    }
    weakSignal = weakSamples >= 3 ? true : (weakSamples == 0 ? false : weakSignal);
  }
}

void updateLostAlert(uint32_t now) {
  if (LOST_ALERT_AFTER_MS == 0 || linkState != LinkState::Lost) return;
  if (now - lostSince < LOST_ALERT_AFTER_MS) return;
  if (lastLostAlert && now - lastLostAlert < LOST_ALERT_REPEAT_MS) return;
  lastLostAlert = now;
  Serial.println("[main] phone lost: playing come-back alert");
  if (Audio::canPlay(CLIP_OUT_OF_RANGE)) {
    Audio::playClip(CLIP_OUT_OF_RANGE);
  } else {
    Audio::playBeep(Beep::LostAlert);
  }
}

void updateBattery(uint32_t now) {
  if (lastBatteryRead == 0 || now - lastBatteryRead >= 30000) {
    lastBatteryRead = now ? now : 1;
    const uint8_t pct = Battery::percent();
    BleLink::setBattery(pct);
    lowBattery = pct != 0xFF && pct <= BATTERY_LOW_PCT;  // 0xFF = no battery (USB power)
    BleLink::setLowBattery(lowBattery);
  }
  // Low battery: a short red blink every 5 s on top of the normal pattern.
  if (lowBattery && now - lastLowBatteryFlash >= 5000) {
    lastLowBatteryFlash = now;
    Leds::flashRed();
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.printf("\nSafeBand firmware %s\n", SAFEBAND_FW_VERSION);

  Leds::begin();
  Battery::begin();
  ClipStore::begin();
  Audio::begin(onAudioStateChange);

  BleLink::begin({onConnected, onDisconnected, onFindMe});
  checkFactoryReset();

  Audio::playBeep(Beep::Ack);  // "I'm on"
}

void loop() {
  const uint32_t now = millis();

  updateLinkLeds(now);
  updateLostAlert(now);
  updateBattery(now);

  if (findMeUntil && (int32_t)(now - findMeUntil) >= 0) {
    findMeUntil = 0;
    BleLink::setFindMeActive(false);
  }

  Leds::update();
  delay(10);
}
