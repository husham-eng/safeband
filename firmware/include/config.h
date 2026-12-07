// SafeBand firmware configuration: pins, Bluetooth IDs and timings.
// Change values here to match your wiring; see firmware/README.md.
#pragma once

#include <stdint.h>

// ---------------------------------------------------------------------------
// Firmware identity
// ---------------------------------------------------------------------------
#define SAFEBAND_FW_VERSION      "0.1.0"
#define SAFEBAND_PROTOCOL_VERSION 1
#define SAFEBAND_NAME_PREFIX     "SafeBand-"   // + last 4 hex digits of MAC

// ---------------------------------------------------------------------------
// Pins (ESP32-DevKitC / ESP32-WROOM-32)
// ---------------------------------------------------------------------------
// LEDs (through a 220-330 ohm resistor to GND)
#define PIN_LED_GREEN   18
#define PIN_LED_RED     19

// MAX98357A I2S amplifier
#define PIN_I2S_BCLK    26
#define PIN_I2S_LRC     25   // a.k.a. WS / LRCLK
#define PIN_I2S_DOUT    22   // to amp DIN
#define PIN_AMP_SD      21   // amp SD (shutdown): HIGH = on. Set -1 if tied to VIN.

// Battery voltage through a 100k/100k divider (LiPo 3.0-4.2 V -> 1.5-2.1 V)
#define PIN_BATTERY_ADC 34   // set -1 if not wired
#define BATTERY_DIVIDER 2.0f
#define BATTERY_EMPTY_MV 3300
#define BATTERY_FULL_MV  4150
#define BATTERY_LOW_PCT  15

// Button: hold at power-up for 5 s to forget all paired phones.
// GPIO0 is the BOOT button on most dev boards.
#define PIN_RESET_BUTTON 0
#define RESET_HOLD_MS    5000

// ---------------------------------------------------------------------------
// Security
// ---------------------------------------------------------------------------
// The phone must enter this 6-digit PIN the first time it pairs, so a stranger
// cannot connect and talk to the child. Print it on a label inside the band and
// CHANGE IT for every band you build.
#define PAIRING_PASSKEY  246810

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------
#define AUDIO_DEFAULT_VOLUME 80     // 0-100
#define AUDIO_MAX_CLIPS      32     // clip ids 0..31 -> /clips/<id>.wav
#define AUDIO_MAX_CLIP_BYTES (512 * 1024)
#define CLIP_OUT_OF_RANGE    31     // played on the band when the phone is lost

// ---------------------------------------------------------------------------
// Behaviour
// ---------------------------------------------------------------------------
// After losing the parent's phone for this long, play CLIP_OUT_OF_RANGE
// (or an alert beep if that clip is missing). 0 disables it.
#define LOST_ALERT_AFTER_MS     10000
#define LOST_ALERT_REPEAT_MS    30000

// Weak-signal warning: RSSI (dBm) of the link below this turns on the
// "far away" LED pattern. The phone app makes its own decision too.
#define RSSI_WEAK_DBM           -85
#define RSSI_POLL_MS            1000

#define FIND_ME_DURATION_MS     10000

// ---------------------------------------------------------------------------
// Bluetooth Low Energy UUIDs (see docs/BLE_PROTOCOL.md)
// ---------------------------------------------------------------------------
#define UUID_SAFEBAND_SERVICE "5afeba4d-0001-4c2a-9a8e-0a1b2c3d4e5f"
#define UUID_CHAR_COMMAND     "5afeba4d-0002-4c2a-9a8e-0a1b2c3d4e5f"
#define UUID_CHAR_STATUS      "5afeba4d-0003-4c2a-9a8e-0a1b2c3d4e5f"
#define UUID_CHAR_UPLOAD      "5afeba4d-0004-4c2a-9a8e-0a1b2c3d4e5f"
#define UUID_CHAR_INFO        "5afeba4d-0005-4c2a-9a8e-0a1b2c3d4e5f"
