/*
 * ESP32 + PMS5003 / PMS7003 Air Quality Monitor
 *
 * Reads all PM / particle-count values from a Plantower PMS5003 or PMS7003
 * sensor.  Supports two modes set via config.h:
 *
 *   STANDALONE_MODE 1 — prints readings to USB serial only (no WiFi/cloud).
 *                       Use `pio device monitor` to view values on your laptop.
 *
 *   STANDALONE_MODE 0 — POSTs readings to the configured backend at the
 *                       interval set from the web dashboard.
 *
 * Both sensors use the same 32-byte UART frame at 9600 baud.
 * Only difference: PMS5003 bytes 26-27 (>10 µm count) are reserved/0.
 * Set SENSOR_MODEL in config.h to 5003 or 7003 accordingly.
 *
 * ── Wiring: PMS5003 (10-pin 1.27 mm JST) → ESP32 ──────────────────────────
 *   Pin 1  VCC   → 5 V
 *   Pin 2  VCC   → 5 V
 *   Pin 3  GND   → GND
 *   Pin 4  GND   → GND
 *   Pin 5  RESET → 3.3 V  (active-low; tie HIGH = no reset)
 *   Pin 6  NC    → —
 *   Pin 7  RXD   → GPIO 17  (PMS_TX_PIN — ESP32 transmits to sensor)
 *   Pin 8  NC    → —
 *   Pin 9  TXD   → GPIO 16  (PMS_RX_PIN — ESP32 receives from sensor)
 *   Pin 10 SET   → 3.3 V  (active-high; tie HIGH = continuous active mode)
 *
 * ── Wiring: PMS7003 (8-pin 1.25 mm JST) → ESP32 ───────────────────────────
 *   VCC → 5 V       GND → GND
 *   TX  → GPIO 16 (PMS_RX_PIN)    RX → GPIO 17 (PMS_TX_PIN)
 *   SET → 3.3 V (active mode)     RST → 3.3 V (no reset)
 *
 * ── Before compiling ────────────────────────────────────────────────────────
 *   cp config.h.example config.h   then edit config.h with your settings.
 *
 * ── Libraries (PlatformIO installs automatically via platformio.ini) ────────
 *   ArduinoJson >= 7.0  (Benoit Blanchon)
 *   WiFi / HTTPClient   bundled with ESP32 Arduino core
 */

#include <Arduino.h>
#include <esp_system.h>
#include "diagnostics.h"

// config.h holds your WiFi/server credentials and personal settings.
// For standalone serial testing it is NOT required — safe defaults below
// will be used automatically.
// For cloud mode: cp config.h.example config.h  then fill in your values.
#if __has_include("config.h")
  #include "config.h"
#endif

// ── Default values (overridden by config.h when it exists) ─────────────────
// STANDALONE_MODE 1: print readings to USB serial, no WiFi required.
// STANDALONE_MODE 0: post readings to backend over WiFi.
#ifndef STANDALONE_MODE
  #define STANDALONE_MODE       1
#endif
#ifndef SENSOR_MODEL
  #define SENSOR_MODEL          5003
#endif
#ifndef PMS_RX_PIN
  #define PMS_RX_PIN            16
#endif
#ifndef PMS_TX_PIN
  #define PMS_TX_PIN            17
#endif
// PMS RST is active-low. Set this to a spare output GPIO when it is wired,
// or leave it at -1 to retain UART-only recovery.
#ifndef PMS_RESET_PIN
  #define PMS_RESET_PIN         -1
#endif
#ifndef DEFAULT_INTERVAL_SEC
  #define DEFAULT_INTERVAL_SEC  60
#endif
// Cloud-only settings — only used when STANDALONE_MODE = 0
#ifndef WIFI_SSID
  #define WIFI_SSID             ""
#endif
#ifndef WIFI_PASSWORD
  #define WIFI_PASSWORD         ""
#endif
#ifndef SERVER_URL
  #define SERVER_URL            "http://localhost:8000"
#endif
#ifndef API_KEY
  #define API_KEY               ""
#endif

// WiFi / HTTP / JSON are only compiled in cloud mode
#if !STANDALONE_MODE
  #include <WiFi.h>
  #include <HTTPClient.h>
  #include <ArduinoJson.h>   // v7 API: JsonDocument (no size template)
  #include <freertos/queue.h>
  #include "runtime_config_apply.h"
  #include "transport_diagnostics.h"
