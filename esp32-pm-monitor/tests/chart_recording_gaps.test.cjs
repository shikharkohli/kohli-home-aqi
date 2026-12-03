const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const html = fs.readFileSync(require('node:path').join(__dirname, '../frontend/index.html'), 'utf8');
const script = html.slice(html.lastIndexOf('<script>') + 8, html.lastIndexOf('</script>')).split('/* ── Range buttons ── */')[0];
const ctx = vm.createContext({ matchMedia: () => ({ addEventListener() {} }) });
vm.runInContext(script, ctx);
const flags = (times, fallback = 30) => Array.from(ctx.recordingGapFlags(times.map(ts => ({ ts })), fallback));

test('normal cadence and network jitter stay solid; missing samples become dotted', () => {
  assert.deepEqual(flags([0, 30, 61, 90, 120, 180, 210, 240]), [false, false, false, false, false, true, false, false]);
  assert.deepEqual(flags([0, 30, 60, 3660, 3690, 3720]), [false, false, false, true, false, false]);
});

test('historical slow cadence and sampling changes do not look like outages', () => {
  assert.ok(flags(Array.from({ length: 25 }, (_, i) => i * 900)).every(value => !value));
  const times = Array.from({ length: 20 }, (_, i) => i * 30);
  times.push(...Array.from({ length: 20 }, (_, i) => 570 + (i + 1) * 900));
  assert.ok(flags(times).every(value => !value));
});

test('isolated long gap uses configured cadence, not the gap itself', () => {
  assert.deepEqual(flags([0, 3600]), [false, true]);
  assert.deepEqual(flags([0, 900], 900), [false, false]);
  assert.deepEqual(flags([]), []);
});

test('only missing segments and explicit null bridges get dotted styling', () => {
  const dataset = ctx.buildLine('PM2.5', '#fbbf24');
  dataset.data = [{ gapBefore: false }, { gapBefore: false }, { gapBefore: true }, { gapBefore: false }];
  const dash = (a, b) => Array.from(dataset.segment.borderDash({ p0DataIndex: a, p1DataIndex: b }));
  assert.deepEqual(dash(0, 1), []);
  assert.deepEqual(dash(1, 2), [2, 5]);
  assert.deepEqual(dash(2, 3), []);
  assert.deepEqual(dash(0, 3), [2, 5]);
  assert.equal(dataset.spanGaps, true);
});
