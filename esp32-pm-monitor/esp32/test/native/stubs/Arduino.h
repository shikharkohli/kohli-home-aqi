#pragma once
#include <stdint.h>
struct SerialStub { void printf(const char *, ...) {} };
extern SerialStub Serial;
inline uint32_t millis() { return 0; }