#endif

// ─── Protocol ────────────────────────────────────────────────────────────────
static constexpr uint8_t  PMS_START1    = 0x42;
static constexpr uint8_t  PMS_START2    = 0x4D;
static constexpr uint8_t  PMS_FRAME_LEN = 32;

// ─── Sensor capability ───────────────────────────────────────────────────────
// PMS5003 bytes 26-27 are reserved (>10 µm not populated).
// PMS7003 bytes 26-27 carry a valid >10 µm count.
#if SENSOR_MODEL == 7003
  static constexpr bool HAS_CNT_10UM = true;
#else
  static constexpr bool HAS_CNT_10UM = false;
#endif

// PMS5003/7003 fan needs ~30 s after power-on to reach stable airflow.
static constexpr uint32_t SENSOR_WARMUP_MS        = 30000UL;
static constexpr uint32_t CONFIG_POLL_INTERVAL_MS = 60000UL;
// A router reboot can leave the ESP32 associated state stale. Try a normal
// reconnect first, then explicitly rejoin the configured network.
static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000UL;
static constexpr uint8_t  WIFI_CONNECT_ATTEMPTS   = 3;
// HTTPClient is synchronous.  Its timeout does not cover every Wi-Fi/TLS
// failure path, so uploads run in a worker task rather than in loop().
static constexpr uint16_t HTTP_CONNECT_TIMEOUT_MS  = 10000;
static constexpr uint16_t HTTP_RESPONSE_TIMEOUT_MS = 15000;
// Keep only the most recent unsent reading.  A disconnected network must not
// grow memory use or prevent the sensor loop from taking new samples.
static constexpr uint8_t  UPLOAD_QUEUE_LENGTH = 1;
static constexpr uint16_t UPLOAD_TASK_STACK_WORDS = 6144;
// Recover the sensor itself after a few consecutive bad reads.
static constexpr uint8_t  MAX_CONSECUTIVE_PMS_FAILURES = 3;
static constexpr uint8_t  MAX_PMS_RESET_ATTEMPTS = 3;
static constexpr uint16_t PMS_RESET_PULSE_MS = 200;
// Never spend unbounded time emptying a noisy/stuck UART buffer. The parser
// below can resynchronize on the next 0x42 0x4D frame header.
static constexpr uint16_t PMS_DRAIN_MAX_BYTES = 256;
static constexpr uint16_t PMS_DRAIN_MAX_MS = 25;

// ─── Runtime state ───────────────────────────────────────────────────────────
#if !STANDALONE_MODE
#include <esp_sleep.h>

// RTC slow RAM: survives deep sleep, cleared on power-cycle/hard reset
RTC_DATA_ATTR static volatile uint32_t g_intervalSec      = DEFAULT_INTERVAL_SEC;
RTC_DATA_ATTR static volatile bool     g_deepSleepEnabled = false;
RTC_DATA_ATTR static bool     g_rtcValid         = false;
#else
static uint32_t g_intervalSec = DEFAULT_INTERVAL_SEC;
#endif

static uint32_t g_lastSampleMs = 0;
static uint8_t  g_consecutivePmsFailures = 0;
static uint8_t  g_pmsResetAttempts = 0;
#if !STANDALONE_MODE
static uint32_t g_lastConfigMs = 0;
static uint8_t  g_consecutivePostFailures = 0;
static QueueHandle_t g_uploadQueue = nullptr;
static volatile bool g_configRefreshRequested = false;
#endif

// ─── Parsed sensor data ───────────────────────────────────────────────────────
struct PmsData {
    uint16_t pm1_0_std, pm2_5_std, pm10_std;  // µg/m³ — CF=1 (standard)
    uint16_t pm1_0_atm, pm2_5_atm, pm10_atm;  // µg/m³ — atmospheric
    uint16_t cnt_0_3um, cnt_0_5um, cnt_1_0um; // particle counts / 0.1 L
    uint16_t cnt_2_5um, cnt_5_0um, cnt_10um;
};

