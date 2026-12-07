// Buzzer back end for the Audio API (AUDIO_OUTPUT == AUDIO_OUTPUT_BUZZER).
// A buzzer cannot speak, so every message id gets its own beep pattern
// (see docs/WIRING.md for the list). Patterns run in their own FreeRTOS task.
#include "config.h"
#if AUDIO_OUTPUT == AUDIO_OUTPUT_BUZZER
#include <Arduino.h>
#include <Preferences.h>

#include "audio_player.h"

namespace {
// One step: buzzer on for `on` ms, then off for `off` ms.
struct Step {
  uint16_t on;
  uint16_t off;
};

constexpr uint16_t S = 120;  // short beep
constexpr uint16_t L = 450;  // long beep
constexpr uint16_t G = 150;  // gap between beeps
constexpr size_t kMaxSteps = 16;

enum class CmdType : uint8_t { Clip, Beep };
struct Cmd {
  CmdType type;
  uint8_t arg;
};

QueueHandle_t queue = nullptr;
volatile bool stopRequested = false;
volatile bool playing = false;
volatile uint8_t playingClip = 0xFF;
volatile uint8_t vol = AUDIO_DEFAULT_VOLUME;
Audio::StateCallback stateCb = nullptr;

#if BUZZER_PASSIVE
constexpr uint8_t kLedcChannel = 4;  // channels 0-3 left free
#endif

void buzz(bool on) {
#if BUZZER_PASSIVE
  if (on) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttach(PIN_BUZZER, BUZZER_TONE_HZ, 8);
    ledcWriteTone(PIN_BUZZER, BUZZER_TONE_HZ);
#else
    ledcSetup(kLedcChannel, BUZZER_TONE_HZ, 8);
    ledcAttachPin(PIN_BUZZER, kLedcChannel);
    ledcWriteTone(kLedcChannel, BUZZER_TONE_HZ);
#endif
    return;
  }
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcDetach(PIN_BUZZER);
#else
  ledcDetachPin(PIN_BUZZER);
#endif
  pinMode(PIN_BUZZER, OUTPUT);
#endif
  digitalWrite(PIN_BUZZER, (on != (bool)BUZZER_ACTIVE_LOW) ? HIGH : LOW);
}

