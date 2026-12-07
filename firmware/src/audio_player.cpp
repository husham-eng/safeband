#include "config.h"
#if AUDIO_OUTPUT == AUDIO_OUTPUT_I2S || AUDIO_OUTPUT == AUDIO_OUTPUT_DAC
#include "audio_player.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <driver/i2s.h>
#include <math.h>

#include "clip_store.h"
#include "config.h"

namespace {
constexpr i2s_port_t kPort = I2S_NUM_0;
constexpr uint32_t kDefaultRate = 16000;
constexpr size_t kFramesPerBlock = 256;

enum class CmdType : uint8_t { Clip, Beep, Stop };
struct Cmd {
  CmdType type;
  uint8_t arg;
};

struct Note {
  uint16_t hz;  // 0 = silence
  uint16_t ms;
};

QueueHandle_t queue = nullptr;
volatile bool stopRequested = false;
volatile bool playing = false;
volatile uint8_t playingClip = 0xFF;
volatile uint8_t vol = AUDIO_DEFAULT_VOLUME;
volatile int32_t gainQ15 = 0;  // volume as Q15 gain
Audio::StateCallback stateCb = nullptr;
uint32_t currentRate = kDefaultRate;
int16_t frameBuf[kFramesPerBlock * 2];  // stereo frames

void updateGain() {
  const float v = vol / 100.0f;
  gainQ15 = (int32_t)(v * v * 32767.0f);  // squared: closer to perceived loudness
}

void notify() {
  if (stateCb) stateCb();
}

constexpr bool kDac = AUDIO_OUTPUT == AUDIO_OUTPUT_DAC;

void ampEnable(bool on) {
#if PIN_AMP_SD >= 0 && AUDIO_OUTPUT == AUDIO_OUTPUT_I2S
  digitalWrite(PIN_AMP_SD, on ? HIGH : LOW);
  if (on) delay(5);  // amp wake-up time
#endif
}

void setRate(uint32_t rate) {
  if (rate != currentRate) {
    i2s_set_sample_rates(kPort, rate);
    currentRate = rate;
  }
}

inline int16_t scale(int32_t s) {
  s = (s * gainQ15) >> 15;
  if (s > 32767) s = 32767;
  if (s < -32768) s = -32768;
  return (int16_t)s;
}

void writeFrames(size_t frames) {
  size_t written = 0;
  if (kDac) {
    // The built-in DAC takes unsigned samples (0x8000 = silence).
    for (size_t i = 0; i < frames * 2; i++) frameBuf[i] ^= (int16_t)0x8000;
  }
  i2s_write(kPort, frameBuf, frames * 2 * sizeof(int16_t), &written, portMAX_DELAY);
}

void finishOutput() {
  // Flush a little silence so the last samples are heard, then mute.
  memset(frameBuf, 0, sizeof(frameBuf));
  // DAC: fill every DMA buffer with mid-level silence and leave it looping
  // there, so the output never jumps to 0 V (that would thump in the speaker).
  for (int i = 0; i < (kDac ? 8 : 4); i++) writeFrames(kFramesPerBlock);
  if (!kDac) i2s_zero_dma_buffer(kPort);
  ampEnable(false);
}

void playNotes(const Note* notes, size_t count, uint8_t repeat) {
  setRate(kDefaultRate);
  for (uint8_t r = 0; r < repeat && !stopRequested; r++) {
    for (size_t n = 0; n < count && !stopRequested; n++) {
      const uint32_t total = (uint32_t)notes[n].ms * kDefaultRate / 1000;
      const float step = 2.0f * (float)M_PI * notes[n].hz / kDefaultRate;
      float ph = 0;
      uint32_t done = 0;
      while (done < total && !stopRequested) {
        const size_t frames = min<uint32_t>(kFramesPerBlock, total - done);
        for (size_t i = 0; i < frames; i++) {
          int16_t s = 0;
          if (notes[n].hz) {
            s = scale((int32_t)(sinf(ph) * 20000.0f));
            ph += step;
            if (ph > 2.0f * (float)M_PI) ph -= 2.0f * (float)M_PI;
          }
          frameBuf[2 * i] = frameBuf[2 * i + 1] = s;
        }
        writeFrames(frames);
        done += frames;
      }
    }
  }
}

void playBeepPattern(Beep b) {
  static const Note ack[] = {{1760, 80}};
  static const Note missing[] = {{880, 120}, {0, 80}, {660, 160}};
  static const Note lost[] = {{1320, 200}, {0, 100}, {1320, 200}, {0, 100}, {1760, 400}, {0, 400}};
  static const Note findMe[] = {{2000, 120}, {0, 60}, {2400, 120}, {0, 400}};
  switch (b) {
    case Beep::Ack: playNotes(ack, 1, 1); break;
    case Beep::MissingClip: playNotes(missing, 3, 1); break;
    case Beep::LostAlert: playNotes(lost, 6, 2); break;
    case Beep::FindMe: playNotes(findMe, 4, FIND_ME_DURATION_MS / 700); break;
    case Beep::TestTone:
    case Beep::TestSlow: {
      // Full level, whatever the volume, so the output can be measured.
      static const Note tone[] = {{1000, 5000}};
      static const Note slow[] = {{1, 10000}};
      const int32_t saved = gainQ15;
      gainQ15 = 32767;
      playNotes(b == Beep::TestTone ? tone : slow, 1, 1);
      gainQ15 = saved;
      break;
    }
  }
}

struct WavInfo {
  uint16_t channels = 0;
  uint16_t bits = 0;
  uint32_t rate = 0;
  uint32_t dataSize = 0;
};

bool readU32(File& f, uint32_t& v) { return f.read((uint8_t*)&v, 4) == 4; }

// Walks the RIFF chunks; leaves the file positioned at the start of the PCM data.
bool parseWav(File& f, WavInfo& w) {
  uint8_t hdr[12];
  if (f.read(hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) return false;
  bool haveFmt = false;
  while (f.available()) {
    char id[4];
    uint32_t size;
    if (f.read((uint8_t*)id, 4) != 4 || !readU32(f, size)) return false;
    if (!memcmp(id, "fmt ", 4)) {
      uint8_t fmt[16];
      if (size < 16 || f.read(fmt, 16) != 16) return false;
      const uint16_t format = fmt[0] | (fmt[1] << 8);
      w.channels = fmt[2] | (fmt[3] << 8);
      w.rate = fmt[4] | (fmt[5] << 8) | (fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
      w.bits = fmt[14] | (fmt[15] << 8);
      if (format != 1 /* PCM */) return false;
      f.seek(f.position() + (size - 16) + (size & 1));
      haveFmt = true;
    } else if (!memcmp(id, "data", 4)) {
      w.dataSize = min<uint32_t>(size, f.size() - f.position());
      return haveFmt && (w.bits == 8 || w.bits == 16) && (w.channels == 1 || w.channels == 2) &&
             w.rate >= 8000 && w.rate <= 48000;
    } else {
      f.seek(f.position() + size + (size & 1));
    }
  }
  return false;
}

bool playWav(uint8_t id) {
  char path[24];
  ClipStore::clipPath(id, path, sizeof(path));
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  WavInfo w;
  if (!parseWav(f, w)) {
    Serial.printf("[audio] %s: unsupported WAV (use 16-bit PCM, 8-48 kHz)\n", path);
    f.close();
    return false;
  }
  Serial.printf("[audio] %s: %lu Hz, %u-bit, %u ch, %lu bytes (%.1f s)\n", path, (unsigned long)w.rate, w.bits,
                w.channels, (unsigned long)w.dataSize,
                (double)w.dataSize / ((w.bits / 8) * w.channels * (double)w.rate));
  setRate(w.rate);
  const size_t bytesPerFrame = (w.bits / 8) * w.channels;
  static uint8_t in[kFramesPerBlock * 4];
  uint32_t left = w.dataSize;
  while (left >= bytesPerFrame && !stopRequested) {
    const size_t want = min<uint32_t>(left, kFramesPerBlock * bytesPerFrame);
    const size_t got = f.read(in, want - (want % bytesPerFrame));
    if (got == 0) break;
    const size_t frames = got / bytesPerFrame;
    for (size_t i = 0; i < frames; i++) {
      int32_t s;
      if (w.bits == 16) {
        const int16_t* p = (const int16_t*)(in + i * bytesPerFrame);
        s = (w.channels == 2) ? ((int32_t)p[0] + p[1]) / 2 : p[0];
      } else {  // 8-bit unsigned
        const uint8_t* p = in + i * bytesPerFrame;
        s = (w.channels == 2) ? (((int32_t)p[0] + p[1]) / 2 - 128) << 8 : ((int32_t)p[0] - 128) << 8;
      }
      frameBuf[2 * i] = frameBuf[2 * i + 1] = scale(s);
    }
    writeFrames(frames);
    left -= got;
  }
  f.close();
  return true;
}

void audioTask(void*) {
  Cmd cmd;
  for (;;) {
    if (xQueueReceive(queue, &cmd, portMAX_DELAY) != pdTRUE) continue;
    if (cmd.type == CmdType::Stop) continue;
    stopRequested = false;
    playing = true;
    playingClip = cmd.type == CmdType::Clip ? cmd.arg : 0xFF;
    notify();
    ampEnable(true);
    if (cmd.type == CmdType::Clip) {
      Serial.printf("[audio] play clip %u (volume %u%%, output %s)\n", cmd.arg, vol, Audio::outputName());
      if (!ClipStore::exists(cmd.arg)) {
        Serial.printf("[audio] clip %u is not stored: short beep instead\n", cmd.arg);
        playBeepPattern(Beep::MissingClip);
      } else if (!playWav(cmd.arg)) {
        playBeepPattern(Beep::MissingClip);
      }
    } else {
      playBeepPattern((Beep)cmd.arg);
    }
    finishOutput();
    Serial.println("[audio] done");
    playing = false;
    playingClip = 0xFF;
    // Only report idle if nothing else is waiting (avoids flicker in the app).
    if (uxQueueMessagesWaiting(queue) == 0) notify();
  }
}

void send(CmdType t, uint8_t arg) {
  if (!queue) return;
  // A new request replaces anything queued or playing.
  stopRequested = true;
  xQueueReset(queue);
  Cmd c{t, arg};
  xQueueSend(queue, &c, 0);
}
}  // namespace

namespace Audio {

bool begin(StateCallback onStateChange) {
  stateCb = onStateChange;
#if PIN_AMP_SD >= 0 && AUDIO_OUTPUT == AUDIO_OUTPUT_I2S
  pinMode(PIN_AMP_SD, OUTPUT);
#endif
  ampEnable(false);

  Preferences prefs;
  prefs.begin("safeband", true);
  vol = prefs.getUChar("volume", AUDIO_DEFAULT_VOLUME);
  prefs.end();
  updateGain();

  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = kDefaultRate;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = kDac ? I2S_COMM_FORMAT_STAND_MSB : I2S_COMM_FORMAT_STAND_I2S;
  if (kDac) cfg.mode = (i2s_mode_t)(cfg.mode | I2S_MODE_DAC_BUILT_IN);
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 6;
  cfg.dma_buf_len = kFramesPerBlock;
  cfg.use_apll = false;
  cfg.tx_desc_auto_clear = !kDac;  // I2S: output zeros on underrun; DAC: repeat mid-level silence

  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = PIN_I2S_BCLK;
  pins.ws_io_num = PIN_I2S_LRC;
  pins.data_out_num = PIN_I2S_DOUT;
  pins.data_in_num = I2S_PIN_NO_CHANGE;

#if AUDIO_OUTPUT == AUDIO_OUTPUT_DAC
  // Built-in DAC: both channels on, GPIO25 (DAC1) and GPIO26 (DAC2) carry the same sound.
  (void)pins;
  const bool ok = i2s_driver_install(kPort, &cfg, 0, nullptr) == ESP_OK && i2s_set_pin(kPort, nullptr) == ESP_OK &&
                  i2s_set_dac_mode(I2S_DAC_CHANNEL_BOTH_EN) == ESP_OK;
#else
  const bool ok = i2s_driver_install(kPort, &cfg, 0, nullptr) == ESP_OK && i2s_set_pin(kPort, &pins) == ESP_OK;
#endif
  if (!ok) {
    Serial.println("[audio] I2S init failed");
    return false;
  }
  if (kDac) {
    memset(frameBuf, 0, sizeof(frameBuf));
    for (int i = 0; i < 8; i++) writeFrames(kFramesPerBlock);
  } else {
    i2s_zero_dma_buffer(kPort);
  }

  queue = xQueueCreate(4, sizeof(Cmd));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, nullptr, 5, nullptr, 1);
  return true;
}

void playClip(uint8_t id) { send(CmdType::Clip, id); }
void playBeep(Beep b) { send(CmdType::Beep, (uint8_t)b); }

void stop() {
  stopRequested = true;
  if (queue) xQueueReset(queue);
}

void setVolume(uint8_t percent) {
  if (percent > 100) percent = 100;
  vol = percent;
  updateGain();
  Preferences prefs;
  prefs.begin("safeband", false);
  prefs.putUChar("volume", percent);
  prefs.end();
}

uint8_t volume() { return vol; }
bool isPlaying() { return playing; }
uint8_t currentClip() { return playingClip; }
bool canPlay(uint8_t id) { return ClipStore::exists(id); }
const char* outputName() { return kDac ? "dac" : "i2s"; }

bool testCommand(char) { return false; }

void release() {
  stop();
  delay(50);
  i2s_driver_uninstall(kPort);  // frees the pins / DAC for a hardware test
}

}  // namespace Audio

#endif  // AUDIO_OUTPUT == AUDIO_OUTPUT_I2S || AUDIO_OUTPUT == AUDIO_OUTPUT_DAC