// Empty any stale data without allowing a faulty UART to trap the loop forever.
static void drainPmsInput() {
    uint16_t drained = 0;
    uint32_t deadline = millis() + PMS_DRAIN_MAX_MS;
    while (Serial2.available() && drained < PMS_DRAIN_MAX_BYTES &&
           (int32_t)(deadline - millis()) > 0) {
        Serial2.read();
        ++drained;
    }
    if (drained == PMS_DRAIN_MAX_BYTES) {
        Serial.printf("[PMS] Input drain capped after %u bytes\n", drained);
    }
}

// ─── Frame reader ─────────────────────────────────────────────────────────────
// Blocks until a valid checksummed 32-byte frame arrives, or timeoutMs expires.
bool readPmsFrame(PmsData &out, uint32_t timeoutMs = 6000) {
    uint8_t  buf[PMS_FRAME_LEN];
    uint32_t deadline = millis() + timeoutMs;

    while ((int32_t)(deadline - millis()) > 0) {

        // Sync: wait for start byte 1 (0x42)
        if (!Serial2.available()) { delay(2); continue; }
        if (Serial2.read() != PMS_START1) continue;

        // Confirm start byte 2 (0x4D) — allow 100 ms
        uint32_t t2 = millis() + 100;
        while (!Serial2.available() && (int32_t)(t2 - millis()) > 0) delay(1);
        if (!Serial2.available() || Serial2.read() != PMS_START2) continue;

        buf[0] = PMS_START1;
        buf[1] = PMS_START2;

        // Read remaining 30 bytes — allow 250 ms (well above 30 bytes × 1 ms/byte at 9600)
        uint8_t  got   = 2;
        uint32_t tRest = millis() + 250;
        while (got < PMS_FRAME_LEN && (int32_t)(tRest - millis()) > 0) {
            if (Serial2.available()) buf[got++] = (uint8_t)Serial2.read();
        }
        if (got < PMS_FRAME_LEN) {
            Serial.println("[PMS] Incomplete frame — retrying");
            continue;
        }

        // Checksum: sum of bytes 0..29 must equal bytes 30-31
        uint16_t sum  = 0;
        for (uint8_t i = 0; i < 30; i++) sum += buf[i];
        uint16_t rxCk = ((uint16_t)buf[30] << 8) | buf[31];
        if (sum != rxCk) {
            Serial.printf("[PMS] Checksum FAIL  calc=0x%04X  rx=0x%04X\n", sum, rxCk);
            continue;
        }

        // Parse: big-endian 16-bit words, data starts at byte 4
        auto w = [&](uint8_t i) -> uint16_t {
            return ((uint16_t)buf[4 + i * 2] << 8) | buf[5 + i * 2];
        };

        out.pm1_0_std = w(0);  out.pm2_5_std = w(1);  out.pm10_std  = w(2);
        out.pm1_0_atm = w(3);  out.pm2_5_atm = w(4);  out.pm10_atm  = w(5);
        out.cnt_0_3um = w(6);  out.cnt_0_5um = w(7);  out.cnt_1_0um = w(8);
        out.cnt_2_5um = w(9);  out.cnt_5_0um = w(10);
        out.cnt_10um  = HAS_CNT_10UM ? w(11) : 0;

        return true;
    }

    Serial.println("[PMS] Frame timeout");
    return false;
}

// ─── SET pin control (no-op if PMS_SET_PIN not defined or -1) ────────────────
#if defined(PMS_SET_PIN) && PMS_SET_PIN >= 0
  static void sensorOn()  { digitalWrite(PMS_SET_PIN, HIGH); }
  static void sensorOff() { digitalWrite(PMS_SET_PIN, LOW);  }
  static void initSetPin() {
    pinMode(PMS_SET_PIN, OUTPUT);
    sensorOn();
  }
#else
  static void sensorOn()  {}
  static void sensorOff() {}
  static void initSetPin() {}
#endif

// ─── RST pin control (active-low; falls back to UART reinitialization) ──────
#if defined(PMS_RESET_PIN) && PMS_RESET_PIN >= 0
  static void initResetPin() {
    pinMode(PMS_RESET_PIN, OUTPUT);
    digitalWrite(PMS_RESET_PIN, HIGH);  // normal running state
  }
  static void resetPmsSensor() {
    Serial.println("[Recovery] Resetting PMS sensor through RST pin");
    Serial2.end();
    digitalWrite(PMS_RESET_PIN, LOW);
    delay(PMS_RESET_PULSE_MS);
    digitalWrite(PMS_RESET_PIN, HIGH);
    Serial.printf("[PMS] Warming up after reset (%lu s)", SENSOR_WARMUP_MS / 1000);
    for (uint32_t i = 0; i < SENSOR_WARMUP_MS; i += 2000) {
      delay(2000);
      Serial.print('.');
    }
    Serial.println(" ready");
    Serial2.begin(9600, SERIAL_8N1, PMS_RX_PIN, PMS_TX_PIN);
  }
