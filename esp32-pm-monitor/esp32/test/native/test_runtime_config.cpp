#include "runtime_config_apply.h"
SerialStub Serial;
#include <cassert>
#include <cstdio>
using namespace pm_runtime;
Config decode(const char *json, uint32_t interval, bool sleep) {
    ArduinoJson::JsonDocument doc;
    assert(!ArduinoJson::deserializeJson(doc, json));
    return decodeConfig(doc.as<ArduinoJson::JsonVariantConst>(), interval, sleep);
}
int main() {
    volatile bool rtcSleep = false;
    volatile uint32_t rtcInterval = 300;
    auto next = decode("{\"interval_sec\":900,\"deep_sleep_enabled\":true}", rtcInterval, rtcSleep);
    assert(next.deepSleep && next.intervalSec == 900);
    ArduinoJson::JsonDocument liveResponse;
    liveResponse["interval_sec"] = 900;
    liveResponse["deep_sleep_enabled"] = true;
    applyRemoteConfig(liveResponse.as<ArduinoJson::JsonVariantConst>(), rtcInterval, rtcSleep);
    assert(rtcSleep && rtcInterval == 900);
    rtcInterval = 300;
    rtcSleep = true;
    next = decode("{\"interval_sec\":30,\"deep_sleep_enabled\":false}", rtcInterval, rtcSleep);
    assert(!next.deepSleep && next.intervalSec == 30);
    assert(decode("{}", 900, true).deepSleep);
    assert(!decode("{}", 900, false).deepSleep);
    assert(decode("{\"deep_sleep_enabled\":null}", 900, true).deepSleep);
    assert(!decode("{\"deep_sleep_enabled\":\"true\"}", 300, false).deepSleep);
    assert(decode("{\"interval_sec\":1}", 900, true).intervalSec == 900);
    NetworkModeGate gate;
    assert(gate.workerBegin(false));
    assert(!gate.sleepBegin()); // Mode change must wait for the current request to finish.
    gate.workerEnd();
    assert(!gate.workerBegin(true));
    assert(gate.sleepBegin());
    assert(!gate.workerBegin(false)); // A POST disabling sleep must not restart worker mid-POST.
    gate.sleepEnd();
    assert(gate.workerBegin(false));
    gate.workerEnd();
    NetworkModeGate coldWake;
    assert(coldWake.sleepBegin() && !coldWake.workerBegin(true));
    puts("PASS: volatile RTC config, enable/disable/missing fields, interval guard, exclusive mode handoff");
}
