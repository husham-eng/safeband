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

constexpr uint16_t S = 1000;  // short beep
constexpr uint16_t L = 2500;  // long beep
constexpr uint16_t G = 500;   // gap between beeps
constexpr uint32_t kClipTotalMs = 10000;  // each message lasts about 10 s
constexpr uint16_t kClipRepeatGap = 1500;  // pause between repeats of its pattern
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

// Buzzer type and tone can be changed from the serial monitor (p / f) and are
// remembered, so no rebuild is needed to find what sounds loudest.
constexpr uint8_t kLedcChannel = 4;  // channels 0-3 left free
constexpr uint16_t kTones[] = {2000, 2700, 3200, 3700, 4000, 4500, 5000};
bool passive = BUZZER_PASSIVE;
bool activeLow = BUZZER_ACTIVE_LOW;
uint16_t toneHz = BUZZER_TONE_HZ;
bool ledcOn = false;

// Square wave of `hz` on the pin (0 = silent). Duty follows the volume, up to
// 50 % (the loudest). Used for a passive buzzer or a speaker on a transistor.
void toneOut(uint16_t hz) {
  if (hz) {
    const uint32_t duty = activeLow ? 255 - (128u * vol / 100) : (128u * vol / 100);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (!ledcOn) ledcAttach(PIN_BUZZER, hz, 8);
    ledcWriteTone(PIN_BUZZER, hz);
    ledcWrite(PIN_BUZZER, duty);
#else
    if (!ledcOn) {
      ledcSetup(kLedcChannel, hz, 8);
      ledcAttachPin(PIN_BUZZER, kLedcChannel);
    }
    ledcWriteTone(kLedcChannel, hz);
    ledcWrite(kLedcChannel, duty);
#endif
    ledcOn = true;
    return;
  }
  if (ledcOn) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcDetach(PIN_BUZZER);
#else
    ledcDetachPin(PIN_BUZZER);
#endif
    pinMode(PIN_BUZZER, OUTPUT);
    ledcOn = false;
  }
  digitalWrite(PIN_BUZZER, activeLow ? HIGH : LOW);  // idle = off
}

void buzz(bool on) {
  if (passive) {
    toneOut(on ? toneHz : 0);
    return;
  }
  if (ledcOn) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcDetach(PIN_BUZZER);
#else
    ledcDetachPin(PIN_BUZZER);
#endif
    pinMode(PIN_BUZZER, OUTPUT);
    ledcOn = false;
  }
  digitalWrite(PIN_BUZZER, (on != activeLow) ? HIGH : LOW);
}

