// Bluetooth Low Energy link to the parent's phone (GATT server).
// The wire format is documented in docs/BLE_PROTOCOL.md.
#pragma once

#include <stdint.h>

namespace BleLink {
struct Callbacks {
  void (*onConnected)();
  void (*onDisconnected)();
  void (*onFindMe)();
};

void begin(const Callbacks& cb);
bool connected();
// Signal strength of the current link in dBm, or 0 when unknown.
int8_t rssi();
// Push the current status to the phone (no-op when not subscribed).
void notifyStatus();
void setBattery(uint8_t percent);
void setFindMeActive(bool active);
void setLowBattery(bool low);
}  // namespace BleLink