#else
  static void initResetPin() {}
  static void resetPmsSensor() {
    Serial.println("[Recovery] Reinitializing PMS UART (no RST pin configured)");
    Serial2.end();
    delay(100);
    Serial2.begin(9600, SERIAL_8N1, PMS_RX_PIN, PMS_TX_PIN);
  }
#endif

static void recordPmsFrameResult(bool success) {
    if (success) {
        pm_diag::sampleSucceeded();
        if (g_consecutivePmsFailures || g_pmsResetAttempts) pm_diag::note(pm_diag::Event::PmsRecovered);
        g_consecutivePmsFailures = 0;
        g_pmsResetAttempts = 0;
        return;
    }

    ++g_consecutivePmsFailures;
    pm_diag::note(pm_diag::Event::PmsFailed, g_consecutivePmsFailures);
    Serial.printf("[Recovery] consecutive PMS frame failures: %u/%u\n",
                  g_consecutivePmsFailures, MAX_CONSECUTIVE_PMS_FAILURES);
    if (g_consecutivePmsFailures < MAX_CONSECUTIVE_PMS_FAILURES) return;

    g_consecutivePmsFailures = 0;
    ++g_pmsResetAttempts;
    pm_diag::note(pm_diag::Event::PmsReset, g_pmsResetAttempts);
    resetPmsSensor();
    if (g_pmsResetAttempts >= MAX_PMS_RESET_ATTEMPTS) {
        Serial.println("[Recovery] PMS resets exhausted — restarting ESP32");
        Serial.flush();
        delay(100);
        pm_diag::beforeRestart(g_pmsResetAttempts);
        ESP.restart();
    }
}

// ─── WiFi / HTTP — compiled out when STANDALONE_MODE = 1 ─────────────────────
#if !STANDALONE_MODE

bool wifiConnect() {
    if (WiFi.status() == WL_CONNECTED) return true;

    Serial.printf("[WiFi] Reconnecting to \"%s\"", WIFI_SSID);
    for (uint8_t attempt = 1; attempt <= WIFI_CONNECT_ATTEMPTS; ++attempt) {
        if (attempt == 1) {
            // Use the credentials already held by the STA driver when possible.
            WiFi.reconnect();
        } else {
            // Keep the radio enabled and retained credentials intact; turning it
            // off during every retry made recovery after router restarts fragile.
            WiFi.disconnect(false, false);
            delay(250);
            WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        }

        uint32_t deadline = millis() + WIFI_CONNECT_TIMEOUT_MS;
        while (WiFi.status() != WL_CONNECTED &&
               (int32_t)(deadline - millis()) > 0) {
            delay(500);
            Serial.print('.');
        }
        if (WiFi.status() == WL_CONNECTED) {
            Serial.printf("\n[WiFi] Connected  IP=%s\n", WiFi.localIP().toString().c_str());
            return true;
        }
        Serial.printf(" [attempt %u/%u failed]", attempt, WIFI_CONNECT_ATTEMPTS);
    }

    Serial.println("\n[WiFi] Reconnect failed — will retry on the next sample");
    pm_diag::note(pm_diag::Event::WifiFailed, WIFI_CONNECT_ATTEMPTS);
    return false;
}


