// oldesk.js (the desktop host's side of the page) under node: the key its
// calls carry, where links and drops go, what a page sends the host for an int
// beyond 2^53, and for keys typed in a terminal with AltGr or, on a Mac,
// Option.   node --test tests/desktop_oldesk.test.cjs
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const source = fs.readFileSync(path.join(__dirname, '../desktop/oldesk.js'), 'utf8');

// the page's globals, as much as oldesk.js touches when it loads; calls to
// the host's bindings are kept as the JSON the web view would send (raw), and
// without the window's key, which every one of them must carry (calls)
const KEY = '0123456789abcdef0123456789abcdef';
function page(platform = 'Win32', more = {}) {
  const listeners = {}, calls = [], raw = [];
  const binding = name => (...args) => {
    const sent = JSON.parse(JSON.stringify(args));
    raw.push([name, sent]);
    calls.push([name, sent[0] === KEY ? sent.slice(1) : ['no key'].concat(sent)]);
  };
  const context = {
    OL_INPUTS: [],
    window: {
      __ol_key: KEY,
      addEventListener(type, fn) { (listeners['window ' + type] = listeners['window ' + type] || []).push(fn); },
      getSelection: () => '', innerWidth: 800, innerHeight: 600, ...more,
    },
    document: {
      addEventListener(type, fn) { (listeners[type] = listeners[type] || []).push(fn); },
      querySelectorAll: () => [],
      documentElement: { classList: { add() {}, remove() {}, toggle() {} } },
      hasFocus: () => true,
    },
    navigator: { platform, userAgent: platform },
    setTimeout() {}, atob, TextDecoder, Uint8Array,
    __ol_tick: binding('__ol_tick'), __ol_term: binding('__ol_term'), __ol_open: binding('__ol_open'),
    __ol_pty_input: binding('__ol_pty_input'), __ol_pty_resize: binding('__ol_pty_resize'),
    __ol_pty_snapshot: binding('__ol_pty_snapshot'), __ol_window: binding('__ol_window'),
    __ol_pty_attach: binding('__ol_pty_attach'),
  };
  vm.createContext(context);
  vm.runInContext(source, context);
  const term = { dataset: { term: '5' }, closest: sel => (sel === '[data-term]' ? term : null) };
  const key = (key, mods = {}) => {
    const e = Object.assign({ target: term, key, ctrlKey: false, altKey: false, shiftKey: false, metaKey: false,
      isComposing: false, getModifierState: () => false, preventDefault() {} }, mods);
    for (const fn of listeners.keydown) fn(e);
  };
  const fire = (type, e) => {
    const ev = Object.assign({ type, button: 0, prevented: false }, e);
    ev.preventDefault = () => { ev.prevented = ev.defaultPrevented = true; };
    ev.stopPropagation = () => {};
    for (const fn of listeners[type] || []) fn(ev);
    return ev;
  };
  return { context, calls, raw, key, fire, host: context.window.olhost };
}

test('every call to the host carries the key, which the page no longer shows', () => {
  const p = page();
  assert.equal(p.context.window.__ol_key, undefined);
  p.host.tick({});
  p.host.open('https://example.com/');
  p.host.pty.write(1, 'x');
  p.host.pty.resize(1, 80, 24);
  p.host.pty.snapshot(1, 't');
  p.host.pty.attach(1, () => {});
  // a widget's own calls, as terminol's attachments make them
  vm.runInContext('__ol_term(1, "paste", "x"); __ol_window("min")', p.context);
  assert.deepEqual(p.raw.map(c => c[0]), ['__ol_tick', '__ol_open', '__ol_pty_input', '__ol_pty_resize',
    '__ol_pty_snapshot', '__ol_pty_attach', '__ol_term', '__ol_window']);
  for (const [name, args] of p.raw) assert.equal(args[0], KEY, name);
});

test('a frame in the page is given nothing of the host', () => {
  const p = page('Win32', { top: {} });
  assert.equal(p.host, undefined);
  assert.equal(p.fire('keydown', { target: null }).prevented, false); // (it set no handlers)
});

const link = (href, more = {}) => {
  const a = Object.assign({ tagName: 'A', target: '', hasAttribute: n => n === 'href' || !!more[n], getAttribute: () => href }, more);
  a.closest = sel => (sel === 'a[href]' ? a : null);
  return a;
};

