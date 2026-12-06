#pragma once
// Uses the ESP32 Arduino 2.x client interfaces supplied by this project.
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <errno.h>
#include "diagnostics.h"

namespace pm_transport {
inline bool resolve(const char *host, IPAddress &address) {
    pm_diag::operationStage(pm_diag::Stage::Dns);
    const uint32_t started = millis();
    const int result = WiFi.hostByName(host, address);
    if (result == 1) return true;
    pm_diag::note(pm_diag::Event::DnsFailed, result);
    Serial.printf("[Transport] DNS failed result=%d elapsed_ms=%lu\n", result, (unsigned long)(millis() - started));
    return false;
}
class SecureClient : public WiFiClientSecure {
public:
    explicit SecureClient(pm_diag::Stage request) : request_(request) {
        // Preserve HTTPClient.begin(String)'s existing null-CA TLS policy.
        // Do not silently change certificate handling as part of diagnostics.
        setInsecure();
    }
    int connect(const char *host, uint16_t port) override { return connect(host, port, 10000); }
    int connect(const char *host, uint16_t port, int32_t timeout) override {
        IPAddress address;
        if (!resolve(host, address)) return 0;
        pm_diag::operationStage(pm_diag::Stage::SecureConnect);
        _timeout = timeout;
        errno = 0;
        const uint32_t started = millis();
        // Resolve once, while retaining the hostname for TLS SNI. Using only the
        // IP overload without host would change which certificate/server is used.
        const int result = WiFiClientSecure::connect(address, port, host, _CA_cert, _cert, _private_key);
        if (!result) {
            const int socketErrno = errno; // Best-effort snapshot; SDK cleanup can alter errno.
            const auto event = _lastError < -1 ? pm_diag::Event::TlsFailed : pm_diag::Event::TcpFailed;
            pm_diag::note(event, _lastError);
            Serial.printf("[Transport] %s failed client_error=%d errno_snapshot=%d elapsed_ms=%lu\n",
                event == pm_diag::Event::TlsFailed ? "TLS" : "TCP/socket setup", _lastError, socketErrno,
                (unsigned long)(millis() - started));
            return 0;
        }
        pm_diag::operationStage(request_);
        return result;
    }
private:
    pm_diag::Stage request_;
};
class PlainClient : public WiFiClient {
public:
    explicit PlainClient(pm_diag::Stage request) : request_(request) {}
    int connect(const char *host, uint16_t port) override { return connect(host, port, 10000); }
    int connect(const char *host, uint16_t port, int32_t timeout) override {
        IPAddress address;
        if (!resolve(host, address)) return 0;
        pm_diag::operationStage(pm_diag::Stage::TcpConnect);
        errno = 0;
        const uint32_t started = millis();
        const int result = WiFiClient::connect(address, port, timeout);
        if (!result) {
            const int socketErrno = errno;
            pm_diag::note(pm_diag::Event::TcpFailed, socketErrno);
            Serial.printf("[Transport] TCP failed errno_snapshot=%d elapsed_ms=%lu\n", socketErrno,
                          (unsigned long)(millis() - started));
            return 0;
        }
        pm_diag::operationStage(request_);
        return result;
    }
private:
    pm_diag::Stage request_;
};
} // namespace pm_transport
