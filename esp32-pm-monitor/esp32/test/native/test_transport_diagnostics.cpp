#include "transport_diagnostics.h"
#include <cassert>
#include <vector>
#include <cstdio>
namespace fake {
int dnsResult = 1, dnsCalls = 0, tcpResult = 1, tlsResult = 1, tlsError = 0;
std::string hostname;
}
WifiStub WiFi;
SerialStub Serial;
std::vector<std::pair<pm_diag::Event, int32_t>> events;
pm_diag::Stage stage;
namespace pm_diag {
void note(Event event, int32_t detail) { events.emplace_back(event, detail); }
void operationStage(Stage next) { stage = next; }
}
void reset() { events.clear(); fake::dnsCalls = 0; fake::dnsResult = fake::tcpResult = fake::tlsResult = 1; fake::tlsError = 0; fake::hostname.clear(); }
int main() {
    static_assert(int(pm_diag::Event::WorkerFailed) == 16, "Existing flash event IDs must stay stable");
    static_assert(int(pm_diag::Stage::ConfigClose) == 8, "Existing flash stage IDs must stay stable");
    pm_transport::SecureClient secure(pm_diag::Stage::PostRequest);
    assert(secure.insecure); // Preserve the pre-existing null-CA HTTPClient policy.
    fake::dnsResult = 0;
    assert(!secure.connect("example.test", 443, 10000));
    assert(events.back().first == pm_diag::Event::DnsFailed && fake::hostname.empty());
    reset(); fake::tlsResult = 0; fake::tlsError = -1;
    assert(!secure.connect("example.test", 443, 10000));
    assert(events.back().first == pm_diag::Event::TcpFailed);
    reset(); fake::tlsResult = 0; fake::tlsError = -0x6800;
    assert(!secure.connect("example.test", 443, 10000));
    assert(events.back().first == pm_diag::Event::TlsFailed && events.back().second == -0x6800);
    reset();
    assert(secure.connect("example.test", 443, 10000));
    assert(fake::dnsCalls == 1 && fake::hostname == "example.test");
    assert(stage == pm_diag::Stage::PostRequest && events.empty());
    reset();
    pm_transport::PlainClient plain(pm_diag::Stage::ConfigRequest);
    fake::tcpResult = 0;
    assert(!plain.connect("example.test", 80, 10000));
    assert(events.back().first == pm_diag::Event::TcpFailed);
    reset();
    assert(plain.connect("example.test", 80));
    assert(stage == pm_diag::Stage::ConfigRequest && events.empty());
    puts("PASS: DNS/socket/TLS classification, successful transport, SNI hostname, resolver count, legacy record IDs");
}
