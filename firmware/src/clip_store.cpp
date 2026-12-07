#include "clip_store.h"

#include <Arduino.h>
#include <LittleFS.h>

#include "config.h"

namespace {
constexpr const char* kTmpPath = "/clips/upload.part";

File uploadFile;
bool uploadActive = false;
uint8_t upId = 0;
uint32_t upSize = 0;
uint32_t upOffset = 0;
uint32_t upCrc = 0;
uint32_t cachedMask = 0;

// Standard CRC-32 (IEEE 802.3), same as java.util.zip.CRC32.
uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  crc = ~crc;
  while (len--) {
    crc ^= *data++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

void refreshMask() {
  uint32_t m = 0;
  char path[24];
  for (uint8_t i = 0; i < AUDIO_MAX_CLIPS; i++) {
    ClipStore::clipPath(i, path, sizeof(path));
    if (LittleFS.exists(path)) m |= (1u << i);
  }
  cachedMask = m;
}

bool looksLikeWav(const char* path) {
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  uint8_t h[12];
  const bool ok = f.read(h, sizeof(h)) == sizeof(h) && memcmp(h, "RIFF", 4) == 0 &&
                  memcmp(h + 8, "WAVE", 4) == 0;
  f.close();
  return ok;
}
}  // namespace

namespace ClipStore {

bool begin() {
  if (!LittleFS.begin(true /* format if mount fails */)) {
    Serial.println("[clips] LittleFS mount failed");
    return false;
  }
  if (!LittleFS.exists("/clips")) LittleFS.mkdir("/clips");
  if (LittleFS.exists(kTmpPath)) LittleFS.remove(kTmpPath);
  refreshMask();
  Serial.printf("[clips] stored mask=0x%08lx free=%lu bytes\n", (unsigned long)cachedMask,
                (unsigned long)freeBytes());
  return true;
}

void clipPath(uint8_t id, char* out, size_t outLen) {
  snprintf(out, outLen, "/clips/%u.wav", (unsigned)id);
}

bool exists(uint8_t id) { return id < AUDIO_MAX_CLIPS && (cachedMask & (1u << id)); }

uint32_t clipMask() { return cachedMask; }

Result remove(uint8_t id) {
  if (id >= AUDIO_MAX_CLIPS) return Result::BadRequest;
  char path[24];
  clipPath(id, path, sizeof(path));
  if (!LittleFS.exists(path)) return Result::NotFound;
  const bool ok = LittleFS.remove(path);
  refreshMask();
  return ok ? Result::Ok : Result::IoError;
}

Result uploadBegin(uint8_t id, uint32_t size) {
  if (id >= AUDIO_MAX_CLIPS || size < 44) return Result::BadRequest;
  if (size > AUDIO_MAX_CLIP_BYTES) return Result::TooLarge;
  uploadAbort();
  // Room for the new file, counting the old clip that it replaces.
  char path[24];
  clipPath(id, path, sizeof(path));
  uint32_t reclaim = 0;
  if (LittleFS.exists(path)) {
    File old = LittleFS.open(path, "r");
    reclaim = old.size();
    old.close();
  }
  if (size + 8192 > freeBytes() + reclaim) return Result::NoSpace;

  uploadFile = LittleFS.open(kTmpPath, "w");
  if (!uploadFile) return Result::IoError;
  uploadActive = true;
  upId = id;
  upSize = size;
  upOffset = 0;
  upCrc = 0;
  return Result::Ok;
}

Result uploadWrite(uint32_t offset, const uint8_t* data, size_t len) {
  if (!uploadActive) return Result::BadRequest;
  if (offset != upOffset) return Result::BadOffset;
  if (upOffset + len > upSize) return Result::TooLarge;
  if (uploadFile.write(data, len) != len) {
    uploadAbort();
    return Result::IoError;
  }
  upCrc = crc32Update(upCrc, data, len);
  upOffset += len;
  return Result::Ok;
}

Result uploadFinish(uint32_t crc32) {
  if (!uploadActive) return Result::BadRequest;
  uploadFile.close();
  uploadActive = false;
  if (upOffset != upSize) {
    LittleFS.remove(kTmpPath);
    return Result::BadOffset;
  }
  if (crc32 != upCrc) {
    LittleFS.remove(kTmpPath);
    return Result::BadChecksum;
  }
  if (!looksLikeWav(kTmpPath)) {
    LittleFS.remove(kTmpPath);
    return Result::BadFormat;
  }
  char path[24];
  clipPath(upId, path, sizeof(path));
  if (LittleFS.exists(path)) LittleFS.remove(path);
  const bool ok = LittleFS.rename(kTmpPath, path);
  refreshMask();
  return ok ? Result::Ok : Result::IoError;
}

void uploadAbort() {
  if (uploadActive) {
    uploadFile.close();
    uploadActive = false;
  }
  if (LittleFS.exists(kTmpPath)) LittleFS.remove(kTmpPath);
}

bool uploading() { return uploadActive; }
uint8_t uploadId() { return upId; }
uint32_t uploadOffset() { return upOffset; }

uint32_t freeBytes() { return LittleFS.totalBytes() - LittleFS.usedBytes(); }

}  // namespace ClipStore