bool postData(const PmsData &d) {
    pm_diag::operationBegin(pm_diag::Stage::Wifi);
    if (!wifiConnect()) {
        pm_diag::note(pm_diag::Event::PostFailed, -1000); // Wi-Fi unavailable; no POST attempted.
        pm_diag::operationEnd();
        return false;
    }
    pm_diag::operationStage(pm_diag::Stage::NetworkState);
    pm_diag::network(uint8_t(WiFi.status()), int16_t(WiFi.RSSI()));

    // ArduinoJson v7: JsonDocument (replaces StaticJsonDocument / DynamicJsonDocument)
    JsonDocument doc;
    doc["pm1_0_std"] = d.pm1_0_std;
    doc["pm2_5_std"] = d.pm2_5_std;
    doc["pm10_std"]  = d.pm10_std;
    doc["pm1_0_atm"] = d.pm1_0_atm;
    doc["pm2_5_atm"] = d.pm2_5_atm;
    doc["pm10_atm"]  = d.pm10_atm;
    doc["cnt_0_3um"] = d.cnt_0_3um;
    doc["cnt_0_5um"] = d.cnt_0_5um;
    doc["cnt_1_0um"] = d.cnt_1_0um;
    doc["cnt_2_5um"] = d.cnt_2_5um;
    doc["cnt_5_0um"] = d.cnt_5_0um;
    // PMS5003: omit cnt_10um — backend stores NULL, dashboard shows N/A
    if (HAS_CNT_10UM) doc["cnt_10um"] = d.cnt_10um;

    String body;
    serializeJson(doc, body);

    const String url = String(SERVER_URL) + "/api/data";
    pm_transport::SecureClient secure(pm_diag::Stage::PostRequest);
    pm_transport::PlainClient plain(pm_diag::Stage::PostRequest);
    WiFiClient &client = url.startsWith("https://") ? static_cast<WiFiClient &>(secure) : static_cast<WiFiClient &>(plain);
    HTTPClient http; // Destroy HTTPClient before the explicitly owned transport.
    if (!http.begin(client, url)) {
        pm_diag::note(pm_diag::Event::HttpBeginFailed, -1002);
        pm_diag::note(pm_diag::Event::PostFailed, -1002);
        pm_diag::operationEnd();
        return false;
    }
    http.setConnectTimeout(HTTP_CONNECT_TIMEOUT_MS);
    http.setTimeout(HTTP_RESPONSE_TIMEOUT_MS);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-API-Key", API_KEY);
    pm_diag::operationStage(pm_diag::Stage::PostRequest);
    int code = http.POST(body);

    if (code == 200 || code == 201) {
        pm_diag::operationStage(pm_diag::Stage::PostBody);
        JsonDocument resp;
        DeserializationError err = deserializeJson(resp, http.getStream());
        if (!err) {
            pm_runtime::applyRemoteConfig(resp.as<JsonVariantConst>(), g_intervalSec, g_deepSleepEnabled);
        } else {
            pm_diag::note(pm_diag::Event::ConfigFailed, -1001);
            Serial.println("[Config] POST response JSON invalid; keeping current settings");
        }
    } else {
        pm_diag::note(pm_diag::Event::PostFailed, code);
    }
    pm_diag::operationStage(pm_diag::Stage::PostClose);
    http.end();
    pm_diag::operationEnd();
    Serial.printf("[HTTP] POST /api/data → %d  interval=%u s  deep_sleep=%s\n",
                  code, g_intervalSec, g_deepSleepEnabled ? "on" : "off");
    if (code <= 0) {
        Serial.printf("[HTTP] transport error: %s\n", http.errorToString(code).c_str());
    }
    return (code == 200 || code == 201);
}

