#include "battery.h"

#include <Arduino.h>

#include "config.h"

namespace Battery {

void begin() {
#if PIN_BATTERY_ADC >= 0
  analogSetPinAttenuation(PIN_BATTERY_ADC, ADC_11db);
#endif
}

uint16_t millivolts() {
#if PIN_BATTERY_ADC >= 0
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(PIN_BATTERY_ADC);
  return (uint16_t)((sum / 8) * BATTERY_DIVIDER);
#else
  return 0;
#endif
}

uint8_t percent() {
#if PIN_BATTERY_ADC >= 0
  const int32_t mv = millivolts();
  if (mv <= BATTERY_EMPTY_MV) return 0;
  if (mv >= BATTERY_FULL_MV) return 100;
  return (uint8_t)((mv - BATTERY_EMPTY_MV) * 100 / (BATTERY_FULL_MV - BATTERY_EMPTY_MV));
#else
  return 0xFF;
#endif
}

}  // namespace Battery