// Waits up to ms, returning early (false) when a new command arrives.
bool wait(uint32_t ms) {
  const uint32_t start = millis();
  while (millis() - start < ms) {
    if (stopRequested) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return !stopRequested;
}

void run(const Step* steps, size_t n, uint8_t repeat, uint16_t pauseMs) {
  if (vol == 0) return;  // volume 0 = silent
  for (uint8_t r = 0; r < repeat; r++) {
    for (size_t i = 0; i < n; i++) {
      buzz(true);
      const bool go = wait(steps[i].on);
      buzz(false);
      if (!go || !wait(steps[i].off)) return;
    }
    if (r + 1 < repeat && !wait(pauseMs)) return;
  }
}

void beepPattern(Beep b) {
  static const Step ack[] = {{60, 0}};
  static const Step missing[] = {{S, G}, {S, 0}};
  static const Step lost[] = {{300, 150}, {300, 150}, {300, 0}};
  static const Step findMe[] = {{150, 100}, {150, 0}};
  switch (b) {
    case Beep::Ack: run(ack, 1, 1, 0); break;
    case Beep::MissingClip: run(missing, 2, 1, 0); break;
    case Beep::LostAlert: run(lost, 3, 2, 700); break;
    case Beep::FindMe: run(findMe, 2, FIND_ME_DURATION_MS / 1000, 600); break;
    case Beep::TestTone:
    case Beep::TestSlow: {
      static const Step longBeep[] = {{2000, 0}};
      run(longBeep, 1, 1, 0);
      break;
    }
  }
}

// Message ids 0-5 have hand-picked patterns (ids from docs/BLE_PROTOCOL.md).
// Any other id: two quick ticks, then one long beep per tens digit and one
// short beep per units digit, so every id sounds different.
size_t clipPattern(uint8_t id, Step* out) {
  static const Step p0[] = {{S, 0}};                    // I see you
  static const Step p1[] = {{L, G}, {L, 0}};            // don't fight
  static const Step p2[] = {{S, G}, {S, G}, {S, 0}};    // come to me now
  static const Step p3[] = {{S, G}, {L, 0}};            // drink water
  static const Step p4[] = {{L, G}, {S, G}, {L, 0}};    // time to go home
  static const Step p5[] = {{S, 80}, {S, 0}};           // well done
  static const Step* fixed[] = {p0, p1, p2, p3, p4, p5};
  static const size_t fixedLen[] = {1, 2, 3, 2, 3, 2};
  if (id < 6) {
    memcpy(out, fixed[id], fixedLen[id] * sizeof(Step));
    return fixedLen[id];
  }
  size_t n = 0;
  out[n++] = {40, 60};
  out[n++] = {40, 400};
  for (uint8_t i = 0; i < id / 10 && n < kMaxSteps; i++) out[n++] = {L, G};
  for (uint8_t i = 0; i < id % 10 && n < kMaxSteps; i++) out[n++] = {S, G};
  out[n - 1].off = 0;
  return n;
}

void notify() {
  if (stateCb) stateCb();
}

void buzzerTask(void*) {
  Cmd cmd;
  Step steps[kMaxSteps];
  for (;;) {
    if (xQueueReceive(queue, &cmd, portMAX_DELAY) != pdTRUE) continue;
    stopRequested = false;
    playing = true;
    playingClip = cmd.type == CmdType::Clip ? cmd.arg : 0xFF;
    notify();
    if (cmd.type == CmdType::Beep) {
      beepPattern((Beep)cmd.arg);
#if PIN_ISD_PLAYL >= 0
    } else if (cmd.arg == ISD_CLIP_ID) {
      // PLAYL plays while held HIGH and stops when released (or at the end).
      digitalWrite(PIN_ISD_PLAYL, HIGH);
      wait(ISD_MESSAGE_MS);
      digitalWrite(PIN_ISD_PLAYL, LOW);
#endif
    } else if (cmd.arg == CLIP_OUT_OF_RANGE) {
      beepPattern(Beep::LostAlert);
    } else {
      run(steps, clipPattern(cmd.arg, steps), 1, 0);
    }
    buzz(false);
    playing = false;
    playingClip = 0xFF;
    if (uxQueueMessagesWaiting(queue) == 0) notify();
  }
}

void send(CmdType t, uint8_t arg) {
  if (!queue) return;
  stopRequested = true;
  xQueueReset(queue);
  Cmd c{t, arg};
  xQueueSend(queue, &c, 0);
}
}  // namespace

namespace Audio {

bool begin(StateCallback onStateChange) {
  stateCb = onStateChange;
  pinMode(PIN_BUZZER, OUTPUT);
  buzz(false);
#if PIN_ISD_PLAYL >= 0
  pinMode(PIN_ISD_PLAYL, OUTPUT);
  digitalWrite(PIN_ISD_PLAYL, LOW);
#endif

  Preferences prefs;
  prefs.begin("safeband", true);
  vol = prefs.getUChar("volume", AUDIO_DEFAULT_VOLUME);
  prefs.end();

  queue = xQueueCreate(4, sizeof(Cmd));
  xTaskCreatePinnedToCore(buzzerTask, "buzzer", 3072, nullptr, 5, nullptr, 1);
  Serial.printf("[audio] buzzer on GPIO%d (%s, %s)\n", PIN_BUZZER, BUZZER_ACTIVE_LOW ? "active-low" : "active-high",
                BUZZER_PASSIVE ? "passive" : "active");
  return true;
}

void playClip(uint8_t id) {
  if (id < AUDIO_MAX_CLIPS) send(CmdType::Clip, id);
}
void playBeep(Beep b) { send(CmdType::Beep, (uint8_t)b); }

void stop() {
  stopRequested = true;
  if (queue) xQueueReset(queue);
}

void setVolume(uint8_t percent) {
  if (percent > 100) percent = 100;
  vol = percent;  // a buzzer has one loudness: only 0 (silent) changes anything
  Preferences prefs;
  prefs.begin("safeband", false);
  prefs.putUChar("volume", percent);
  prefs.end();
}

uint8_t volume() { return vol; }
bool isPlaying() { return playing; }
uint8_t currentClip() { return playingClip; }
bool canPlay(uint8_t id) { return id < AUDIO_MAX_CLIPS; }
const char* outputName() { return "buzzer"; }
void release() { stop(); }

}  // namespace Audio

#endif  // AUDIO_OUTPUT == AUDIO_OUTPUT_BUZZER
