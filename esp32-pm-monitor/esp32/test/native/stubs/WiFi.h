#pragma once
#include "Arduino.h"
#include <stdint.h>
#include <string>
namespace fake {
extern int dnsResult, dnsCalls, tcpResult, tlsResult, tlsError;
extern std::string hostname;
}
struct IPAddress {};
struct WifiStub {
    int hostByName(const char *, IPAddress &) { ++fake::dnsCalls; return fake::dnsResult; }
};
extern WifiStub WiFi;
class WiFiClient {
public:
    virtual ~WiFiClient() = default;
    virtual int connect(const char *, uint16_t) { return 0; }
    virtual int connect(const char *, uint16_t, int32_t) { return 0; }
    virtual int connect(IPAddress, uint16_t, int32_t) { return fake::tcpResult; }
};