void saveSettings() {
  Preferences prefs;
  prefs.begin("safeband", false);
  prefs.putBool("bzPassive", passive);
  prefs.putUShort("bzTone", toneHz);
  prefs.putBool("bzActiveLow", activeLow);
  prefs.end();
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
  static const Step ack[] = {{150, 0}};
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

// ---------------------------------------------------------------------------
// Melodies for a passive buzzer or a speaker on a transistor (type p = passive).
// Short original tunes, one per message, repeated to about 10 s.
struct Note {
  uint16_t hz;  // 0 = rest
  uint16_t ms;
};

enum : uint16_t {
  N_C5 = 523, N_D5 = 587, N_E5 = 659, N_F5 = 698, N_G5 = 784, N_A5 = 880, N_B5 = 988,
  N_C6 = 1047, N_D6 = 1175, N_E6 = 1319, N_F6 = 1397, N_G6 = 1568, N_A6 = 1760, N_C7 = 2093,
};

// Plays notes with a tiny gap between them so repeated notes stay separate.
bool playNotes(const Note* n, size_t count) {
  for (size_t i = 0; i < count; i++) {
    toneOut(n[i].hz);
    if (!wait(n[i].ms > 25 ? n[i].ms - 25 : n[i].ms)) return false;
    toneOut(0);
    if (!wait(25)) return false;
  }
  return true;
}

const Note mHello[] = {{N_C6, 180}, {N_E6, 180}, {N_G6, 180}, {N_C7, 420}, {0, 300}, {N_G6, 180}, {N_C7, 600}};   // 0 I see you
const Note mGentle[] = {{N_A5, 450}, {N_F5, 450}, {0, 200}, {N_A5, 450}, {N_F5, 700}};                           // 1 don't fight
const Note mCome[] = {{N_E6, 160}, {N_C6, 160}, {N_E6, 160}, {N_C6, 160}, {N_G6, 160}, {N_G6, 160}, {N_C7, 500}};    // 2 come now
const Note mWater[] = {{N_C7, 110}, {N_G6, 110}, {N_E6, 110}, {N_C6, 110}, {0, 120}, {N_E6, 110}, {N_G6, 110}, {N_C7, 300}};  // 3 drink water
const Note mHome[] = {{N_G5, 350}, {N_E5, 350}, {N_F5, 350}, {N_D5, 350}, {N_E5, 350}, {N_C5, 700}};               // 4 go home
const Note mWellDone[] = {{N_C6, 140}, {N_E6, 140}, {N_G6, 140}, {N_C7, 400}, {0, 120}, {N_G6, 140}, {N_C7, 700}};  // 5 well done
const Note mLost[] = {{N_A6, 350}, {N_E6, 350}, {N_A6, 350}, {N_E6, 350}};                                      // 31 come back
const Note* const kMelodies[] = {mHello, mGentle, mCome, mWater, mHome, mWellDone};
const size_t kMelodyLen[] = {7, 5, 7, 8, 6, 7};

// Ids without a hand-written tune get a 5-note phrase from a pentatonic scale,
// chosen from the id so each one is different.
size_t makeMelody(uint8_t id, Note* out) {
  static const uint16_t scale[] = {N_C6, N_D6, N_E6, N_G6, N_A6, N_C7};
  size_t n = 0;
  uint32_t x = id * 2654435761u;
  for (int i = 0; i < 5; i++) {
    out[n++] = {scale[(x >> (i * 3)) % 6], (uint16_t)(i == 4 ? 500 : 200)};
  }
  return n;
}

void playMelodyFor10s(uint8_t id) {
  Note gen[8];
  const Note* m;
  size_t len;
  if (id == CLIP_OUT_OF_RANGE) {
    m = mLost;
    len = 4;
  } else if (id < 6) {
    m = kMelodies[id];
    len = kMelodyLen[id];
  } else {
    len = makeMelody(id, gen);
    m = gen;
  }
  const uint32_t start = millis();
  while (millis() - start < kClipTotalMs) {
    if (!playNotes(m, len)) return;
    if (!wait(kClipRepeatGap)) return;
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
    } else if (passive) {
      if (vol) playMelodyFor10s(cmd.arg);  // a tune per message
    } else if (cmd.arg == CLIP_OUT_OF_RANGE) {
      beepPattern(Beep::LostAlert);
    } else if (BUZZER_ACTIVE_CONTINUOUS_MS > 0) {
      // Active buzzer: fast beeping for BUZZER_ACTIVE_CONTINUOUS_MS, same for every message.
      static const Step fast[] = {{BUZZER_FAST_ON_MS, BUZZER_FAST_OFF_MS}};
      const uint32_t times = BUZZER_ACTIVE_CONTINUOUS_MS / (BUZZER_FAST_ON_MS + BUZZER_FAST_OFF_MS);
      run(fast, 1, (uint8_t)min<uint32_t>(255, max<uint32_t>(1, times)), 0);
    } else {
      // Repeat the message's pattern so the whole message lasts about 10 s.
      const size_t n = clipPattern(cmd.arg, steps);
      uint32_t once = kClipRepeatGap;
      for (size_t i = 0; i < n; i++) once += steps[i].on + steps[i].off;
      const uint32_t times = max<uint32_t>(1, (kClipTotalMs + kClipRepeatGap) / once);
      run(steps, n, (uint8_t)times, kClipRepeatGap);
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
  passive = prefs.getBool("bzPassive", BUZZER_PASSIVE);
  toneHz = prefs.getUShort("bzTone", BUZZER_TONE_HZ);
  activeLow = prefs.getBool("bzActiveLow", BUZZER_ACTIVE_LOW);
  buzz(false);
  prefs.end();

  queue = xQueueCreate(4, sizeof(Cmd));
  xTaskCreatePinnedToCore(buzzerTask, "buzzer", 3072, nullptr, 5, nullptr, 1);
  Serial.printf("[audio] buzzer on GPIO%d (%s, %s, tone %u Hz)\n", PIN_BUZZER,
                activeLow ? "active-low" : "active-high", passive ? "passive" : "active", toneHz);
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

bool testCommand(char c) {
  if (c == 'p') {
    stop();
    vTaskDelay(pdMS_TO_TICKS(50));
    passive = !passive;
    buzz(false);
    saveSettings();
    Serial.printf("[buzzer] type = %s (saved). Type t to hear it.\n", passive ? "passive" : "active");
    return true;
  }
  if (c == 'd') {
    stop();
    vTaskDelay(pdMS_TO_TICKS(50));
    passive = BUZZER_PASSIVE;
    activeLow = BUZZER_ACTIVE_LOW;
    toneHz = BUZZER_TONE_HZ;
    buzz(false);
    saveSettings();
    Serial.println("[buzzer] settings reset to defaults (saved)");
  }
  if (c == 'd' || c == 'i') {
    Serial.printf("[buzzer] type %s, trigger %s, tone %u Hz, message = %s\n", passive ? "passive (melodies)" : "active",
                  activeLow ? "LOW" : "HIGH", toneHz,
                  passive ? "melody ~10 s" : (BUZZER_ACTIVE_CONTINUOUS_MS > 0 ? "fast beeping" : "beep pattern"));
    return c == 'd';  // 'i' also prints the general info line
  }
  if (c == 'l') {
    stop();
    vTaskDelay(pdMS_TO_TICKS(50));
    activeLow = !activeLow;
    buzz(false);
    saveSettings();
    Serial.printf("[buzzer] trigger = %s (saved). Type t to hear it.\n", activeLow ? "LOW (module as sold)" : "HIGH (NPN transistor)");
    return true;
  }
  if (c == 'f') {
    size_t i = 0;
    while (i < sizeof(kTones) / sizeof(kTones[0]) && kTones[i] != toneHz) i++;
    toneHz = kTones[(i + 1) % (sizeof(kTones) / sizeof(kTones[0]))];
    saveSettings();
    Serial.printf("[buzzer] tone = %u Hz (saved, passive buzzer only)\n", toneHz);
    playBeep(Beep::TestTone);
    return true;
  }
  return false;
}

}  // namespace Audio

#endif  // AUDIO_OUTPUT == AUDIO_OUTPUT_BUZZER
