// Plays WAV clips from LittleFS (and simple beep patterns) through an I2S
// amplifier such as the MAX98357A, or (AUDIO_OUTPUT_BUZZER) plays one beep
// pattern per clip id on a buzzer module. Playback runs in its own FreeRTOS task, so
// calls from loop() or Bluetooth callbacks return immediately.
#pragma once

#include <stdint.h>

enum class Beep : uint8_t {
  Ack,          // short confirmation
  MissingClip,  // a requested clip is not stored on the band
  LostAlert,    // phone out of range and no CLIP_OUT_OF_RANGE stored
  FindMe,       // loud repeating chirp so the parent can locate the band
  TestTone,     // serial test: 1 kHz tone for 5 s at full level
  TestSlow,     // serial test: 1 Hz wave for 10 s, slow enough for a multimeter
};

namespace Audio {
using StateCallback = void (*)();

bool begin(StateCallback onStateChange);
// Queue a clip; interrupts whatever is playing. Falls back to a beep when
// the clip does not exist.
void playClip(uint8_t id);
void playBeep(Beep b);
void stop();
void setVolume(uint8_t percent);  // 0-100, saved across restarts
uint8_t volume();
bool isPlaying();
uint8_t currentClip();  // 0xFF when idle or playing a beep
// True when playClip(id) gives that message (a stored WAV, or any id on a buzzer).
bool canPlay(uint8_t id);
const char* outputName();  // "i2s", "dac" or "buzzer", reported in the Info characteristic
// Stops sound and frees the output hardware (pin tests). Restart afterwards.
void release();
// Extra serial test commands of the sound back end (buzzer: p, f). True if handled.
bool testCommand(char c);
}  // namespace Audio