void fetchConfig() {
    static bool previousFailure = false;
    pm_diag::operationBegin(pm_diag::Stage::Wifi);
    if (!wifiConnect()) {
        previousFailure = true;
        pm_diag::note(pm_diag::Event::ConfigFailed, -1000);
        pm_diag::operationEnd();
        return;
    }
    pm_diag::operationStage(pm_diag::Stage::NetworkState);
    pm_diag::network(uint8_t(WiFi.status()), int16_t(WiFi.RSSI()));

    const String url = String(SERVER_URL) + "/api/config";
    pm_transport::SecureClient secure(pm_diag::Stage::ConfigRequest);
    pm_transport::PlainClient plain(pm_diag::Stage::ConfigRequest);
    WiFiClient &client = url.startsWith("https://") ? static_cast<WiFiClient &>(secure) : static_cast<WiFiClient &>(plain);
    HTTPClient http; // Destroy HTTPClient before the explicitly owned transport.
    if (!http.begin(client, url)) {
        pm_diag::note(pm_diag::Event::HttpBeginFailed, -1002);
        pm_diag::note(pm_diag::Event::ConfigFailed, -1002);
        pm_diag::operationEnd();
        previousFailure = true;
        return;
    }
    http.setConnectTimeout(HTTP_CONNECT_TIMEOUT_MS);
    http.setTimeout(HTTP_RESPONSE_TIMEOUT_MS);
    http.addHeader("X-API-Key", API_KEY);
    pm_diag::operationStage(pm_diag::Stage::ConfigRequest);
    int code = http.GET();
    bool configOk = false;

    if (code == 200) {
        pm_diag::operationStage(pm_diag::Stage::ConfigBody);
        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, http.getStream());
        if (!err) {
            configOk = true;
            pm_runtime::applyRemoteConfig(doc.as<JsonVariantConst>(), g_intervalSec, g_deepSleepEnabled);
        }
    }

    if (!configOk) pm_diag::note(pm_diag::Event::ConfigFailed, code == 200 ? -1001 : code);
    else if (previousFailure) pm_diag::note(pm_diag::Event::ConfigRecovered);
    previousFailure = !configOk;
    pm_diag::operationStage(pm_diag::Stage::ConfigClose);
    http.end();
    pm_diag::operationEnd();
    Serial.printf("[HTTP] GET /api/config → %d  interval=%u s  deep_sleep=%s\n",
                  code, g_intervalSec, g_deepSleepEnabled ? "on" : "off");
}

static void recordPostResult(bool success) {
    if (success) {
        pm_diag::postSucceeded();
        if (g_consecutivePostFailures) pm_diag::note(pm_diag::Event::PostRecovered);
        g_consecutivePostFailures = 0;
        return;
    }

    if (g_consecutivePostFailures < UINT8_MAX) ++g_consecutivePostFailures;
    Serial.printf("[Recovery] consecutive upload failures: %u\n",
                  g_consecutivePostFailures);
    if (g_consecutivePostFailures == 1) {
        Serial.println("[Recovery] Upload worker will retry with the next sample; ESP32 stays online");
    }
}

// HTTPClient can block in Wi-Fi/TLS code despite its configured timeouts.
// Keep that risk isolated to this worker: loop() continues to read the PMS
// sensor and xQueueOverwrite retains the latest reading while an upload stalls.
static pm_runtime::NetworkModeGate g_networkMode;
static portMUX_TYPE g_networkModeMux = portMUX_INITIALIZER_UNLOCKED;
static bool tryWorkerNetwork() {
    const bool sleepEnabled = g_deepSleepEnabled && g_intervalSec >= 120;
    portENTER_CRITICAL(&g_networkModeMux);
    const bool acquired = g_networkMode.workerBegin(sleepEnabled);
    portEXIT_CRITICAL(&g_networkModeMux);
    return acquired;
}
static void releaseWorkerNetwork() {
    portENTER_CRITICAL(&g_networkModeMux); g_networkMode.workerEnd(); portEXIT_CRITICAL(&g_networkModeMux);
}
static void releaseSleepNetwork() {
    portENTER_CRITICAL(&g_networkModeMux); g_networkMode.sleepEnd(); portEXIT_CRITICAL(&g_networkModeMux);
}
static bool trySleepNetwork() {
    portENTER_CRITICAL(&g_networkModeMux);
    const bool acquired = g_networkMode.sleepBegin();
    portEXIT_CRITICAL(&g_networkModeMux);
    return acquired;
}

static void uploadWorker(void *) {
    PmsData data;
    for (;;) {
        if (!tryWorkerNetwork()) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        if (g_configRefreshRequested) {
            g_configRefreshRequested = false;
            fetchConfig();
        }
        // A config response can enable sleep mid-iteration. Hand off without
        // starting another queued upload in that case.
        if (!(g_deepSleepEnabled && g_intervalSec >= 120) &&
            xQueueReceive(g_uploadQueue, &data, pdMS_TO_TICKS(250)) == pdTRUE) {
            bool uploaded = postData(data);
            recordPostResult(uploaded);
        }
        releaseWorkerNetwork();
    }
}

static bool enqueueUpload(const PmsData &data) {
    if (g_uploadQueue == nullptr) return false;
    return xQueueOverwrite(g_uploadQueue, &data) == pdPASS;
}

