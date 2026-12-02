# All-hours 350 → 175 analysis, version 1

This supplements the overnight comparison; it measures observed room clearance,
not filter efficiency or an independently verified replacement threshold.

- A downward 350 crossing starts a candidate. Two consecutive readings below 350
  confirm it. Two readings at or below 175 confirm completion. Crossing times use
  linear interpolation at the first reading. Rebounds do not restart the clock.
- No overlapping attempts. A historical record already below 350 cannot start an
  attempt until a later downward crossing is observed.
- Gaps greater than max(120 seconds, 2.5 × median of preceding ten eligible
  intervals) interrupt attempts. Intervals over 1800 seconds do not inform cadence.
  After a cadence change, the estimate must establish itself again. Duplicate or
  non-increasing timestamps and invalid values are ignored.
- Missing-data interruptions and still-running attempts remain in the evidence;
  neither contributes a zero-time point or a completion to the rolling median.
  The median requires five completed attempts. Sampling resolution is the largest
  observed interval in an attempt, not a claim of exact timing uncertainty.

`GET /api/reduction-time-summary` uses a read-only repeatable-read transaction.
It never creates tables, backfills, updates references, or changes device settings.
`POST /api/reduction-time-sync` processes at most 5000 readings in ascending ID
order per request. It is a public derived-cache refresh with no user-controlled
parameters. A nonblocking transaction advisory lock serializes cache writers.
The frontend requests bounded batches until caught up, displays provisional
progress, and retries independently of the live AQI fetch.

`reduction350_state_v1` persists the versioned checkpoint, cadence and open
candidate/attempt. `reduction350_attempts_v1` persists completed/interrupted
summaries. Each update commits events and checkpoint atomically. Raw readings and
config are untouched. After a successful sensor upload, a background task attempts
100 rows using a separate connection; failure cannot reject the committed reading.
Preview sensor uploads still go to production, so browser-driven cache refresh is
also necessary on a preview branch. Existing overnight tables are unaffected.

Only retained raw readings can be backfilled; previously deleted history cannot
be recovered. Once derived, summaries survive subsequent raw-data retention.
Tables are intentionally versioned: changing detection rules requires a new
version and a fresh backfill rather than silently mixing algorithms.

Run: `/opt/homebrew/bin/python3.11 -m unittest discover -s tests -q`
and `node --test tests/*.test.cjs`. Persistence tests execute real SQL on an
in-memory SQLite adapter for PostgreSQL placeholders, advisory locks and catalog
checks; deployed PostgreSQL connectivity requires the Vercel environment.
