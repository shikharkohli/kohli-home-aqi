# Full-history PM2.5 reduction bands

The dashboard now compares 100→75, 150→100 and 200→150 µg/m³ independently.
100→75 is the default. These are fixed concentration reductions, not 50% halving
measurements. Existing overnight analysis stays unchanged.

All retained raw readings are processed in ascending ID order, with no date
filter or frontend 10,000-row cap. Each band independently confirms threshold
crossings with two readings. Times interpolate the first crossing; rebounds keep
the clock running; attempts do not overlap within a band. A gap exceeding
max(120 seconds, 2.5 × preceding 10-interval median) interrupts the attempt.
Intervals over 1800 seconds do not enter the cadence estimate. Invalid values and
non-increasing timestamps are ignored. Sampling resolution is the maximum
observed interval within an attempt, not an exact uncertainty estimate.

Daily medians group completed attempts by their **start date in Asia/Kolkata**.
Counts for completed, ongoing and interrupted attempts are shown for every day.
Unfinished attempts never contribute zero values. An interrupted-only day has a
null median and breaks the chart line. Different bands are never pooled, and days
remain separate points even if one day has more attempts. Slower clearance is
observed room performance, not proof of filter failure or a replacement threshold.

`GET /api/reduction-time-summary` is strictly read-only with a repeatable-read
snapshot. `POST /api/reduction-time-sync` is a public, bounded derived-cache
refresh with no request parameters. It reads at most 5000 rows once per batch,
then advances all three detectors and atomically commits the checkpoint/events.
A nonblocking advisory lock serializes writers. The frontend fetches further
batches until caught up, shows provisional progress, and polls independently of
live AQI. The first preview visit initiates full-history backfill. Each successful
sensor upload also schedules a best-effort 100-row update after the response;
failure cannot reject an already committed reading.

`reduction_bands_state_v1` and `reduction_bands_attempts_v1` are separate from the
original `reduction350_*` tables. No old derived tables, raw readings, device
configuration or overnight references are modified by band analysis. Derived
summaries survive raw-data retention. Already-deleted raw history cannot be
recovered. Algorithm changes require a new schema version and fresh backfill.
The shared detector in `reduction.py` retains its legacy 350→175 defaults for
compatibility; the current application routes use `reduction_bands.py`.

Validation: Python/Node suites include multi-band backfill beyond 10,000 rows,
resume/idempotence, gaps, band isolation, IST day boundaries and read-only routes.
SQL persistence tests use SQLite with adapters for PostgreSQL placeholders,
locks and catalog checks. Hosted PostgreSQL verification requires Vercel access.
