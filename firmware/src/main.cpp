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
#include <driver/dac.h>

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

// Serial monitor test commands (type a letter or digit in the monitor):
//   t       1 kHz tone on the speaker for 5 s
//   s       slow 1 Hz wave for 10 s: a multimeter on D25 swings ~0.7-2.6 V
//   0-9     play message 0-9
//   i       print version, sound output and stored messages
//   x       stop
//   p       buzzer: switch active/passive type (remembered)
//   f       buzzer: next tone 2000-5000 Hz for a passive buzzer (remembered)
//   d       buzzer: reset type, trigger and tone to the defaults in config.h
//   l       buzzer: switch LOW/HIGH trigger, HIGH when driven through an NPN (remembered)
//   h       pin test: D25 fully ON (3.3 V) for 5 s, then the band restarts
//   r       DAC test: D25 rises slowly 0 -> 3.2 V over 8 s, then the band restarts
void handleSerial() {
  while (Serial.available()) {
    const char c = Serial.read();
    if (Audio::testCommand(c)) {
      // handled by the sound back end
    } else if (c >= '0' && c <= '9') {
      Audio::playClip(c - '0');
    } else if (c == 't') {
      Serial.println("[test] 1 kHz tone for 5 s");
      Audio::playBeep(Beep::TestTone);
    } else if (c == 's') {
      Serial.println("[test] slow wave for 10 s: measure D25 to GND with a multimeter (DC volts)");
      Audio::playBeep(Beep::TestSlow);
    } else if (c == 'x') {
      Audio::stop();
      Serial.println("[test] stop");
    } else if (c == 'h') {
      Serial.println("[test] D25 = 3.3 V for 5 s (LED on D25 should be bright, multimeter ~3.3 V)");
      Audio::release();
      dac_output_disable(DAC_CHANNEL_1);
      pinMode(25, OUTPUT);
      digitalWrite(25, HIGH);
      delay(5000);
      digitalWrite(25, LOW);
      Serial.println("[test] D25 = 0 V. Restarting...");
      delay(200);
      ESP.restart();
    } else if (c == 'r') {
      Serial.println("[test] D25 rising 0 -> 3.2 V over 8 s (DAC). LED lights up near the end");
      Audio::release();
      for (int v = 0; v <= 255; v++) {
        dacWrite(25, v);
        if (v % 32 == 0) Serial.printf("[test] D25 about %.1f V\n", v * 3.3 / 255);
        delay(31);
      }
      delay(2000);
      dacWrite(25, 0);
      Serial.println("[test] done. Restarting...");
      delay(200);
      ESP.restart();
    } else if (c == 'i') {
      Serial.printf("[info] SafeBand firmware %s, sound output %s, volume %u%%, messages stored mask 0x%08lx\n",
                    SAFEBAND_FW_VERSION, Audio::outputName(), Audio::volume(),
                    (unsigned long)ClipStore::clipMask());
    }
  }
}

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
  Serial.printf("SafeBand firmware %s ready, sound output %s. Type i, t, s or 0-9 here to test.\n",
                SAFEBAND_FW_VERSION, Audio::outputName());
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

  handleSerial();
  Leds::update();
  delay(10);
}
