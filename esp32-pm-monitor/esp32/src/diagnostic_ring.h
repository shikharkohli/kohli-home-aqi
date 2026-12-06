#pragma once
// Platform-independent on-flash format and persistence policy.
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace pm_diag {
constexpr size_t CAPACITY = 24;
constexpr uint32_t MAGIC = 0x504d4447;
constexpr uint16_t VERSION = 1;
enum class Event : uint16_t {
    Boot, WifiDisconnected, WifiConnected, WifiFailed, PostFailed, PostRecovered,
    ConfigFailed, ConfigRecovered, PmsFailed, PmsRecovered, PmsReset, Restart,
    NetworkStalled, NetworkRecovered, LoopStalled, LoopRecovered, WorkerFailed,
    DnsFailed, TcpFailed, TlsFailed, HttpBeginFailed,
    Count
};
enum class Stage : uint8_t { Idle, Wifi, NetworkState, PostRequest, PostBody,
                              PostClose, ConfigRequest, ConfigBody, ConfigClose,
                              Dns, SecureConnect, TcpConnect };
struct Entry {
    uint32_t magic;
    uint16_t version;
    Event event;
    uint64_t sequence, boot, uptimeMs;
    int32_t detail;
    uint32_t freeHeap, minHeap, sampleAgeSec, postAgeSec;
    int16_t rssi;
    uint8_t wifi;
    Stage stage;
    uint32_t checksum;
};
static_assert(sizeof(Entry) == 64, "Keep diagnostic records small and stable");
inline uint32_t checksum(const Entry &entry) {
    uint32_t hash = 2166136261u;
    const auto *bytes = reinterpret_cast<const uint8_t *>(&entry);
    for (size_t i = 0; i < offsetof(Entry, checksum); ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}
inline bool valid(const Entry &entry) {
    return entry.magic == MAGIC && entry.version == VERSION && entry.sequence > 0 &&
           entry.event < Event::Count && entry.checksum == checksum(entry);
}
// Store provides read(slot, Entry&) and write(slot, const Entry&).
// No separate head key: scan checksummed slots to recover after interrupted writes.
template<class Store> class Ring {
public:
    explicit Ring(Store &store) : store_(store) {}
    void load() {
        next_ = 1; count_ = 0; invalid_ = 0;
        memset(entries_, 0, sizeof(entries_));
        for (size_t i = 0; i < CAPACITY; ++i) {
            Entry entry{};
            if (!store_.read(i, entry)) continue;
            if (!valid(entry) || entry.sequence % CAPACITY != i) { ++invalid_; continue; }
            entries_[i] = entry; ++count_;
            if (entry.sequence >= next_) next_ = entry.sequence + 1;
        }
    }
    bool append(Entry entry) {
        entry.magic = MAGIC; entry.version = VERSION; entry.sequence = next_;
        entry.checksum = checksum(entry);
        const size_t slot = next_ % CAPACITY;
        if (!store_.write(slot, entry)) return false;
        if (!valid(entries_[slot])) ++count_;
        entries_[slot] = entry; ++next_;
        return true;
    }
    template<class Visitor> void visit(Visitor visitor) const {
        size_t order[CAPACITY], size = 0;
        for (size_t i = 0; i < CAPACITY; ++i) if (valid(entries_[i])) {
            size_t j = size;
            while (j && entries_[order[j - 1]].sequence > entries_[i].sequence) {
                order[j] = order[j - 1]; --j;
            }
            order[j] = i; ++size;
        }
        for (size_t i = 0; i < size; ++i) visitor(entries_[order[i]]);
    }
    uint64_t nextSequence() const { return next_; }
    size_t count() const { return count_; }
    size_t invalidCount() const { return invalid_; }
private:
    Store &store_;
    Entry entries_[CAPACITY]{};
    uint64_t next_ = 1;
    size_t count_ = 0, invalid_ = 0;
};
class WritePolicy {
public:
    bool ready(Event event, uint64_t now) const {
        return (!any_ || (now >= lastWrite_ && now - lastWrite_ >= 5000)) && eventReady(event, now);
    }
    bool eventReady(Event event, uint64_t now) const {
        const auto i = static_cast<size_t>(event);
        return !seen_[i] || (now >= lastEvent_[i] && now - lastEvent_[i] >= 300000);
    }
    void saved(Event event, uint64_t now) {
        const auto i = static_cast<size_t>(event);
        any_ = seen_[i] = true; lastWrite_ = lastEvent_[i] = now;
    }
private:
    bool any_ = false, seen_[static_cast<size_t>(Event::Count)]{};
    uint64_t lastWrite_ = 0, lastEvent_[static_cast<size_t>(Event::Count)]{};
};
struct StallChanges { bool networkLate, networkRecovered, loopLate, loopRecovered; };
class StallDetector {
public:
    StallChanges update(bool active, uint64_t operationAgeMs, bool loopReady, uint64_t loopAgeMs) {
        const bool net = active && operationAgeMs >= 120000;
        const bool loop = loopReady && loopAgeMs >= 120000;
        StallChanges changes{net && !network_, !net && network_, loop && !loop_, !loop && loop_};
        network_ = net; loop_ = loop;
        return changes;
    }
private:
    bool network_ = false, loop_ = false;
};
} // namespace pm_diag
