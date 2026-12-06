#include "diagnostics.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace pm_diag {
namespace {
constexpr size_t EVENT_COUNT = static_cast<size_t>(Event::Count);
constexpr size_t QUEUE_CAPACITY = 16;
struct Store {
    Preferences prefs;
    bool enabled = false;
    static void key(size_t slot, char *out) { snprintf(out, 8, "e%02u", unsigned(slot)); }
    bool read(size_t slot, Entry &entry) {
        char name[8]; key(slot, name);
        return enabled && prefs.isKey(name) && prefs.getBytesLength(name) == sizeof(entry) &&
               prefs.getBytes(name, &entry, sizeof(entry)) == sizeof(entry);
    }
    bool write(size_t slot, const Entry &entry) {
        char name[8]; key(slot, name);
        return enabled && prefs.putBytes(name, &entry, sizeof(entry)) == sizeof(entry);
    }
} store;
Ring<Store> ring(store);
WritePolicy policy;
QueueHandle_t queue = nullptr;
portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;
struct State {
    uint64_t sample = 0, post = 0, operation = 0, loop = 0;
    bool sampleSeen = false, postSeen = false, active = false, loopStarted = false;
    uint8_t wifi = 255;
    int16_t rssi = INT16_MIN;
    Stage stage = Stage::Idle;
} state;
uint64_t boot = 0;
uint32_t dropped = 0, coalesced = 0, writeFailures = 0;
bool restartSaved = false, taskStarted = false;
bool flushRequested = false, flushFinished = false;
uint64_t nowMs() { return uint64_t(esp_timer_get_time()) / 1000; }
State snapshot() {
    portENTER_CRITICAL(&stateMux); State copy = state; portEXIT_CRITICAL(&stateMux);
    return copy;
}
uint32_t age(uint64_t now, uint64_t then, bool seen) {
    return seen ? uint32_t((now - then) / 1000) : UINT32_MAX;
}
const char *name(Event event) {
    static const char *names[] = {"BOOT", "WIFI_DISCONNECTED", "WIFI_CONNECTED", "WIFI_FAILED",
        "POST_FAILED", "POST_RECOVERED", "CONFIG_FAILED", "CONFIG_RECOVERED", "PMS_FAILED",
        "PMS_RECOVERED", "PMS_RESET", "RESTART_REQUESTED", "NETWORK_STALLED", "NETWORK_RECOVERED",
        "LOOP_STALLED", "LOOP_RECOVERED", "WORKER_FAILED", "DNS_FAILED", "TCP_FAILED", "TLS_FAILED", "HTTP_BEGIN_FAILED"};
    return event < Event::Count ? names[static_cast<size_t>(event)] : "UNKNOWN";
}
Entry capture(Event event, int32_t detail) {
    Entry entry{};
    const auto s = snapshot();
    entry.boot = boot; entry.uptimeMs = nowMs(); entry.event = event; entry.detail = detail;
    entry.freeHeap = ESP.getFreeHeap(); entry.minHeap = ESP.getMinFreeHeap();
    entry.sampleAgeSec = age(entry.uptimeMs, s.sample, s.sampleSeen);
    entry.postAgeSec = age(entry.uptimeMs, s.post, s.postSeen);
    entry.wifi = s.wifi; entry.rssi = s.rssi; entry.stage = s.stage;
    return entry;
}
void printEntry(const Entry &e) {
    Serial.printf("[Diag] seq=%llu boot=%llu up_ms=%llu event=%s detail=%ld stage=%u wifi=%u rssi=%d heap=%lu min_heap=%lu sample_age_s=%lu post_age_s=%lu\n",
        (unsigned long long)e.sequence, (unsigned long long)e.boot, (unsigned long long)e.uptimeMs,
        name(e.event), (long)e.detail, unsigned(e.stage), unsigned(e.wifi), int(e.rssi),
        (unsigned long)e.freeHeap, (unsigned long)e.minHeap,
        (unsigned long)e.sampleAgeSec, (unsigned long)e.postAgeSec);
}
bool persist(const Entry &entry) {
    if (!store.enabled) return false;
    if (!ring.append(entry)) {
        ++writeFailures;
        Serial.println("[Diag] NVS write failed; existing history retained where valid");
        return false;
    }
    policy.saved(entry.event, nowMs());
    Serial.printf("[Diag] saved %s\n", name(entry.event));
    return true;
}
void status() {
    const auto s = snapshot(); const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); auto drops = dropped; portEXIT_CRITICAL(&stateMux);
    Serial.printf("[Diag] persistent=%s records=%u/%u invalid=%u boot=%llu queue=%u dropped=%lu coalesced=%lu write_failures=%lu stage=%u operation_age_s=%lu sample_age_s=%lu post_age_s=%lu heap=%lu\n",
        store.enabled ? "on" : "off", unsigned(ring.count()), unsigned(CAPACITY), unsigned(ring.invalidCount()),
        (unsigned long long)boot, queue ? unsigned(uxQueueMessagesWaiting(queue)) : 0,
        (unsigned long)drops, (unsigned long)coalesced, (unsigned long)writeFailures,
        unsigned(s.stage), (unsigned long)(s.active ? (now - s.operation) / 1000 : 0),
        (unsigned long)age(now, s.sample, s.sampleSeen), (unsigned long)age(now, s.post, s.postSeen),
        (unsigned long)ESP.getFreeHeap());
}
void serialCommands() {
    static char command[32]{};
    static size_t size = 0;
    static bool overflow = false;
    for (unsigned n = 0; n < 64 && Serial.available(); ++n) {
        const char c = char(Serial.read());
        if (c == '\r' || c == '\n') {
            if (overflow) Serial.println("[Diag] Command too long");
            else if (size) {
                command[size] = 0;
                if (!strcmp(command, "diag logs")) {
                    Serial.println("[Diag] Saved history, oldest first (not cleared by reading):");
                    ring.visit([](const Entry &e) { printEntry(e); });
                } else if (!strcmp(command, "diag") || !strcmp(command, "diag status")) status();
                else Serial.println("[Diag] Commands: diag status | diag logs | diag help");
            }
            size = 0; overflow = false;
        } else if (size < sizeof(command) - 1 && !overflow) command[size++] = c;
        else overflow = true;
    }
}
void task(void *) {
    Entry pending[EVENT_COUNT]{};
    bool hasPending[EVENT_COUNT]{};
    StallDetector detector;
    uint64_t nextWriteAttempt = 0;
    for (;;) {
        serialCommands();
        const auto s = snapshot(); const auto now = nowMs();
        const auto changes = detector.update(s.active, now - s.operation, s.loopStarted, now - s.loop);
        if (changes.networkLate) note(Event::NetworkStalled, int32_t((now - s.operation) / 1000));
        if (changes.networkRecovered) note(Event::NetworkRecovered);
        if (changes.loopLate) note(Event::LoopStalled, int32_t((now - s.loop) / 1000));
        if (changes.loopRecovered) note(Event::LoopRecovered);
        portENTER_CRITICAL(&stateMux);
        const bool flush = flushRequested;
        flushRequested = false;
        portEXIT_CRITICAL(&stateMux);
        Entry entry{};
        for (size_t n = 0; n < QUEUE_CAPACITY && xQueueReceive(queue, &entry, 0) == pdTRUE; ++n) {
            if (entry.event == Event::Restart) {
                // A deliberate restart is imminent: bypass normal write spacing.
                const bool saved = persist(entry);
                portENTER_CRITICAL(&stateMux); restartSaved = saved; portEXIT_CRITICAL(&stateMux);
                continue;
            }
            const auto i = static_cast<size_t>(entry.event);
            if (hasPending[i]) ++coalesced;
            else { pending[i] = entry; hasPending[i] = true; }
        }
        if (flush || now >= nextWriteAttempt) for (size_t i = 0; i < EVENT_COUNT; ++i) {
            if (!hasPending[i] || !(flush ? policy.eventReady(static_cast<Event>(i), now)
                                          : policy.ready(static_cast<Event>(i), now))) continue;
            if (persist(pending[i])) hasPending[i] = false;
            // Also bound retries if NVS becomes full/unavailable.
            nextWriteAttempt = nowMs() + 5000;
            if (!flush) break;
        }
        if (flush) {
            portENTER_CRITICAL(&stateMux); flushFinished = true; portEXIT_CRITICAL(&stateMux);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
} // namespace

void note(Event event, int32_t detail) {
    if (!queue || event >= Event::Count) return;
    Entry entry = capture(event, detail);
    if (xQueueSend(queue, &entry, 0) != pdTRUE) {
        portENTER_CRITICAL(&stateMux); ++dropped; portEXIT_CRITICAL(&stateMux);
    }
}
void begin() {
    store.enabled = store.prefs.begin("pm_diag", false);
    ring.load(); boot = ring.nextSequence();
    Serial.printf("[Diag] persistent=%s previous_records=%u/%u invalid=%u; USB 115200, commands: diag status / diag logs\n",
        store.enabled ? "on" : "off", unsigned(ring.count()), unsigned(CAPACITY), unsigned(ring.invalidCount()));
    ring.visit([&](const Entry &e) { if (e.sequence + 8 >= ring.nextSequence()) printEntry(e); });
    const auto reason = esp_reset_reason();
    // Healthy deep-sleep wakeups can happen every few minutes: don't write them.
    if (reason != ESP_RST_DEEPSLEEP) persist(capture(Event::Boot, int32_t(reason)));
    queue = xQueueCreate(QUEUE_CAPACITY, sizeof(Entry));
    taskStarted = queue && xTaskCreate(task, "diagnostics", 6144, nullptr, 1, nullptr) == pdPASS;
    if (!taskStarted) {
        if (queue) vQueueDelete(queue);
        queue = nullptr;
        Serial.println("[Diag] Diagnostic task unavailable; sensor operation continues");
    }
}
void network(uint8_t status, int16_t rssi) {
    portENTER_CRITICAL(&stateMux); state.wifi = status; state.rssi = rssi; portEXIT_CRITICAL(&stateMux);
}
void operationBegin(Stage stage) {
    const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); state.active = true; state.operation = now; state.stage = stage; portEXIT_CRITICAL(&stateMux);
}
void operationStage(Stage stage) {
    portENTER_CRITICAL(&stateMux); state.stage = stage; portEXIT_CRITICAL(&stateMux);
}
void operationEnd() {
    portENTER_CRITICAL(&stateMux); state.active = false; state.stage = Stage::Idle; portEXIT_CRITICAL(&stateMux);
}
void postSucceeded() {
    const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); state.post = now; state.postSeen = true; portEXIT_CRITICAL(&stateMux);
}
void sampleSucceeded() {
    const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); state.sample = now; state.sampleSeen = true; portEXIT_CRITICAL(&stateMux);
}
void loopReady() {
    const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); state.loopStarted = true; state.loop = now; portEXIT_CRITICAL(&stateMux);
}
void loopHeartbeat() {
    const auto now = nowMs();
    portENTER_CRITICAL(&stateMux); state.loop = now; portEXIT_CRITICAL(&stateMux);
}
void beforeRestart(int32_t reason) {
    if (!queue || !taskStarted) return;
    portENTER_CRITICAL(&stateMux); restartSaved = false; portEXIT_CRITICAL(&stateMux);
    Entry entry = capture(Event::Restart, reason);
    if (xQueueSendToFront(queue, &entry, 0) != pdTRUE) {
        Serial.println("[Diag] Restart log queue full");
        return;
    }
    const auto deadline = nowMs() + 1000;
    while (nowMs() < deadline) {
        portENTER_CRITICAL(&stateMux); const bool saved = restartSaved; portEXIT_CRITICAL(&stateMux);
        if (saved) return;
        delay(10);
    }
    Serial.println("[Diag] Restart log not confirmed before restart deadline");
}
void beforeSleep() {
    if (!queue || !taskStarted) return;
    portENTER_CRITICAL(&stateMux); flushFinished = false; flushRequested = true; portEXIT_CRITICAL(&stateMux);
    const auto deadline = nowMs() + 1000;
    while (nowMs() < deadline) {
        portENTER_CRITICAL(&stateMux); const bool done = flushFinished; portEXIT_CRITICAL(&stateMux);
        if (done) return;
        delay(10);
    }
    Serial.println("[Diag] Pending logs not flushed before sleep deadline");
}
} // namespace pm_diag
