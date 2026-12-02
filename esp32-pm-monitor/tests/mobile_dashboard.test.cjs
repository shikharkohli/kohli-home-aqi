const { test } = require('node:test');
const assert = require('node:assert/strict');
const { mountMobileDashboard } = require('../frontend/assets/mobile-dashboard.js');

// A minimal DOM/viewport double lets us exercise the real controller's node moves,
// events and state restoration without adding a browser or production dependency.
class Node {
  constructor(tag = 'div', cls = '', id = '') {
    Object.assign(this, { tag, className: cls, id, children: [], dataset: {}, attrs: {}, events: {},
      hidden: false, scrollTop: 0, scrollLeft: 0, clientWidth: 390 });
    this.classList = { contains: cls => this.className.split(' ').includes(cls) };
  }
  append(...nodes) { nodes.forEach(node => { node.remove(); node.parentNode = this; this.children.push(node); }); }
  remove() { if (this.parentNode) this.parentNode.children.splice(this.parentNode.children.indexOf(this), 1); this.parentNode = null; }
  before(node) { this.parentNode.insertBefore(node, this); }
  insertBefore(node, next) { node.remove(); const i = next ? this.children.indexOf(next) : this.children.length; assert.ok(i >= 0); node.parentNode = this; this.children.splice(i, 0, node); }
  get nextSibling() { return this.parentNode?.children[this.parentNode.children.indexOf(this) + 1] || null; }
  setAttribute(key, value) { this.attrs[key] = value; }
  removeAttribute(key) { delete this.attrs[key]; }
  querySelectorAll(selector) {
    const matches = node => selector[0] === '.' ? node.classList.contains(selector.slice(1))
      : selector[0] === '#' ? node.id === selector.slice(1) : node.tag === selector;
    return this.children.flatMap(node => [...(matches(node) ? [node] : []), ...node.querySelectorAll(selector)]);
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
  addEventListener(name, callback) { (this.events[name] ||= []).push(callback); }
  emit(name, event = {}) { this.events[name]?.forEach(callback => callback(event)); }
  scrollTo(options) { this.lastScroll = options; this.scrollLeft = options.left; }
  focus() { this.focused = true; }
}

function fixture({ mobile = true, hash = '', reduced = false } = {}) {
  const doc = new Node('document');
  doc.documentElement = new Node('html');
  doc.createElement = tag => new Node(tag);
  doc.getElementById = id => doc.querySelector('#' + id);
  const main = new Node('main', '', 'top');
  const nav = new Node('nav', 'mobile-tabs');
  nav.hidden = true;
  const sections = [new Node('section', 'dashboard-overview'), new Node('section', '', 'concentration'),
    new Node('section', '', 'overnight'), new Node('section', '', 'evidence'), new Node('section', '', 'reduction350')];
  sections.forEach(section => section.append(new Node('div', 'wrap')));
  const curves = new Node('div', 'chart-wrap');
  const trend = new Node('div', 'chart-wrap');
  const details = new Node('details');
  details.open = false;
  const table = new Node('table');
  details.append(table);
  trend.append(details);
  sections[2].children[0].append(curves);
  sections[3].children[0].append(trend);
  main.append(...sections);
  const tabs = ['Now', 'History', 'Purifier'].map(name => new Node('button', '', 'mobile' + name + 'Tab'));
  nav.append(...tabs);
  doc.append(main, nav);
  const media = new Node(), motion = { matches: reduced };
  media.matches = mobile;
  const frames = [];
  const win = new Node('window');
  Object.assign(win, { location: { hash }, matchMedia: query => query.includes('reduced') ? motion : media,
    requestAnimationFrame: callback => { frames.push(callback); return frames.length; } });
  const flush = () => { while (frames.length) frames.shift()(); };
  const controller = mountMobileDashboard(doc, win);
  flush();
  return { doc, main, nav, tabs, sections, curves, trend, details, table, win, media, controller, flush };
}

test('desktop retains every section without mobile controls', () => {
  const f = fixture({ mobile: false });
  assert.deepEqual(f.main.children, f.sections);
  assert.equal(f.nav.hidden, true);
  assert.equal(f.details.parentNode, f.trend);
});

test('mobile opens Now and exposes only the selected view to keyboard and screen reader', () => {
  const f = fixture();
  assert.equal(f.nav.hidden, false);
  assert.equal(f.main.children.length, 3);
  assert.equal(f.controller.active, 0);
  assert.equal(f.tabs[0].attrs['aria-current'], 'page');
  assert.deepEqual(f.main.children.map(page => page.inert), [false, true, true]);
});

test('tap navigation and swipes update the selected tab and preserve scroll and filter values', () => {
  const f = fixture();
  const now = f.main.children[0];
  now.scrollTop = 220;
  f.sections[1].selectedRange = 72;
  f.tabs[1].emit('click');
  assert.equal(f.main.scrollLeft, 390);
  f.main.scrollLeft = 780;
  f.main.emit('scroll');
  f.flush();
  assert.equal(f.controller.active, 2);
  assert.equal(f.tabs[2].attrs['aria-current'], 'page');
  f.tabs[0].emit('click');
  assert.equal(now.scrollTop, 220);
  assert.equal(f.sections[1].selectedRange, 72);
});

test('purifier switches real chart/table nodes without rebuilding evidence', () => {
  const f = fixture();
  f.controller.showPurifier('trend');
  assert.equal(f.curves.hidden, true);
  assert.equal(f.trend.hidden, false);
  f.controller.showPurifier('evidence');
  assert.equal(f.trend.hidden, true);
  assert.equal(f.details.open, true);
  assert.equal(f.details.children[0], f.table);
  assert.equal(f.details.parentNode.hidden, false);
  f.controller.showPurifier('curves');
  assert.equal(f.curves.hidden, false);
  assert.equal(f.sections[3].hidden, true);
});

test('returning to desktop restores original DOM, evidence disclosure and visibility', () => {
  const f = fixture();
  f.main.children[1].scrollTop = 180;
  f.tabs[1].emit('click');
  f.controller.showPurifier('evidence');
  f.media.matches = false;
  f.media.emit('change');
  assert.deepEqual(f.main.children, f.sections);
  assert.equal(f.details.parentNode, f.trend);
  assert.equal(f.details.open, false);
  assert.equal(f.curves.hidden, false);
  assert.equal(f.sections[3].hidden, false);
  f.media.matches = true;
  f.media.emit('change');
  assert.equal(f.controller.active, 1);
  assert.equal(f.main.children[1].scrollTop, 180);
});

test('keyboard selection, reduced motion and viewport resizing keep the right view', () => {
  const f = fixture({ reduced: true });
  f.tabs[0].emit('keydown', { key: 'End', preventDefault() {} });
  assert.equal(f.controller.active, 2);
  assert.equal(f.tabs[2].focused, true);
  assert.equal(f.main.lastScroll.behavior, 'instant');
  f.main.clientWidth = 430;
  f.win.emit('resize');
  assert.equal(f.main.scrollLeft, 860);
});

test('evidence deep link opens the correct view and chart choice', () => {
  const f = fixture({ hash: '#evidence' });
  assert.equal(f.controller.active, 2);
  assert.equal(f.details.open, true);
  assert.equal(f.details.parentNode.hidden, false);
});

 test('new trend dropdown hides overnight panels and restores all sections on desktop', () => {
  const f = fixture({ hash: '#reduction350' });
  assert.equal(f.controller.active, 2);
  assert.equal(f.sections[4].hidden, false);
  assert.equal(f.sections[2].hidden, true);
  const select = f.doc.getElementById('purifierView');
  assert.equal(select.value, 'reduction');
  assert.equal(select.querySelectorAll('option').length, 4);
  select.value = 'trend'; select.emit('change');
  assert.equal(f.sections[4].hidden, true);
  assert.equal(f.sections[2].hidden, false);
  f.controller.disable();
  assert.equal(f.sections[4].hidden, false);
  assert.deepEqual(f.main.children, f.sections);
});
