const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../frontend/index.html'), 'utf8');
// Load the actual application functions, stopping before the event bindings/startup.
const script = html.slice(html.lastIndexOf('<script>') + 8, html.lastIndexOf('</script>'))
  .split('/* ── Range buttons ── */')[0];

function dashboard() {
  const elements = new Map();
  const element = id => {
    if (!elements.has(id)) elements.set(id, {
      textContent: '', className: '', value: '30', options: [],
      removeAttribute(name) { delete this[name === 'datetime' ? 'dateTime' : name]; },
    });
    return elements.get(id);
  };
  const context = vm.createContext({
    now: 1_800_000_000_000,
    document: { getElementById: element },
    localStorage: { getItem: () => null },
    matchMedia: () => ({ matches: false, addEventListener() {} }),
    console: { error() {} },
  });
  vm.runInContext('Date = class extends Date { static now() { return now; } };', context);
  vm.runInContext(script, context);
  vm.runInContext('renderCards = reading => { renderedReading = reading; }; updateCharts = () => {};', context);
  return { context, element, run: code => vm.runInContext(code, context) };
}

test('live reading shows its age and switches to stale at twice the cadence', () => {
  const d = dashboard();
  d.run('serverInterval = 30; latestReadingTs = Date.now()/1000 - 29; hasFetchedReading = true; updateFreshness();');
  assert.equal(d.element('statusText').textContent, 'Live');
  assert.equal(d.element('readingAge').textContent, 'Last reading 29 s ago');
  d.context.now += 31_000;
  d.run('updateFreshness()');
  assert.equal(d.element('statusText').textContent, 'Stale');
  assert.equal(d.element('readingAge').textContent, 'Last reading 1 min ago');
  assert.equal(d.element('statusDot').className, 'dot stale');
});

test('15-minute sampling remains live until the 30-minute threshold', () => {
  const d = dashboard();
  d.run('serverInterval = 900; latestReadingTs = Date.now()/1000 - 1799; updateFreshness();');
  assert.equal(d.element('statusText').textContent, 'Live');
  d.context.now += 1000;
  d.run('updateFreshness()');
  assert.equal(d.element('statusText').textContent, 'Stale');
  assert.equal(d.element('readingAge').textContent, 'Last reading 30 min ago');
});

test('network failure keeps aging the cached reading without claiming live', async () => {
  const d = dashboard();
  d.run('serverInterval = 30; latestReadingTs = Date.now()/1000 - 10; hasFetchedReading = true;');
  d.context.fetch = async () => { throw new Error('offline'); };
  await d.run('fetchAll()');
  assert.equal(d.element('statusText').textContent, 'Connection error');
  assert.equal(d.element('readingAge').textContent, 'Last reading 10 s ago');
  d.context.now += 3_600_000;
  d.run('updateFreshness()');
  assert.equal(d.element('statusText').textContent, 'Stale · connection error');
  assert.equal(d.element('readingAge').textContent, 'Last reading 1 h ago');
  assert.equal(d.element('statusDot').className, 'dot error');
});

test('initial failure shows unknown reading age instead of live', async () => {
  const d = dashboard();
  d.context.fetch = async () => { throw new Error('offline'); };
  await d.run('fetchAll()');
  assert.equal(d.element('statusText').textContent, 'Connection error');
  assert.equal(d.element('readingAge').textContent, 'Last reading unavailable');
  assert.equal(d.element('readingAge').dateTime, undefined);
});

test('age retains hours/minutes and days/hours and clamps future clock skew', () => {
  const d = dashboard();
  assert.equal(d.run('formatRelative(6120)'), '1 h 42 min ago');
  assert.equal(d.run('formatRelative(183600)'), '2 d 3 h ago');
  d.run('latestReadingTs = Date.now()/1000 + 10; updateFreshness();');
  assert.equal(d.element('readingAge').textContent, 'Last reading just now');
});

function replies(d, latest, configOk = true) {
  d.context.fetch = async url => ({
    ok: url !== '/api/config' || configOk,
    status: url === '/api/config' && !configOk ? 503 : 200,
    json: async () => url === '/api/data?limit=1' ? (latest ? [latest] : [])
      : url === '/api/config' ? { interval_sec: 30, deep_sleep_enabled: false }
      : url === '/api/overnight-summary' ? {} : [],
  });
}

test('latest reading older than selected chart window still shows with its stale age', async () => {
  const d = dashboard();
  const reading = { ts: d.context.now / 1000 - 183600, pm2_5_atm: 40 };
  replies(d, reading);
  d.run('currentHours = 1;');
  await d.run('fetchAll()');
  assert.equal(d.context.renderedReading, reading);
  assert.equal(d.element('rowCount').textContent, '0 readings');
  assert.equal(d.element('statusText').textContent, 'Stale');
  assert.equal(d.element('readingAge').textContent, 'Last reading 2 d 3 h ago');
  assert.equal(d.element('readingAge').dateTime, new Date(reading.ts * 1000).toISOString());
});

test('recovery clears connection error and keeps known cadence if config is unavailable', async () => {
  const d = dashboard();
  d.run('serverInterval = 30; readingConnectionError = true;');
  replies(d, { ts: d.context.now / 1000 - 120 }, false);
  await d.run('fetchAll()');
  assert.equal(d.element('statusText').textContent, 'Stale');
  assert.equal(d.run('serverInterval'), 30);
  replies(d, { ts: d.context.now / 1000 - 5 });
  await d.run('fetchAll()');
  assert.equal(d.element('statusText').textContent, 'Live');
});

test('empty successful response distinguishes missing data from connection failure', async () => {
  const d = dashboard();
  replies(d, null);
  await d.run('fetchAll()');
  assert.equal(d.element('statusText').textContent, 'No readings');
  assert.equal(d.element('readingAge').textContent, 'Waiting for sensor data');
});