static bool startUploadWorker() {
    g_uploadQueue = xQueueCreate(UPLOAD_QUEUE_LENGTH, sizeof(PmsData));
    if (g_uploadQueue == nullptr) return false;

    BaseType_t result = xTaskCreatePinnedToCore(
        uploadWorker, "uploadWorker", UPLOAD_TASK_STACK_WORDS, nullptr, 1, nullptr, 0);
    return result == pdPASS;
}

#endif  // !STANDALONE_MODE

#if !STANDALONE_MODE
static bool useDeepSleep() {
    return g_deepSleepEnabled && g_intervalSec >= 120;
}

static void doDeepSleep() {
    uint64_t sleepUs = (uint64_t)g_intervalSec * 1000000ULL;
    Serial.printf("[Sleep] deep sleep %u s\n", g_intervalSec);
    pm_diag::beforeSleep();
    Serial.flush();
    sensorOff();
    delay(100);
    esp_sleep_enable_timer_wakeup(sleepUs);
    esp_deep_sleep_start();
}
#endif

// ─── setup ───────────────────────────────────────────────────────────────────
void setup() {
    Serial.begin(115200);
    delay(500);  // let USB-serial settle before printing
    Serial.printf("\n\n[Boot] ESP32 PMS%d Monitor\n", SENSOR_MODEL);
    pm_diag::begin();

    // Both PMS5003 and PMS7003 use 9600 baud, 8N1
    initResetPin();
    Serial2.begin(9600, SERIAL_8N1, PMS_RX_PIN, PMS_TX_PIN);
    Serial.printf("[PMS]  UART on GPIO RX=%d  TX=%d\n", PMS_RX_PIN, PMS_TX_PIN);
    initSetPin();

    // Fan warmup — datasheet requires ~30 s before readings are stable
    Serial.printf("[PMS]  Warming up (%lu s)", SENSOR_WARMUP_MS / 1000);
    for (uint32_t i = 0; i < SENSOR_WARMUP_MS; i += 2000) {
        delay(2000);
        Serial.print('.');
    }
    Serial.println(" ready");

#if STANDALONE_MODE
    Serial.println("[Mode] STANDALONE — Serial output only, no WiFi");
    Serial.printf("[Mode] Reading every %lu s  (change DEFAULT_INTERVAL_SEC in config.h)\n",
                  (unsigned long)g_intervalSec);
#else
    // Event callbacks only enqueue numeric diagnostics; no flash writes or
    // network queries run inside the Wi-Fi event handler.
    static bool skipWakeConnection = esp_reset_reason() == ESP_RST_DEEPSLEEP;
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
        if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            pm_diag::network(uint8_t(WL_DISCONNECTED));
            pm_diag::note(pm_diag::Event::WifiDisconnected, info.wifi_sta_disconnected.reason);
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            pm_diag::network(uint8_t(WL_CONNECTED));
            if (!skipWakeConnection) pm_diag::note(pm_diag::Event::WifiConnected);
            skipWakeConnection = false;
        }
    });
    WiFi.mode(WIFI_STA);
    WiFi.persistent(false);  // avoid flash writes every time a router reconnect is needed
    WiFi.setAutoReconnect(true);
    pm_diag::operationBegin(pm_diag::Stage::Wifi);
    wifiConnect();
    pm_diag::operationEnd();
    if (!g_rtcValid) {
        fetchConfig();
        g_rtcValid = true;  // POST /api/data responses piggyback config on success
    }
    if (startUploadWorker()) {
        Serial.println("[Network] Upload worker started; sampling is independent of HTTP");
    } else {
        Serial.println("[Network] Upload worker failed to start; uploads disabled");
        pm_diag::note(pm_diag::Event::WorkerFailed);
    }
    g_lastConfigMs = millis();
#endif

    g_lastSampleMs = millis();
    pm_diag::loopReady();
}

