// LiPo battery level from a voltage divider on an ADC pin.
#pragma once

#include <stdint.h>

namespace Battery {
void begin();
// 0-100, or 0xFF when no battery pin is configured.
uint8_t percent();
uint16_t millivolts();
}  // namespace Battery
