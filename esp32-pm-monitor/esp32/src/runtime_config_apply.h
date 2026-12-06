#pragma once
#include <Arduino.h>
#include "runtime_config.h"

namespace pm_runtime {
inline void applyRemoteConfig(JsonVariantConst response, volatile uint32_t &interval, volatile bool &sleep) {
    const auto next = pm_runtime::decodeConfig(response, uint32_t(interval), bool(sleep));
    if (next.intervalSec != interval) {
        Serial.printf("[Config] interval %u → %u s\n", interval, next.intervalSec);
        interval = next.intervalSec;
    }
    if (next.deepSleep != sleep) {
        Serial.printf("[Config] deep_sleep %s → %s\n", sleep ? "on" : "off", next.deepSleep ? "on" : "off");
        sleep = next.deepSleep;
    }
}

} // namespace pm_runtime
