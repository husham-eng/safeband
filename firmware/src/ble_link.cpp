#include "ble_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include "audio_player.h"
#include "clip_store.h"
#include "config.h"
#include "leds.h"

namespace {
// Command characteristic opcodes
enum : uint8_t {
  CMD_PLAY = 0x01,
  CMD_STOP = 0x02,
  CMD_SET_VOLUME = 0x03,
  CMD_SET_LED = 0x04,
  CMD_FIND_ME = 0x05,
  CMD_DELETE_CLIP = 0x06,
  CMD_GET_STATUS = 0x07,
  CMD_TEST_BEEP = 0x08,
};
// Upload characteristic opcodes
enum : uint8_t {
  UP_BEGIN = 0x01,
  UP_DATA = 0x02,
  UP_END = 0x03,
  UP_ABORT = 0x04,
};
constexpr uint8_t UPLOAD_OPCODE_FLAG = 0x80;  // lastOpcode = 0x80 | upload opcode
constexpr uint32_t UPLOAD_PROGRESS_EVERY = 4096;

BleLink::Callbacks callbacks{};
NimBLEServer* server = nullptr;
NimBLECharacteristic* statusChar = nullptr;
NimBLECharacteristic* batteryChar = nullptr;
NimBLECharacteristic* infoChar = nullptr;
volatile bool isConnected = false;
volatile uint16_t connHandle = 0xFFFF;
uint8_t lastOpcode = 0;
uint8_t lastResult = 0;
uint8_t batteryPct = 0xFF;
bool findMeActive = false;
bool lowBattery = false;
uint32_t lastProgressNotify = 0;

uint32_t le32(const uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

void putLe32(uint8_t* p, uint32_t v) {
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

void buildStatus(uint8_t out[16]) {
  uint8_t flags = 0;
  if (Audio::isPlaying()) flags |= 0x01;
  if (ClipStore::uploading()) flags |= 0x02;
  if (lowBattery) flags |= 0x04;
  if (findMeActive) flags |= 0x08;
  if (Leds::overridden()) flags |= 0x10;
  out[0] = SAFEBAND_PROTOCOL_VERSION;
  out[1] = flags;
  out[2] = Audio::currentClip();
  out[3] = Audio::volume();
  out[4] = batteryPct;
  out[5] = lastResult;
  out[6] = lastOpcode;
  out[7] = 0;
  putLe32(out + 8, ClipStore::clipMask());
  putLe32(out + 12, ClipStore::uploadOffset());
}

void updateInfo() {
  if (!infoChar) return;
  char buf[128];
  snprintf(buf, sizeof(buf), "fw=%s;proto=%d;clips=%d;maxClip=%d;free=%lu;audio=%s", SAFEBAND_FW_VERSION,
           SAFEBAND_PROTOCOL_VERSION, AUDIO_MAX_CLIPS, AUDIO_MAX_CLIP_BYTES,
           (unsigned long)ClipStore::freeBytes(), Audio::outputName());
  infoChar->setValue(buf);
}

void finish(uint8_t opcode, ClipStore::Result r) {
  lastOpcode = opcode;
  lastResult = (uint8_t)r;
  BleLink::notifyStatus();
}

LedPattern ledFromWire(uint8_t v) {
  switch (v) {
    case 0: return LedPattern::Off;
    case 1: return LedPattern::GreenOn;
    case 2: return LedPattern::RedOn;
    case 3: return LedPattern::GreenBlinkSlow;
    case 4: return LedPattern::RedBlinkSlow;
    case 5: return LedPattern::RedBlinkFast;
    case 6: return LedPattern::BothAlternate;
    case 7: return LedPattern::BothOn;
    default: return LedPattern::Off;
  }
}

void handleCommand(const uint8_t* d, size_t n) {
  if (n == 0) return;
  using R = ClipStore::Result;
  const uint8_t op = d[0];
  switch (op) {
    case CMD_PLAY:
      if (n < 2 || d[1] >= AUDIO_MAX_CLIPS) return finish(op, R::BadRequest);
      Audio::playClip(d[1]);
      return finish(op, Audio::canPlay(d[1]) ? R::Ok : R::NotFound);
    case CMD_STOP:
      Audio::stop();
      return finish(op, R::Ok);
    case CMD_SET_VOLUME:
      if (n < 2 || d[1] > 100) return finish(op, R::BadRequest);
      Audio::setVolume(d[1]);
      return finish(op, R::Ok);
    case CMD_SET_LED:
      if (n < 2) return finish(op, R::BadRequest);
      if (d[1] == 0xFF) {
        Leds::clearOverride();
      } else {
        Leds::setOverride(ledFromWire(d[1]), n >= 3 ? d[2] * 1000u : 0);
      }
      return finish(op, R::Ok);
    case CMD_FIND_ME:
      if (callbacks.onFindMe) callbacks.onFindMe();
      return finish(op, R::Ok);
    case CMD_DELETE_CLIP: {
      if (n < 2) return finish(op, R::BadRequest);
      if (Audio::currentClip() == d[1]) Audio::stop();
      const R r = ClipStore::remove(d[1]);
      updateInfo();
      return finish(op, r);
    }
    case CMD_GET_STATUS:
      return finish(op, R::Ok);
    case CMD_TEST_BEEP:
      Audio::playBeep(Beep::Ack);
      return finish(op, R::Ok);
    default:
      return finish(op, R::BadRequest);
  }
}

void handleUpload(const uint8_t* d, size_t n) {
  if (n == 0) return;
  using R = ClipStore::Result;
  const uint8_t op = UPLOAD_OPCODE_FLAG | d[0];
  switch (d[0]) {
    case UP_BEGIN:
      if (n < 6) return finish(op, R::BadRequest);
      lastProgressNotify = 0;
      return finish(op, ClipStore::uploadBegin(d[1], le32(d + 2)));
    case UP_DATA: {
      if (n < 6) return finish(op, R::BadRequest);
      const R r = ClipStore::uploadWrite(le32(d + 1), d + 5, n - 5);
      // Notify on errors and every few KB so the app can show progress.
      if (r != R::Ok || ClipStore::uploadOffset() - lastProgressNotify >= UPLOAD_PROGRESS_EVERY) {
        lastProgressNotify = ClipStore::uploadOffset();
        finish(op, r);
      }
      return;
    }
    case UP_END: {
      if (n < 5) return finish(op, R::BadRequest);
      const uint8_t id = ClipStore::uploadId();
      if (Audio::currentClip() == id) Audio::stop();
      const R r = ClipStore::uploadFinish(le32(d + 1));
      updateInfo();
      return finish(op, r);
    }
    case UP_ABORT:
      ClipStore::uploadAbort();
      return finish(op, R::Ok);
    default:
      return finish(op, R::BadRequest);
  }
}

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* s, NimBLEConnInfo& info) override {
    connHandle = info.getConnHandle();
    isConnected = true;
    // Ask for a faster interval while connected (7.5-30 ms) for uploads,
    // with a 4 s supervision timeout so "out of range" is noticed quickly.
    s->updateConnParams(info.getConnHandle(), 6, 24, 0, 400);
    Serial.printf("[ble] connected: %s\n", info.getAddress().toString().c_str());
    if (callbacks.onConnected) callbacks.onConnected();
  }

  void onDisconnect(NimBLEServer*, NimBLEConnInfo& info, int reason) override {
    isConnected = false;
    connHandle = 0xFFFF;
    ClipStore::uploadAbort();
    Serial.printf("[ble] disconnected, reason=0x%02x\n", reason);
    if (callbacks.onDisconnected) callbacks.onDisconnected();
    // advertiseOnDisconnect is on by default, so the band is visible again.
  }

  uint32_t onPassKeyDisplay() override { return PAIRING_PASSKEY; }

  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    if (!info.isEncrypted()) {
      Serial.println("[ble] pairing failed, disconnecting");
      NimBLEDevice::getServer()->disconnect(info.getConnHandle());
      return;
    }
    Serial.printf("[ble] paired/encrypted (bonded=%d)\n", info.isBonded());
  }
};

class CommandCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    const NimBLEAttValue& v = c->getValue();
    handleCommand(v.data(), v.size());
  }
};

class UploadCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    const NimBLEAttValue& v = c->getValue();
    handleUpload(v.data(), v.size());
  }
};

String deviceName() {
  const uint64_t mac = ESP.getEfuseMac();
  char buf[24];
  snprintf(buf, sizeof(buf), SAFEBAND_NAME_PREFIX "%02X%02X", (uint8_t)(mac >> 32),
           (uint8_t)(mac >> 40));
  return String(buf);
}
}  // namespace

namespace BleLink {

void begin(const Callbacks& cb) {
  callbacks = cb;
  const String name = deviceName();
  NimBLEDevice::init(name.c_str());
  NimBLEDevice::setMTU(247);
  // Passkey pairing with bonding: the phone asks for the band's 6-digit PIN once.
  NimBLEDevice::setSecurityAuth(true /*bond*/, true /*MITM*/, true /*secure connections*/);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  NimBLEDevice::setSecurityPasskey(PAIRING_PASSKEY);

  server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  // Every characteristic that changes the band requires an authenticated
  // (PIN-paired) link, so strangers cannot talk to the child.
  constexpr uint32_t kSecureWrite =
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN;
  constexpr uint32_t kSecureRead =
      NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN;

  NimBLEService* svc = server->createService(UUID_SAFEBAND_SERVICE);
  svc->createCharacteristic(UUID_CHAR_COMMAND, kSecureWrite)->setCallbacks(new CommandCallbacks());
  statusChar = svc->createCharacteristic(UUID_CHAR_STATUS, kSecureRead | NIMBLE_PROPERTY::NOTIFY);
  svc->createCharacteristic(UUID_CHAR_UPLOAD, kSecureWrite | NIMBLE_PROPERTY::WRITE_NR)
      ->setCallbacks(new UploadCallbacks());
  infoChar = svc->createCharacteristic(UUID_CHAR_INFO, kSecureRead);
  svc->start();

  // Standard Battery Service, readable without pairing (shown by Android).
  NimBLEService* bat = server->createService("180F");
  batteryChar = bat->createCharacteristic("2A19", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  bat->start();

  updateInfo();
  notifyStatus();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);  // name goes in the scan response (128-bit UUID fills the ad)
  NimBLEAdvertisementData advData;
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  advData.setCompleteServices(NimBLEUUID(UUID_SAFEBAND_SERVICE));
  adv->setAdvertisementData(advData);
  NimBLEAdvertisementData scanData;
  scanData.setName(name.c_str());
  adv->setScanResponseData(scanData);
  adv->start();

  Serial.printf("[ble] advertising as %s\n", name.c_str());
}

bool connected() { return isConnected; }

int8_t rssi() {
  if (!isConnected) return 0;
  int8_t v = 0;
  if (ble_gap_conn_rssi(connHandle, &v) != 0) return 0;
  return v;
}

void notifyStatus() {
  if (!statusChar) return;
  uint8_t buf[16];
  buildStatus(buf);
  statusChar->setValue(buf, sizeof(buf));
  if (isConnected) statusChar->notify();
}

void setBattery(uint8_t percent) {
  const bool changed = percent != batteryPct;
  batteryPct = percent;
  if (batteryChar && percent <= 100) {
    batteryChar->setValue(&percent, 1);
    if (changed && isConnected) batteryChar->notify();
  }
  if (changed) notifyStatus();
}

void setFindMeActive(bool active) {
  if (active == findMeActive) return;
  findMeActive = active;
  notifyStatus();
}

void setLowBattery(bool low) {
  if (low == lowBattery) return;
  lowBattery = low;
  notifyStatus();
}

}  // namespace BleLink