// ─── loop ────────────────────────────────────────────────────────────────────
void loop() {
    pm_diag::loopHeartbeat();
#if STANDALONE_MODE
    uint32_t now = millis();
    if (now - g_lastSampleMs >= g_intervalSec * 1000UL) {
        Serial.printf("\n[Sample] Reading PMS%d...\n", SENSOR_MODEL);
        drainPmsInput();
        delay(10);
        PmsData data;
        if (readPmsFrame(data)) {
            recordPmsFrameResult(true);
            Serial.printf("[PMS] std  PM1.0=%-4u  PM2.5=%-4u  PM10=%-4u  µg/m³\n",
                          data.pm1_0_std, data.pm2_5_std, data.pm10_std);
            Serial.printf("[PMS] atm  PM1.0=%-4u  PM2.5=%-4u  PM10=%-4u  µg/m³\n",
                          data.pm1_0_atm, data.pm2_5_atm, data.pm10_atm);
            g_lastSampleMs = millis();
        } else {
            recordPmsFrameResult(false);
            Serial.println("[PMS] Read failed — retrying in 30 s");
            g_lastSampleMs = millis() - (g_intervalSec * 1000UL) + 30000UL;
        }
    }
    delay(100);

#else
    uint32_t now = millis();

    if (useDeepSleep()) {
        if (!trySleepNetwork()) { delay(100); return; }
        if (g_uploadQueue) xQueueReset(g_uploadQueue); // Use the fresh synchronous reading, not an older queued one.
        Serial.printf("\n[Sample] Reading PMS%d (deep sleep mode)...\n", SENSOR_MODEL);
        drainPmsInput();
        delay(10);
        PmsData data;
        if (readPmsFrame(data)) {
            recordPmsFrameResult(true);
            Serial.printf("[PMS] atm  PM1.0=%-4u  PM2.5=%-4u  PM10=%-4u  µg/m³\n",
                          data.pm1_0_atm, data.pm2_5_atm, data.pm10_atm);
            bool uploaded = postData(data);
            pm_diag::loopHeartbeat();
            if (!uploaded) {
                Serial.println("[HTTP] POST failed — retry in 30 s then sleep");
                delay(30000);
                pm_diag::loopHeartbeat();
                uploaded = postData(data);
                pm_diag::loopHeartbeat();
            }
            recordPostResult(uploaded);
        } else {
            recordPmsFrameResult(false);
            Serial.println("[PMS] Read failed — sleeping anyway");
        }
        // A POST response may have disabled sleep or shortened the interval.
        if (useDeepSleep()) doDeepSleep();
        else {
            g_lastSampleMs = g_lastConfigMs = millis();
            releaseSleepNetwork();
        }

    } else {
        if (now - g_lastConfigMs >= CONFIG_POLL_INTERVAL_MS) {
            g_lastConfigMs = now;
            g_configRefreshRequested = true;
        }
        if (now - g_lastSampleMs >= g_intervalSec * 1000UL) {
            Serial.printf("\n[Sample] Reading PMS%d...\n", SENSOR_MODEL);
            drainPmsInput();
            delay(10);
            PmsData data;
            if (readPmsFrame(data)) {
                recordPmsFrameResult(true);
                Serial.printf("[PMS] std  PM1.0=%-4u  PM2.5=%-4u  PM10=%-4u  µg/m³\n",
                              data.pm1_0_std, data.pm2_5_std, data.pm10_std);
                Serial.printf("[PMS] atm  PM1.0=%-4u  PM2.5=%-4u  PM10=%-4u  µg/m³\n",
                              data.pm1_0_atm, data.pm2_5_atm, data.pm10_atm);
                if (HAS_CNT_10UM) {
                    Serial.printf("[PMS] cnt  >0.3=%-6u  >0.5=%-6u  >1.0=%-6u  >2.5=%-6u  >5.0=%-6u  >10=%-6u  /0.1L\n",
                                  data.cnt_0_3um, data.cnt_0_5um, data.cnt_1_0um,
                                  data.cnt_2_5um, data.cnt_5_0um, data.cnt_10um);
                } else {
                    Serial.printf("[PMS] cnt  >0.3=%-6u  >0.5=%-6u  >1.0=%-6u  >2.5=%-6u  >5.0=%-6u  /0.1L\n",
                                  data.cnt_0_3um, data.cnt_0_5um, data.cnt_1_0um,
                                  data.cnt_2_5um, data.cnt_5_0um);
                }
                if (!enqueueUpload(data)) {
                    Serial.println("[Network] Upload queue unavailable; keeping sensor loop running");
                }
                g_lastSampleMs = millis();
            } else {
                recordPmsFrameResult(false);
                Serial.println("[PMS] Read failed — retrying in 30 s");
                g_lastSampleMs = millis() - (g_intervalSec * 1000UL) + 30000UL;
            }
        }
        delay(100);
    }
#endif
}
