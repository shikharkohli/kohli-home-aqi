#include "diagnostic_ring.h"
#include <assert.h>
#include <vector>
#include <stdio.h>
using namespace pm_diag;
struct Store {
    Entry entries[CAPACITY]{};
    bool exists[CAPACITY]{}, fail = false;
    unsigned writes = 0;
    bool read(size_t slot, Entry &e) { if (!exists[slot]) return false; e = entries[slot]; return true; }
    bool write(size_t slot, const Entry &e) {
        if (fail) return false;
        entries[slot] = e; exists[slot] = true; ++writes; return true;
    }
};
int main() {
    Store store;
    Ring<Store> ring(store);
    ring.load(); assert(ring.count() == 0 && ring.nextSequence() == 1);
    for (unsigned n = 0; n < 100; ++n) {
        Entry e{}; e.boot = 1; e.event = Event::PostFailed; e.detail = -11; e.uptimeMs = uint64_t(n) * 10000;
        assert(ring.append(e));
    }
    assert(ring.count() == CAPACITY);
    Ring<Store> rebooted(store); rebooted.load();
    assert(rebooted.count() == CAPACITY && rebooted.nextSequence() == 101);
    std::vector<uint64_t> sequence;
    rebooted.visit([&](const Entry &e) { assert(valid(e)); sequence.push_back(e.sequence); });
    assert(sequence.size() == CAPACITY && sequence.front() == 77 && sequence.back() == 100);
    // Simulate a torn/corrupted newest write. Scan must recover older valid records.
    store.entries[100 % CAPACITY].detail ^= 1;
    rebooted.load(); assert(rebooted.count() == 23 && rebooted.nextSequence() == 100);
    assert(rebooted.invalidCount() == 1);
    store.fail = true;
    Entry e{}; e.event = Event::WifiDisconnected;
    assert(!rebooted.append(e));
    assert(rebooted.count() == 23 && rebooted.nextSequence() == 100);
    store.fail = false;
    assert(rebooted.append(e));
    assert(rebooted.count() == CAPACITY && rebooted.nextSequence() == 101);
    store.entries[100 % CAPACITY].version = 99;
    store.entries[100 % CAPACITY].checksum = checksum(store.entries[100 % CAPACITY]);
    rebooted.load(); assert(rebooted.invalidCount() == 1); // Unknown formats never decoded.
    WritePolicy policy;
    assert(policy.ready(Event::PostFailed, 0));
    policy.saved(Event::PostFailed, 0);
    assert(!policy.ready(Event::WifiDisconnected, 4999));
    assert(policy.ready(Event::WifiDisconnected, 5000));
    assert(!policy.ready(Event::PostFailed, 299999));
    assert(policy.ready(Event::PostFailed, 300000));
    // Uptime beyond millis()'s 49.7-day wrap remains well-defined.
    const uint64_t later = (uint64_t(1) << 32) + 100;
    policy.saved(Event::PostFailed, later);
    assert(!policy.ready(Event::WifiDisconnected, later - 1)); // No unsigned underflow on a stale clock snapshot.
    assert(!policy.ready(Event::PostFailed, later + 299999));
    assert(policy.ready(Event::PostFailed, later + 300000));
    // A separate task can detect a blocked network call without a return value.
    StallDetector detector;
    auto change = detector.update(false, 500000, false, 500000);
    assert(!change.networkLate && !change.loopLate); // Idle/setup is not a stall.
    change = detector.update(true, 119999, true, 1000);
    assert(!change.networkLate);
    change = detector.update(true, 120000, true, 1000);
    assert(change.networkLate && !change.loopLate);
    change = detector.update(true, 400000, true, 120000);
    assert(!change.networkLate && change.loopLate); // One edge event, not a flood.
    change = detector.update(false, 0, true, 0);
    assert(change.networkRecovered && change.loopRecovered);
    change = detector.update(false, 0, true, 0);
    assert(!change.networkRecovered && !change.loopRecovered);
    assert(policy.eventReady(Event::WifiDisconnected, later)); // Sleep flush may bypass global spacing.
    assert(!policy.eventReady(Event::PostFailed, later + 100)); // But not duplicate cooldown.
    puts("PASS: bounded ring, reboot recovery, torn writes, failed writes, versioning, write spacing, coalescing, long uptime, independent stall edges");
}