test('a link opens in the browser, scrolls the page, or does nothing', () => {
  const p = page();
  const click = (a, e = {}) => p.fire(e.type || 'click', Object.assign({ target: a }, e)).prevented;
  assert.equal(click(link('https://example.com/a')), true);
  assert.equal(click(link(' HTTP://example.com/b')), true);
  assert.equal(click(link('https://example.com/c'), { type: 'auxclick', button: 1 }), true);
  assert.equal(click(link('#there')), false); // a place in this page: the web view scrolls there
  assert.equal(click(link('#there', { target: '_blank' })), true);
  for (const href of ['file:///C:/x', 'javascript:1', 'java\nscript:1', 'other.html', '//example.com', 'ms-settings:'])
    assert.equal(click(link(href)), true, href);
  assert.equal(click(link('https://example.com/app', { 'data-click': true })), true); // the app's click, no browser
  p.context.window.open('https://example.com/d');
  p.context.window.open('file:///C:/x');
  assert.deepEqual(p.calls.map(c => c[1][0]), ['https://example.com/a', 'HTTP://example.com/b', 'https://example.com/c', 'https://example.com/d']);
});

test('a file dropped where nothing takes it stays out; a form goes nowhere', () => {
  const p = page();
  const dataTransfer = { dropEffect: 'copy' };
  for (const type of ['window dragover', 'window drop']) assert.equal(p.fire(type, { dataTransfer }).prevented, true);
  assert.equal(dataTransfer.dropEffect, 'none');
  const taken = { dropEffect: 'copy' };
  p.fire('window drop', { dataTransfer: taken, defaultPrevented: true });
  assert.equal(taken.dropEffect, 'copy');
  assert.equal(p.fire('submit', { target: {} }).prevented, true);
  assert.equal(p.fire('submit', { target: { _ol: ['f', 0] } }).prevented, false); // ol-dom.js's own
});

test('a view stays attached when its process gives way to another of the same id', () => {
  const p = page();
  const got = [];
  const b64 = s => Buffer.from(s).toString('base64');
  p.host.pty.attach(1, b => got.push(Buffer.from(b).toString()));
  p.host._data(1, b64('one'));
  p.host._forget(1);
  p.host._data(1, b64('two'));
  assert.deepEqual(got, ['one', 'two']);
  assert.deepEqual(p.calls, [['__ol_pty_attach', [1]], ['__ol_pty_attach', [1]]]);
  // and none is asked for when nothing shows it
  const q = page();
  q.host.pty.attach(1, () => {})();
  q.host._forget(1);
  assert.equal(q.calls.length, 1);
});

test('an int beyond 2^53 goes back to the host as its digits', () => {
  const p = page('Win32');
  let got = null;
  p.host.handle = r => { got = r; };
  // what the host sends a page: JavaScript, a BigInt where a number would be rounded
  vm.runInContext('window.olhost._result({"out":{"node":[["btn",9007199254740993n,"root",0,0,"button"],["a",7,"root",0,1,"div"]]}})', p.context);
  const [big, small] = [got.out.node[0][1], got.out.node[1][1]];
  assert.equal(typeof big, 'bigint');
  assert.equal(String(big), '9007199254740993');
  assert.equal(small, 7);
  // the click on it: before, JSON.stringify threw on the BigInt and no tick was sent
  p.host.tick({ click: [['btn', big]], widget: [['a', small, 'n', 'v']] });
  // (and a page's first tick says it is the first)
  p.host.tick({});
  assert.deepEqual(p.calls, [
    ['__ol_tick', [{ click: [['btn', '9007199254740993']], widget: [['a', 7, 'n', 'v']] }, true]],
    ['__ol_tick', [{}, false]],
  ]);
});

test('a character typed with AltGr is that character, not a control key', () => {
  const p = page('Win32');
  const altgr = { ctrlKey: true, altKey: true, getModifierState: m => m === 'AltGraph' };
  p.key('@', altgr);
  p.key('{', altgr);
  p.key('c', { ctrlKey: true });             // ctrl+c stays ctrl+c
  p.key('b', { altKey: true });              // alt+b stays alt+b (not a Mac)
  p.key('ArrowLeft', { ctrlKey: true, altKey: true });
  assert.deepEqual(p.calls.map(c => c[1]), [
    [5, 'key', '@', 0, '@'],
    [5, 'key', '{', 0, '{'],
    [5, 'key', 'c', 4, 'c'],
    [5, 'key', 'b', 2, 'b'],
    [5, 'key', 'ArrowLeft', 6, ''],
  ]);
});

test('on a Mac, Option types a character; with a named key it is alt', () => {
  const p = page('MacIntel');
  p.key('@', { altKey: true });               // Option+L on a German keyboard
  p.key('|', { altKey: true, shiftKey: true });
  p.key('ArrowLeft', { altKey: true });       // a word back
  p.key('Backspace', { altKey: true });
  p.key('F5', { altKey: true });
  p.key('c', { ctrlKey: true });
  assert.deepEqual(p.calls.map(c => c[1]), [
    [5, 'key', '@', 0, '@'],
    [5, 'key', '|', 1, '|'],
    [5, 'key', 'ArrowLeft', 2, ''],
    [5, 'key', 'Backspace', 2, ''],
    [5, 'key', 'F5', 2, 'F5'],
    [5, 'key', 'c', 4, 'c'],
  ]);
});
