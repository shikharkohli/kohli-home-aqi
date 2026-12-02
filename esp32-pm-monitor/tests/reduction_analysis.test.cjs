const { test } = require('node:test');
const assert = require('node:assert/strict');
const { duration, series } = require('../frontend/assets/reduction-analysis.js');
test('unfinished attempts never become zero-time plot points', () => {
  const data = series([
    { started_ts: 10, status: 'completed', minutes: 20, rolling_median_minutes: null },
    { started_ts: 20, status: 'interrupted', minutes: null, rolling_median_minutes: null },
    { started_ts: 30, status: 'ongoing', minutes: null, rolling_median_minutes: null },
    { started_ts: 40, status: 'completed', minutes: 40, rolling_median_minutes: 30 }
  ]);
  assert.deepEqual(data[0], [{ x: 10000, y: 20 }, { x: 40000, y: 40 }]);
  assert.deepEqual(data[1], [{ x: 40000, y: 30 }]);
  assert.equal(duration(null), '—');
  assert.equal(duration(0.4), '<1 min');
});

function harness(responses) {
  const nodes = new Map();
  const requests = [];
  const doc = { documentElement: {}, getElementById(id) {
    if (!nodes.has(id)) nodes.set(id, { textContent: '', replaceChildren() {}, append() {} });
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
const summary = { ready: true, has_more: false, counts: { completed: 0, interrupted: 1, ongoing: 0 },
  latest_minutes: null, recent_median_minutes: null, processed_count: 5000, ignored_count: 0,
  coverage: { first_ts: 1000, last_ts: 2000 }, attempts: [] };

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
