#pragma once
#include "diagnostic_ring.h"
namespace pm_diag {
void begin();
void note(Event event, int32_t detail = 0);
void network(uint8_t status, int16_t rssi = INT16_MIN);
void operationBegin(Stage stage);
void operationStage(Stage stage);
void operationEnd();
void postSucceeded();
void sampleSucceeded();
void loopReady();
void loopHeartbeat();
void beforeRestart(int32_t reason);
void beforeSleep();
} // namespace pm_diag
