#pragma once
#include <ArduinoJson.h>
#include <stdint.h>
namespace pm_runtime {
struct Config { uint32_t intervalSec; bool deepSleep; };
// Pass current values by value: ArduinoJson's bool converter does not accept
// volatile bool. Both GET and piggyback POST responses use this decoder.
inline Config decodeConfig(ArduinoJson::JsonVariantConst response,
                           uint32_t interval, bool deepSleep) {
    Config next{interval, deepSleep};
    const uint32_t candidate = response["interval_sec"] | interval;
    if (candidate >= 10) next.intervalSec = candidate;
    next.deepSleep = response["deep_sleep_enabled"] | deepSleep;
    return next;
}
// Call under the firmware's mode mutex. Once the sleep path claims ownership,
// the worker stays idle until deep sleep resets this ordinary RAM state.
class NetworkModeGate {
public:
    bool workerBegin(bool sleepEnabled) {
        if (sleepEnabled || sleepClaimed_ || workerBusy_) return false;
        workerBusy_ = true; return true;
    }
    void workerEnd() { workerBusy_ = false; }
    void sleepEnd() { sleepClaimed_ = false; }
    bool sleepBegin() {
        if (workerBusy_ || sleepClaimed_) return false;
        sleepClaimed_ = true; return true;
    }
private:
    bool workerBusy_ = false, sleepClaimed_ = false;
};
} // namespace pm_runtime
