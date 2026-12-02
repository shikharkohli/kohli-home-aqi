const { test } = require('node:test');
const assert = require('node:assert/strict');
const { duration, series } = require('../frontend/assets/reduction-analysis.js');
test('unfinished attempts never become zero-time plot points', () => {
  const data = series({ attempts: [
    { started_ts: 10, status: 'completed', minutes: 20 },
    { started_ts: 20, status: 'interrupted', minutes: null },
    { started_ts: 30, status: 'ongoing', minutes: null },
    { started_ts: 40, status: 'completed', minutes: 40 }
  ], daily: [{ day_ts: 0, median_minutes: 30, completed: 2 }, { day_ts: 86400, median_minutes: null, completed: 0 }] });
  assert.deepEqual(data[0], [{ x: 10000, y: 20 }, { x: 40000, y: 40 }]);
  assert.deepEqual(data[1], [{ x: 0, y: 30, n: 2 }, { x: 86400000, y: null, n: 0 }]);
  assert.equal(duration(null), '—');
  assert.equal(duration(0.4), '<1 min');
});

function harness(responses) {
  const nodes = new Map();
  const requests = [];
  const doc = { documentElement: {}, getElementById(id) {
    if (!nodes.has(id)) nodes.set(id, { textContent: '', replaceChildren() {}, append() {}, addEventListener(name, fn) { this[name] = fn; } });
    return nodes.get(id);
  }, createElement() { return { append() {} }; } };
  const win = { fetch: async (url, options) => {
    requests.push([url, options.method || 'GET']);
    const response = responses.shift();
    if (response instanceof Error) throw response;
    return { ok: true, json: async () => response };
  }, AbortSignal, MutationObserver: class { observe() {} }, addEventListener() {},
  setTimeout(callback, delay) { this.next = callback; this.delay = delay; return 1; }, clearTimeout() {} };
  return { nodes, requests, doc, win };
}
const summary = { ready: true, has_more: false, processed_count: 5000, ignored_count: 0,
  coverage: { first_ts: 1000, last_ts: 2000 }, bands: [{ key: '100-75', start_pm25: 100, target_pm25: 75,
    counts: { completed: 0, interrupted: 1, ongoing: 0 }, latest_minutes: null,
    latest_daily_median_minutes: null, completed_days: 0, daily: [], attempts: [] }] };

test('backfill uses separate bounded refresh requests and labels provisional results', async () => {
  const { mount } = require('../frontend/assets/reduction-analysis.js');
  const h = harness([{ ...summary, ready: false, has_more: true }, { busy: false }, { ...summary, has_more: true }]);
  mount(h.doc, h.win);
  await new Promise(setImmediate);
  assert.deepEqual(h.requests, [['/api/reduction-time-summary', 'GET'], ['/api/reduction-time-sync', 'POST'], ['/api/reduction-time-summary', 'GET']]);
  assert.match(h.nodes.get('reductionStatus').textContent, /provisional/);
  assert.equal(h.win.delay, 750);
});

test('analysis failure retries without touching the live reading status', async () => {
  const { mount } = require('../frontend/assets/reduction-analysis.js');
  const h = harness([new Error('offline')]);
  h.nodes.set('readingFreshness', { textContent: 'Live · 10 s ago' });
  mount(h.doc, h.win);
  await new Promise(setImmediate);
  assert.match(h.nodes.get('reductionStatus').textContent, /unavailable/);
  assert.equal(h.nodes.get('readingFreshness').textContent, 'Live · 10 s ago');
  assert.equal(h.win.delay, 15000);
});

test('switching bands keeps daily medians and counts independent without another history fetch', async () => {
  const { mount } = require('../frontend/assets/reduction-analysis.js');
  const other = { ...summary.bands[0], key: '200-150', start_pm25: 200, target_pm25: 150,
    latest_minutes: 22, latest_daily_median_minutes: 18, completed_days: 1,
    counts: { completed: 2, interrupted: 0, ongoing: 0 },
    daily: [{ day: '2026-12-01', day_ts: 1000, median_minutes: 18, completed: 2, interrupted: 0, ongoing: 0 }] };
  const h = harness([{ ...summary, bands: [...summary.bands, other] }]);
  mount(h.doc, h.win);
  await new Promise(setImmediate);
  h.nodes.get('reductionBand').change({ target: { value: '200-150' } });
  assert.equal(h.nodes.get('reductionLatest').textContent, '22 min');
  assert.equal(h.nodes.get('reductionMedian').textContent, '18 min');
  assert.match(h.nodes.get('reductionMedianNote').textContent, /2026-12-01.*2 completed/);
  assert.match(h.nodes.get('reductionCounts').textContent, /2 completed across 1 day/);
  assert.equal(h.requests.length, 1);
});
