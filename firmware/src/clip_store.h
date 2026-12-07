// Storage of voice clips on the LittleFS partition: /clips/<id>.wav
// and the chunked upload used by the parent's app to send new recordings.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace ClipStore {
enum class Result : uint8_t {
  Ok = 0,
  BadRequest = 1,
  TooLarge = 2,
  NoSpace = 3,
  BadOffset = 4,
  BadChecksum = 5,
  BadFormat = 6,
  IoError = 7,
  NotFound = 8,
  Busy = 9,
};

bool begin();
void clipPath(uint8_t id, char* out, size_t outLen);
bool exists(uint8_t id);
uint32_t clipMask();  // bit n set when clip n is stored
Result remove(uint8_t id);

// Upload: begin -> write (sequential offsets) -> finish. abort() discards it.
Result uploadBegin(uint8_t id, uint32_t size);
Result uploadWrite(uint32_t offset, const uint8_t* data, size_t len);
Result uploadFinish(uint32_t crc32);
void uploadAbort();
bool uploading();
uint8_t uploadId();
uint32_t uploadOffset();

uint32_t freeBytes();
}  // namespace ClipStore
