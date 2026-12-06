# Persistent ESP32 failure history

Firmware stores compact diagnostic events in the existing NVS flash partition,
under its own `pm_diag` namespace. Saved events survive normal resets and power
cycles. This is an event history, not a recording of every Serial line.

## Retrieve history

After flashing this firmware, open USB serial at **115200 baud** and send a
command followed by Enter (CR, LF or CRLF):

- `diag logs`: print all saved events, oldest first. Reading does not clear them.
- `diag status` (or `diag`): current stage, time since last sensor/upload success,
  queue/drop/coalescing counters, flash status and free heap.
- `diag help`: list commands.

The last eight saved events are also printed automatically at startup, before
recording the new boot. This helps when opening a serial monitor resets a board.
There is no special hardware debugging mode and no destructive clear command.

## What is recorded

- Boot/reset reason (`esp_reset_reason()` value).
- Wi-Fi disconnect reason, successful connection and exhausted reconnect attempts.
- HTTP status/transport errors for uploads and config requests, plus recovery.
- DNS resolution failures, TCP/socket setup failures, TLS failures with the underlying client error, and HTTP initialization failures.
- PMS read failures, read recovery, sensor reset attempts and the firmware's
  existing request to restart after exhausted sensor recovery.
- A network operation still active after **120 seconds**, and its recovery.
- A sensor loop heartbeat missing for **120 seconds**, and its recovery.
- Failure to start the upload worker.

Each 64-byte record has a format version, checksum, sequence, boot identifier,
64-bit uptime, event/detail, free/minimum heap, last sample/upload ages and cached
Wi-Fi status/RSSI. Times are uptime within the identified boot, not UTC: the
firmware does not depend on NTP to collect evidence. RSSI is the last observation
before a network request, not a fresh network query by the diagnostic task.
Unknown age is `4294967295`, unknown RSSI is `-32768`, and unknown Wi-Fi state
is `255`. Upload age measures completed firmware uploads, not guaranteed backend
commit time; a backend may accept a write even when the response fails.

Stages: 0 idle; 1 Wi-Fi connect; 2 network-state snapshot/request preparation;
3 POST request; 4 POST response body; 5 POST cleanup; 6 config GET request;
7 config response body; 8 config cleanup; 9 DNS resolution; 10 combined TCP/TLS
connect; 11 plain TCP connect. `NETWORK_STALLED` includes the stage
where the operation stopped returning. `detail` is an HTTP status or a negative
HTTPClient error, except `-1000` means Wi-Fi unavailable before a request, and
`-1001` means config response JSON could not be parsed. PMS details are failure
or reset counts. Stall details are elapsed seconds. `-1002` means HTTP request
initialization failed.

`DNS_FAILED` stores the resolver result. For HTTPS, `TCP_FAILED` stores the secure
client's generic `-1` socket/setup result; it does not prove the server actively
refused a TCP connection. `TLS_FAILED` stores the negative mbedTLS error after
DNS succeeded. For plain HTTP, `TCP_FAILED` stores a best-effort errno snapshot
(which can be zero or altered by SDK cleanup). Serial output includes elapsed
connection times and the errno snapshot for HTTPS too. A hang at stage 10 still
cannot distinguish TCP connect from TLS negotiation until the call returns.

The explicit clients resolve once and preserve the hostname for TLS SNI. They
retain the old null-CA HTTPClient certificate policy; diagnostics do not change
trust settings. Event and stage IDs were appended, preserving existing 64-byte
records and their version. Transport classification targets the Arduino 2.0.17
client bundled with PlatformIO espressif32 6.12.0.

Config polling and upload responses share a decoder using plain value snapshots
of RTC state. ArduinoJson's `volatile bool` fallback previously ignored a JSON
boolean, preventing deep sleep from being enabled. A mode gate now prevents
worker requests overlapping the synchronous sleep-path upload. If a POST disables
sleep, the main loop releases that gate and resumes continuous operation.

## Bounded storage and writes

- **24 slots × 64 bytes = 1536 bytes of record payload**, plus NVS metadata and
  wear-levelling overhead. No new partition or filesystem is needed.
- The oldest slot is overwritten after the ring fills. Slots are versioned and
  checksummed; startup scans valid records rather than relying on a separate head
  pointer. Corrupt/incompatible records are skipped. Failed writes do not advance
  the in-memory sequence or erase valid history deliberately.
- Event producers enqueue without waiting for flash. A dedicated task owns NVS
  and the serial command parser; it also detects stalled uploads independently of
  the uploader. Its fixed stack is 6144 bytes; the bounded queue holds 16 records.
- Normal writes are at least **5 seconds apart**. Repeated event types are
  coalesced and saved at most once per **5 minutes per boot**. Counters in
  `diag status` report coalesced/dropped events and failed writes.
- Successful readings, ordinary successful requests, and healthy deep-sleep
  boot/connection events cause no persistent writes. Normal cold boots record
  boot/connection events. Restart loops can still produce more frequent writes;
  these limits are not a lifetime flash-endurance guarantee.
- Before an existing deliberate restart, the logger gets up to one second to save
  the restart reason, bypassing normal spacing. Before deep sleep it gets up to
  one second to flush eligible events, bypassing spacing but keeping duplicate
  suppression. These are best-effort deadlines, not an instruction to reset.

The logger **does not restart the ESP32 when an upload stalls**. Existing PMS
recovery remains unchanged. NVS/log-task initialization failure leaves sensor
operation running and prints a diagnostic warning. No passwords, API keys, SSIDs,
request bodies or server URLs are saved in the diagnostic records.

## Limits

An abrupt power loss can discard queued events; a completely locked CPU cannot
write a new log. Startup reset reasons and earlier persisted events remain useful,
but do not prove a charger fault. These records are not crash core dumps. The
feature cannot recover events that occurred before this firmware was installed.

## Verification

`pio run -d esp32` builds the cloud firmware. Storage logic can also be tested
without a device:

```sh
clang++ -std=c++11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iesp32/src esp32/test/native/test_diagnostic_ring.cpp \
  -o /tmp/test_diagnostic_ring
/tmp/test_diagnostic_ring
```

Native tests cover wraparound/oldest eviction, reboot scans, corrupted and failed
writes, format validation, rate limiting, long uptime and independent stall
transitions. On-device validation after flashing should confirm `diag logs`
survives a reset and that live sampling/uploads remain healthy. Actual interrupted
flash writes and hardware freezes are not simulated by the native tests.

Additional native regressions (run from the repository app directory):

```sh
clang++ -std=c++11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iesp32/test/native/stubs -Iesp32/src -Iesp32/.pio/libdeps/esp32dev/ArduinoJson/src \
  esp32/test/native/test_runtime_config.cpp -o /tmp/test_runtime_config
/tmp/test_runtime_config
clang++ -std=c++11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iesp32/test/native/stubs -Iesp32/src \
  esp32/test/native/test_transport_diagnostics.cpp -o /tmp/test_transport_diagnostics
/tmp/test_transport_diagnostics
```

Transport mocks validate error classification, SNI retention and successful request
handoff; they do not simulate real DNS servers, TLS handshakes or socket failures.
