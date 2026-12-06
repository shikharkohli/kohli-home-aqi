#pragma once
#include "WiFi.h"
class WiFiClientSecure : public WiFiClient {
protected:
    int _timeout = 0, _lastError = 0;
    const char *_CA_cert = nullptr, *_cert = nullptr, *_private_key = nullptr;
public:
    using WiFiClient::connect;
    bool insecure = false;
    void setInsecure() { insecure = true; }
    int connect(IPAddress, uint16_t, const char *host, const char *, const char *, const char *) {
        fake::hostname = host; _lastError = fake::tlsError; return fake::tlsResult;
    }
};
