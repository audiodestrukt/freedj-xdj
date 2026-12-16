// Tests for the WebHID installer (web/installer/installer.js) and the payload
// files it serves. Node's own test runner, no dependencies, no deck:
//
//   node --test host/test_web_installer.mjs        (or: make test-web)
//
// Static checks tie the per-deck constants together: DECKS in installer.js,
// host/payloads/Makefile and fastload.c, web/publish.sh, the committed
// fw/**/fastload.bin and takeover.bin (their literal addresses), manifests.
//
// Behaviour checks run the page unmodified in a vm context (stub DOM and
// WebHID) against a simulated deck: stock's HID shell ($CDJ, ?V, BR, LW, GD)
// over sparse RAM, both USB controllers' registers, the fast loader (it
// receives the stream and hashes it like fastload.c, but only if the binary
// written is linked for this deck and reads its HID controller, else it
// crashes or hears nothing, as on hardware), the takeover, and FreeDJ's own
// shell (FL/GO). The deck models carry what the real decks showed: on an
// XDJ-700 (freedj-xdj#1) the HID shell is on USB1 and stock dies once the
// image lands in its RAM at 0x14000000..0x14A00000.
// Page time runs 25x faster than real time, so its 5 s and 2 s timeouts cost
// a fraction of that here.
import {test, describe} from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import {fileURLToPath} from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const WEB = path.join(ROOT, 'web/installer');
const read = p => fs.readFileSync(path.join(ROOT, p));
const SRC = read('web/installer/installer.js').toString();

// Every test gets 20 s: a page that hangs (a write that never times out) fails.
const it = (name, fn) => test(name, {timeout: 20000}, fn);
const P2 = a => (0xA0000000 | (a & 0x1FFFFFFF)) >>> 0;
const phys = a => (a & 0x1FFFFFFF) >>> 0;
const hex = (v, n = 8) => '0x' + (v >>> 0).toString(16).padStart(n, '0');
// Objects made inside the page's vm context are not deepEqual to ours.
const plain = x => JSON.parse(JSON.stringify(x));
const words = buf => { const o = []; for (let i = 0; i + 4 <= buf.length; i += 4) o.push(buf.readUInt32LE(i)); return o; };
const pad4 = b => { const n = (b.length + 3) & ~3; if (n === b.length) return b; const o = Buffer.alloc(n); b.copy(o); return o; };
// payloads/checksum.c / fastload.c's hash, written out again here.
const sum = buf => { let s = 0; const w = words(pad4(buf)); for (let i = 0; i < w.length; i++) s = ((((s << 5) | (s >>> 27)) >>> 0) + ((w[i] ^ i) >>> 0)) >>> 0; return s; };
const HDR = 0x4B4C4446, MAGIC = 0x4A444631, SENTINEL = 0xB5BBB9CE;
const FW = {
  mk2: {main: read('web/installer/fw/main.bin'), fastload: read('web/installer/fw/fastload.bin'), takeover: read('web/installer/fw/takeover.bin'),
        manifest: JSON.parse(read('web/installer/fw/manifest.json'))},
  x700: {main: read('web/installer/fw/xdj700/main.bin'), fastload: read('web/installer/fw/xdj700/fastload.bin'), takeover: read('web/installer/fw/xdj700/takeover.bin'),
         dspregs: read('web/installer/fw/xdj700/dspregs.bin'), peek: read('web/installer/fw/xdj700/peek.bin'),
         manifest: JSON.parse(read('web/installer/fw/xdj700/manifest.json'))},
};

// ---------------------------------------------------------------- the deck

// USB controller registers as the decks showed them (?probe on an XDJ-700;
// the MK2's USB0 is the same kind of function controller). Unlisted: 0.
const FUNCTION_REGS = {0x00: 0x0411, 0x04: 0x0501, 0x08: 0x0002, 0x20: 0x0820, 0x22: 0x8000, 0x28: 0x0807, 0x2A: 0x8014,
  0x2C: 0x0800, 0x30: 0x9f00, 0x36: 0x0040, 0x3A: 0x0081, 0x40: 0x60b0, 0x42: 0x4000, 0x46: 0x0020, 0x50: 0x0013,
  0x5E: 0x0040, 0x60: 0x0005, 0x64: 0x0007, 0x78: 0x8000, 0x7A: 0x0001, 0x7C: 0x0041};
const FUNCTION_PIPES = {5: {0x68: 0x0000, 0x6A: 0x0004, 0x6C: 0x0040}, 6: {0x68: 0x8006, 0x6A: 0x0004, 0x6C: 0x0040},
  7: {0x68: 0x8017, 0x6A: 0x0005, 0x6C: 0x0014}};
const HOST_REGS = {0x00: 0x04e1, 0x04: 0x0400, 0x30: 0x0700, 0x32: 0x4030, 0x36: 0x03ff, 0x38: 0x03ff, 0x3A: 0x03ff,
  0x40: 0x0080, 0x42: 0x1000, 0x5E: 0x0040, 0x60: 0x0040, 0x64: 0x0005};
const HOST_PIPES = Object.fromEntries([...Array(9)].map((_, i) => [i + 1, {0x6A: 0x0048, 0x6C: 0x0040}]));

const MODELS = {
  xdj1000mk2: {pid: 0x0011, version: '1.45', gdSlot: 0x08088be4, gdOriginal: 0x09249376, code: 0x08080B00, params: 0x08080A00,
    mbox: 0x08080F00, gap: [0x08080A00, 0x08080F84], hid: 0xA4D80000, live: [],
    usb: {0xA4D8: [FUNCTION_REGS, FUNCTION_PIPES], 0xA4D9: [{}, {}]},
    // stock fills unused DRAM with 0xAA (host/payloads/scan.c)
    fill: p => (p >= 0x09400000 && p < 0x0A400000) || (p >= 0x14000000 && p < 0x15000000) ? 0xAA : p < 0x09400000 ? 0x5C : 0x00},
  xdj700: {pid: 0x0008, version: '1.15', gdSlot: 0x0806dd40, gdOriginal: 0x08b2b34c, code: 0x080f4500, params: 0x080f4400,
    mbox: 0x080f4900, gap: [0x080f43b4, 0x08100000], hid: 0xA4D90000, live: [[0x14000000, 0x14A00000]],
    usb: {0xA4D8: [HOST_REGS, HOST_PIPES], 0xA4D9: [FUNCTION_REGS, FUNCTION_PIPES]},
    // no 0xAA: data, and zeroed blocks (in use or not); 0x09500000.. is zeros
    fill: p => p < 0x09500000 ? 0x37 : 0x00},
};

// Written bytes in 64 KB pages (with a written-flag per byte), not a Map entry
// per byte: an install writes ~870 KB, and a Map that size makes GC pauses
// longer than the page's 2 s reply wait at 25x (80 ms).
class SparseMem {
  constructor() { this.pages = new Map(); }
  page(p, make) {
    let pg = this.pages.get(p >>> 16);
    if (!pg && make) this.pages.set(p >>> 16, pg = {v: new Uint8Array(0x10000), w: new Uint8Array(0x10000)});
    return pg;
  }
  has(p) { const pg = this.page(p); return !!pg && pg.w[p & 0xFFFF] === 1; }
  get(p) { return this.page(p).v[p & 0xFFFF]; }
  set(p, b) { const pg = this.page(p, true); pg.v[p & 0xFFFF] = b; pg.w[p & 0xFFFF] = 1; }
}

class SimDeck {
  // opts: stock (FREEDJ for FreeDJ already running, or another ?V), corrupt
  // (flip a byte in the stream), gapDirty, pipeselResets (stock reselects its
  // reply pipe after every reply, as the XDJ-700 did), dsp / sh (register
  // values the diagnostics' payloads read: {address: word}).
  constructor(model, opts = {}) {
    this.m = MODELS[model]; this.opts = opts;
    this.mem = new SparseMem(); this.regs = {}; this.pipes = {};
    for (const [hi, [r, p]] of Object.entries(this.m.usb)) {
      this.regs[hi] = {...r}; this.pipes[hi] = JSON.parse(JSON.stringify(p));
    }
    this.state = opts.stock === 'FREEDJ' ? 'freedj' : 'stock';
    this.cmds = []; this.lw = []; this.reports = 0; this.staged = []; this.boot = null; this.go = null; this.results = [];
    this.acceptedWhileDead = 0; this.payloads = [];
    this.wr32(this.m.gdSlot, this.m.gdOriginal);
    if (opts.gapDirty) this.mem.set(phys(this.m.params) + 8, 0x00);
    this.dev = new EventTarget();
    Object.assign(this.dev, {opened: false, productName: `${model} HID`, vendorId: 0x2B73, productId: this.m.pid,
      collections: [{outputReports: [{reportId: 0}]}],
      open: async () => { this.dev.opened = true; }, close: async () => { this.dev.opened = false; },
      sendReport: (id, data) => this.sendReport(data)});
  }
  isReg(p) { return p >= 0x04D80000 && p < 0x04DA0000; }
  rd(a) {
    const p = phys(a);
    if (this.isReg(p)) {
      const hi = (P2(p) >>> 16).toString(10), o = p & 0xFFFE, sel = (this.regs[hi][0x64] || 0) & 0xF;
      const v = o >= 0x68 && o < 0x70 ? ((this.pipes[hi][sel] || {})[o] || 0) : (this.regs[hi][o] || 0);
      return p & 1 ? v & 0xFF : v >> 8;
    }
    if (this.mem.has(p)) return this.mem.get(p);
    if (p >= this.m.gap[0] && p < this.m.gap[1]) return 0xFF;
    return this.m.fill(p);
  }
  rd32(a) { return (this.rd(a) | this.rd(a + 1) << 8 | this.rd(a + 2) << 16 | this.rd(a + 3) << 24) >>> 0; }
  wr32(a, v) { for (let i = 0; i < 4; i++) this.mem.set(phys(a) + i, (v >>> (8 * i)) & 0xFF); }
  bytes(a, n) { const o = Buffer.alloc(n); for (let i = 0; i < n; i++) o[i] = this.rd(a + i); return o; }
  reply(s) {
    setImmediate(() => {
      const b = new Uint8Array(64); b.set(new TextEncoder().encode(s + '\r\n'));
      const e = new Event('inputreport'); e.data = new DataView(b.buffer); this.dev.dispatchEvent(e);
    });
  }
  // A dead deck's controller takes one more report into its buffer, then NAKs
  // for good: the browser's write never settles.
  async sendReport(data) {
    this.reports++;
    if (this.state === 'dead' && this.acceptedWhileDead++ > 0) return new Promise(() => {});
    if (this.state === 'dead') return;
    const u8 = new Uint8Array(data);
    if (this.state === 'loader') return this.loaderPacket(u8);
    if (this.state === 'fl') return this.flPacket(u8);
    let n = u8.length; while (n && !u8[n - 1]) n--;
    const cmd = String.fromCharCode(...u8.subarray(0, n)).replace(/\r$/, '');
    this.cmds.push(cmd);
    this.state === 'freedj' ? this.freedjCommand(cmd) : this.stockCommand(cmd);
    if (this.opts.pipeselResets) this.regs[this.m.hid >>> 16][0x64] = 7;
  }
  stockCommand(cmd) {
    let m;
    if (cmd === '$CDJ') return this.reply('Welcome');
    if (cmd === '?V') return this.reply(this.opts.stock || this.m.version);
    if (cmd === 'GD') return this.gd();
    if ((m = cmd.match(/^([0-9a-f]+),([0-9a-f]+)(BR|LW)$/))) {
      const a = parseInt(m[1], 16) >>> 0, v = parseInt(m[2], 16) >>> 0;
      if (m[3] === 'BR') return this.reply([...this.bytes(a, v + 1)].map(x => x.toString(16).padStart(2, '0')).join(' ') + ' ');
      this.lw.push([a, v]);
      if (this.isReg(phys(a))) {
        if ((phys(a) & 0xFFFF) !== 0x64) throw new Error(`sim: LW to a USB register other than PIPESEL: ${cmd}`);
        this.regs[(P2(a) >>> 16).toString(10)][0x64] = v >>> 16;     // the high half lands on 0x64
      } else this.wr32(a, v);
      return this.reply('R');
    }
    this.reply('?');
  }
  gd() {
    const t = this.rd32(this.m.gdSlot);
    if (t === this.m.gdOriginal) return;
    if (t === P2(0x14900000)) {                              // the takeover
      const src = this.rd32(0x148FFF00), len = this.rd32(0x148FFF04);
      this.boot = {src, len, takeover: this.bytes(0x14900000, this.opts.takeoverLen || 180), image: this.bytes(src, len)};
      this.state = 'booted';
      return;
    }
    // The diagnostics' payloads (?dsp, ?panel), run in place: each reads the
    // registers listed at params+0x200 (32-bit; dspregs through the DSP's host
    // port), puts the words at +0x380 and 'DSPR' at +0x500.
    for (const [kind, bin] of [['dspregs', FW.x700.dspregs], ['peek', FW.x700.peek]]) {
      if (t === P2(this.m.code) && this.bytes(t, bin.length).equals(bin)) return this.payload(kind);
    }
    // The fast loader, if it is one for this deck: position-dependent, so its
    // literals must name this deck's params, mailbox and its own code; it
    // polls one USB controller's BRDYSTS.
    const w = new Set(); for (let o = 0; o < 0x300; o += 4) w.add(this.rd32(t + o));
    const linked = t === P2(this.m.code) && w.has(P2(this.m.params)) && w.has(P2(this.m.mbox)) &&
                   [...w].some(x => x > t && x < t + 0x300);
    if (!linked) { this.state = 'dead'; this.crash = `GD jumped to ${hex(t)}: not a loader linked there`; return; }
    if (!w.has((this.m.hid | 0x46) >>> 0)) {                 // runs, never sees a packet: idle timeout
      this.loaderResult(0, 0, 0, 2); return;
    }
    this.state = 'loader';
    this.L = {dst: this.rd32(this.m.params), n: this.rd32(this.m.params + 4), got: 0, skipped: 0, hdr: false};
  }
  dspReg(a) { return (this.opts.dsp || {})[a] ?? (Math.imul(a, 0x9E3779B1) >>> 0); }
  shReg(a) { return (this.opts.sh || {})[a] ?? 0; }
  payload(kind) {
    const P = this.m.params, n = Math.min(this.rd32(P), 96);
    for (let i = 0; i < n; i++) {
      const a = this.rd32(P + 0x200 + 4 * i);
      this.wr32(P + 0x380 + 4 * i, kind === 'dspregs' ? this.dspReg(a) : this.shReg(a));
    }
    this.wr32(P + 0x500, 0x52505344);
    this.payloads.push(kind);
  }
  loaderPacket(u8) {
    const L = this.L, dv = new DataView(u8.buffer, u8.byteOffset, 64);
    if (!L.hdr) {
      if (dv.getUint32(0, true) === HDR && dv.getUint32(4, true) === HDR) {
        if (dv.getUint32(8, true) !== L.dst || dv.getUint32(12, true) !== L.n) return this.loaderDone(3);
        L.hdr = true;
      } else L.skipped++;
      return;
    }
    const want = Math.min(64, L.n - L.got);
    for (let i = 0; i < want; i++) this.mem.set(phys(L.dst) + L.got + i, u8[i] ^ (this.opts.corrupt && L.got === 64 && i === 5 ? 1 : 0));
    L.got += want;
    if (L.got >= L.n) this.loaderDone(1);
  }
  loaderDone(status) {
    const L = this.L;
    this.staged.push([phys(L.dst), L.got]);
    this.loaderResult(L.got, sum(this.bytes(L.dst, L.got)), L.skipped, status);
    const lo = phys(L.dst), hi = lo + L.got;
    if (this.m.live.some(([a, b]) => lo < b && hi > a)) { this.state = 'dead'; this.crash = `stock's RAM at ${hex(lo)} overwritten`; }
  }
  loaderResult(got, h, skipped, status) {
    const P = this.m.params;
    this.wr32(P + 12, got); this.wr32(P + 16, h); this.wr32(P + 20, skipped); this.wr32(P + 24, status);
    this.wr32(this.m.mbox, MAGIC);
    this.results.push({got, h, skipped, status});
    this.state = 'stock';
  }
  // FreeDJ's own shell (host/xdj_freedj.py): FL streams raw reports, GO jumps.
  freedjCommand(cmd) {
    let m;
    if (cmd === '$CDJ') return this.reply('Welcome');
    if (cmd === '?V') return this.reply('FREEDJ');
    if ((m = cmd.match(/^([0-9a-f]+),([0-9a-f]+)FL$/))) {
      this.F = {dst: parseInt(m[1], 16) >>> 0, n: parseInt(m[2], 16), got: 0}; this.state = 'fl'; return this.reply('FL go');
    }
    if ((m = cmd.match(/^([0-9a-f]+),([0-9a-f]+)LW$/))) { this.wr32(parseInt(m[1], 16), parseInt(m[2], 16)); return this.reply('R'); }
    if ((m = cmd.match(/^([0-9a-f]+)DR$/))) return this.reply(this.dspReg(parseInt(m[1], 16) >>> 0).toString(16).padStart(8, '0'));
    if ((m = cmd.match(/^([0-9a-f]+)GO$/))) { this.go = {to: parseInt(m[1], 16) >>> 0, src: this.rd32(0x148FFF00), len: this.rd32(0x148FFF04)}; return; }
    this.reply('?');
  }
  flPacket(u8) {
    const F = this.F, want = Math.min(64, F.n - F.got);
    for (let i = 0; i < want; i++) this.mem.set(phys(F.dst) + F.got + i, u8[i]);
    F.got += want;
    if (F.got >= F.n) { this.state = 'freedj'; this.reply(`FL ${sum(this.bytes(F.dst, F.n)).toString(16).padStart(8, '0')}`); }
  }
  // Every LW the page sent into [lo, hi) (physical).
  writesIn(lo, hi) { return this.lw.filter(([a]) => phys(a) >= lo && phys(a) < hi); }
}

// ---------------------------------------------------------------- the page

const K = 25;
function page({search = '', deck = null, select = '', files = {}, hid = true} = {}) {
  const t0 = performance.now(), logs = [], els = {}, filters = [], hidL = {};
  const el = id => els[id] ??= {
    id, value: '', hidden: true, disabled: false, style: {}, scrollTop: 0, listeners: {}, _t: '',
    get textContent() { return this._t; }, set textContent(v) { this._t = v; if (id === 'log') logs.length = 0; },
    appendChild(c) { logs.push({text: c.textContent, cls: c.className || ''}); },
    addEventListener(t, f) { (this.listeners[t] ??= []).push(f); },
  };
  el('deck').value = select;
  const resp = buf => buf === null
    ? {ok: false, status: 404, json: async () => { throw new Error('404'); }, arrayBuffer: async () => { throw new Error('404'); }}
    : {ok: true, status: 200, json: async () => JSON.parse(buf.toString()),
       arrayBuffer: async () => buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.length)};
  const fetchStub = async url => {
    const rel = String(url).split('?')[0];
    if (rel in files) return resp(files[rel]);
    const p = path.join(WEB, rel);
    return resp(fs.existsSync(p) ? fs.readFileSync(p) : null);
  };
  let onLoad;
  const navigator = hid ? {hid: {
    async requestDevice({filters: f}) {
      filters.push(f);
      return deck && f.some(x => x.vendorId === 0x2B73 && (x.productId === undefined || x.productId === deck.m.pid)) ? [deck.dev] : [];
    },
    addEventListener(t, f) { (hidL[t] ??= []).push(f); },
    removeEventListener(t, f) { hidL[t] = (hidL[t] || []).filter(x => x !== f); },
  }} : {};
  const ctx = vm.createContext({
    location: {search}, navigator, console: {log() {}, warn() {}, error() {}},
    document: {getElementById: el, createElement: () => ({textContent: '', className: ''})},
    window: {addEventListener: (t, f) => { if (t === 'DOMContentLoaded') onLoad = f; }},
    performance: {now: () => (performance.now() - t0) * K},
    setTimeout: (f, ms = 0) => setTimeout(f, ms / K), clearTimeout,
    TextEncoder, URLSearchParams, fetch: fetchStub,
  });
  vm.runInContext(SRC, ctx, {filename: 'installer.js'});
  const self = {
    g: expr => vm.runInContext(expr, ctx), logs, el, filters, hidL,
    text: () => logs.map(l => l.text).join('\n'),
    stopped: () => (logs.find(l => l.text.startsWith('stopped: ')) || {text: ''}).text,
    async load() { await onLoad(); return self; },
    async click() { await onLoad(); for (const f of el('go').listeners.click || []) await f(); return self; },
  };
  return self;
}
const run = async (model, {search = '', select = '', files, deckOpts} = {}) => {
  const deck = new SimDeck(model, deckOpts);
  const p = await page({search, deck, select, files}).click();
  return {deck, p, t: p.text()};
};

// ---------------------------------------------------------------- static

describe('payloads and per-deck constants', () => {
  const p = page();
  const DECKS = p.g('DECKS');
  const [STAGE, TAKEOVER, ARGS] = [p.g('STAGE'), p.g('TAKEOVER'), p.g('ARGS')];
  const make = read('host/payloads/Makefile').toString();
  const fastloadC = read('host/payloads/fastload.c').toString();
  const publish = read('web/publish.sh').toString();
  // fastload.c's defaults are the MK2 build; the Makefile's -D flags the XDJ-700's.
  // Missing pieces parse as NaN and fail the tests that need them, by name.
  const num = m => m ? parseInt(m[1], 16) : NaN;
  const def = n => num(fastloadC.match(new RegExp(`#define ${n}\\s+(0x[0-9A-Fa-f]+)u`)));
  const rule = make.match(/^fastload_xdj700\.elf:[^\n]*\n((?:\t[^\n]*\n)+)/m)?.[1] || '';
  const flag = n => num(rule.match(new RegExp(`-D${n}=(0x[0-9A-Fa-f]+)u?`)));
  const builds = {
    xdj1000mk2: {bin: FW.mk2.fastload, params: def('FL_PARAMS'), mbox: def('FL_MBOX'), usb: def('FL_USB'),
                 text: num(make.match(/fastload\.elf[^\n]*\n\t[^\n]*-Ttext=(0x[0-9A-Fa-f]+)/))},
    xdj700: {bin: FW.x700.fastload, params: flag('FL_PARAMS'), mbox: flag('FL_MBOX'), usb: flag('FL_USB'),
             text: num(rule.match(/-Ttext=(0x[0-9A-Fa-f]+)/))},
  };

  it('the Makefile builds an XDJ-700 fast loader with its own addresses and USB controller', () => {
    assert.ok(rule, 'no fastload_xdj700.elf rule in host/payloads/Makefile');
    for (const k of ['params', 'mbox', 'usb', 'text']) assert.ok(Number.isFinite(builds.xdj700[k]), `fastload_xdj700: no ${k} in the rule`);
    for (const k of ['params', 'mbox', 'usb']) assert.ok(Number.isFinite(builds.xdj1000mk2[k]), `fastload.c: no FL_${k === 'mbox' ? 'MBOX' : k.toUpperCase()} default`);
    assert.ok(Number.isFinite(builds.xdj1000mk2.text), 'Makefile: no link address for fastload.elf');
    assert.equal(builds.xdj700.usb, 0xA4D90000, 'the XDJ-700 HID shell is on USB1');
    assert.equal(builds.xdj1000mk2.usb, 0xA4D80000, 'the MK2 HID shell is on USB0');
  });

  for (const [key, b] of Object.entries(builds)) {
    it(`${key}: the loader build matches DECKS (params, mailbox, code address)`, () => {
      const cfg = DECKS[key];
      assert.equal(b.params, P2(cfg.params), 'params');
      assert.equal(b.mbox, P2(cfg.mbox), 'mailbox');
      assert.equal(b.text, P2(cfg.code), 'link address');
    });
    it(`${key}: the committed fastload.bin is linked for this deck and reads its HID controller`, () => {
      const cfg = DECKS[key], w = new Set(words(b.bin)), code = P2(cfg.code);
      assert.ok(w.has(P2(cfg.params)), `no params literal ${hex(P2(cfg.params))}`);
      assert.ok(w.has(P2(cfg.mbox)), `no mailbox literal ${hex(P2(cfg.mbox))}`);
      assert.ok([...w].some(x => x > code && x < code + b.bin.length), 'no call into its own code: linked elsewhere');
      for (const o of [0x2C, 0x2E, 0x46, 0x120]) assert.ok(w.has((b.usb | o) >>> 0), `no USB register ${hex(b.usb | o)}`);
      const otherKey = Object.keys(builds).find(k => k !== key), other = DECKS[otherKey];
      for (const x of w) {
        assert.ok(!(x >= P2(other.gapLo) && x < P2(other.gapHi)), `${hex(x)} points into the ${otherKey} scratch gap`);
        assert.ok((x >>> 16) !== (builds[otherKey].usb >>> 16), `${hex(x)} is a register of the ${otherKey} HID controller`);
      }
    });
    it(`${key}: the loader, its parameters and mailbox fit the scratch gap the page saves`, () => {
      const cfg = DECKS[key];
      assert.ok(cfg.gapLo <= cfg.params && cfg.params + 28 <= cfg.code, 'P[0..6] before the code');
      assert.ok(cfg.code + b.bin.length <= cfg.mbox, 'code ends before the mailbox');
      assert.ok(cfg.mbox + 4 <= cfg.gapHi, 'mailbox inside the saved gap');
    });
  }

  it('the XDJ-700 loader is the MK2 build relocated: only addresses and the USB controller differ', () => {
    const a = words(FW.mk2.fastload), x = words(FW.x700.fastload);
    assert.equal(x.length, a.length);
    const delta = DECKS.xdj700.code - DECKS.xdj1000mk2.code;
    let moved = 0, usb = 0;
    for (let i = 0; i < a.length; i++) {
      if (a[i] === x[i]) continue;
      if (a[i] >= P2(DECKS.xdj1000mk2.gapLo) && a[i] < P2(DECKS.xdj1000mk2.gapHi)) { assert.equal(x[i], (a[i] + delta) >>> 0, `word ${i}`); moved++; }
      else if ((a[i] >>> 16) === 0xA4D8) { assert.equal(x[i], (a[i] + 0x10000) >>> 0, `word ${i}`); usb++; }
      else assert.fail(`word ${i}: ${hex(a[i])} -> ${hex(x[i])} is neither an address nor a USB register`);
    }
    assert.ok(moved > 0 && usb > 0, `${moved} addresses, ${usb} USB registers changed`);
  });

  it('takeover.bin is the same for both decks and reads its args where the page writes them', () => {
    assert.ok(FW.mk2.takeover.equals(FW.x700.takeover));
    assert.ok(words(FW.mk2.takeover).includes(P2(ARGS)), `no ARGS literal ${hex(P2(ARGS))}`);
    const t = make.match(/^takeover\.elf:[^\n]*\n\t[^\n]*-Ttext=(0x[0-9A-Fa-f]+)/m);
    assert.equal(parseInt(t[1], 16), P2(TAKEOVER), 'linked at TAKEOVER');
    assert.ok(ARGS + 8 <= TAKEOVER);
  });

  for (const [name, fw] of Object.entries(FW)) {
    it(`${name}: the manifest describes the image served`, () => {
      assert.equal(fw.manifest.image_bytes, pad4(fw.main).length);
      assert.equal(fw.manifest.image_hash, sum(fw.main));
      assert.equal(p.g('hostSum')(new Uint8Array(pad4(fw.main))), fw.manifest.image_hash, 'the page computes the same hash');
    });
  }

  it('publish.sh builds each deck\'s own loader and puts it in that deck\'s folder', () => {
    assert.match(publish, /make[^\n]*fastload_xdj700\.bin/);
    assert.doesNotMatch(publish, /cp [^\n]*host\/payloads\/fastload\.bin[^\n]*"\$fw\/"/, 'one loader copied into every folder');
    for (const [key, cfg] of Object.entries(DECKS)) {
      const m = publish.match(new RegExp(`^emit ${key}\\s+(\\S+)\\s+(\\S+)\\s+(\\S+)`, 'm'));
      assert.ok(m, `no emit line for ${key}`);
      assert.equal(m[1], cfg.fwdir); assert.equal(m[2], cfg.stockVersion);
      assert.equal(m[3], key === 'xdj1000mk2' ? 'fastload.bin' : `fastload_${key}.bin`);
    }
    assert.match(publish, /cp host\/payloads\/\$loader "\$fw\/fastload\.bin"/);
  });

  it('each deck stages its image clear of the takeover, its args, and the image\'s final home', () => {
    for (const [key, cfg] of Object.entries(DECKS)) {
      const fw = key === 'xdj700' ? FW.x700 : FW.mk2, len = pad4(fw.main).length;
      const s = p.g('stageFor')(cfg, len, fw.takeover.length);
      assert.equal(s, cfg.stage || STAGE);
      assert.ok(s + len <= ARGS || s >= TAKEOVER + fw.takeover.length, `${key}: overlaps ARGS/TAKEOVER`);
      assert.ok(s >= 0x08000000 + len, `${key}: overlaps the image's final home at 0x08000000`);
      assert.ok(s + len <= cfg.gapLo || s >= cfg.gapHi, `${key}: overlaps the scratch gap`);
    }
    assert.equal(DECKS.xdj700.stage, 0x0A000000, 'the XDJ-700 staging that worked on a real deck');
    assert.equal(DECKS.xdj1000mk2.stage, undefined, 'the MK2 keeps STAGE');
    assert.equal(STAGE, 0x14800000);
  });

  it('?stage= accepts main DRAM and the 0x14000000 range, and refuses anything else', () => {
    const cfg = DECKS.xdj700, len = 871644, tl = 180;
    const at = q => page({search: `?stage=${q}`}).g('stageFor')(cfg, len, tl);
    assert.equal(at('0x0a000000'), 0x0A000000);
    assert.equal(at('0x08200000'), 0x08200000);
    assert.equal(at('0x14000000'), 0x14000000);
    assert.equal(at('0x0f000000'), 0x0F000000);
    assert.equal(at('0x14f00000'), 0x14F00000, 'fits below 0x15000000');
    for (const bad of ['zz', '0x08100000', '0x0a000002', '0x0fff0000', '0x14850000', '0x148fff00', '0x14fc0000', '0x20000000', '0x00001000'])
      assert.throws(() => at(bad), /\?stage=|staging at/, bad);
  });

  it('USB0/USB1 and the function-mode test match the controllers seen on the decks', () => {
    const isFunction = p.g('isFunction');
    assert.equal(p.g('USB0'), 0xA4D80000); assert.equal(p.g('USB1'), 0xA4D90000);
    assert.ok(isFunction(FUNCTION_REGS[0x00])); assert.ok(!isFunction(HOST_REGS[0x00])); assert.ok(!isFunction(0));
    assert.equal(p.g('pipeSel')(6), 0x00060000, 'PIPESEL takes the high half of an LW');
  });
});

// ---------------------------------------------------------------- behaviour

// Each flow runs on both decks: the XDJ-1000MK2 (the path proven on hardware)
// and the XDJ-700. What differs per deck is here.
const D = page().g('DECKS');
const DK = {
  xdj1000mk2: {fw: FW.mk2, dir: 'fw', stage: 0x14800000, experimental: false, other: 'xdj700', hid: 0xA4D80000, otherHid: 0xA4D90000},
  xdj700: {fw: FW.x700, dir: 'fw/xdj700', stage: 0x0A000000, experimental: true, other: 'xdj1000mk2', hid: 0xA4D90000, otherHid: 0xA4D80000},
};
const DECK_KEYS = Object.keys(DK);
const title = k => D[k].title;
const imgLen = k => pad4(DK[k].fw.main).length;
const gapClean = (deck, k) => deck.bytes(D[k].gapLo, D[k].gapHi - D[k].gapLo).every(b => b === 0xFF);
const regKey = base => (base >>> 16).toString(10);
// The loader with every register of its own HID controller moved to the other one.
const onOtherUsb = k => {
  const b = Buffer.from(DK[k].fw.fastload), from = DK[k].hid >>> 16, to = DK[k].otherHid >>> 16;
  for (let i = 0; i < b.length; i += 4) { const w = b.readUInt32LE(i); if ((w >>> 16) === from) b.writeUInt32LE(((to << 16) | (w & 0xFFFF)) >>> 0, i); }
  return b;
};

describe('takeover from stock', () => {
  for (const k of DECK_KEYS) {
    const T = title(k), cfg = D[k], {fw, dir, stage} = DK[k];

    it(`${T}, auto-detect: stages at ${hex(stage)}, verifies, hands over to the takeover`, async () => {
      const {deck, p, t} = await run(k);
      assert.match(t, /done: FreeDJ is starting/, t);
      assert.match(t, new RegExp(`staging the image at ${hex(stage)}`));
      assert.ok(deck.boot, 'the takeover never ran');
      assert.equal(deck.boot.src, P2(stage), 'takeover args: source');
      assert.equal(deck.boot.len, imgLen(k), 'takeover args: length');
      assert.equal(sum(deck.boot.image), fw.manifest.image_hash, 'the staged image');
      assert.ok(deck.boot.takeover.equals(fw.takeover), 'the takeover code');
      assert.deepEqual(deck.staged, [[stage, imgLen(k)]], 'one upload, to the staging address');
      assert.deepEqual(plain(p.filters[0]), [{vendorId: 0x2B73}], 'auto-detect lists any Pioneer deck');
      assert.ok(gapClean(deck, k), 'scratch gap restored');
      assert.equal(deck.rd32(cfg.gdSlot), P2(0x14900000), 'GD left pointing at the takeover');
      // The MK2 path is proven on hardware; the XDJ-700 one has worked on one deck.
      assert.equal(cfg.experimental, DK[k].experimental, 'experimental flag');
      DK[k].experimental ? assert.match(t, /EXPERIMENTAL takeover/) : assert.doesNotMatch(t, /EXPERIMENTAL/);
    });

    it(`${T}: memory writes stay in the scratch gap, the GD slot, the takeover and its args`, async () => {
      const {deck} = await run(k);
      const ok = [[cfg.gapLo, cfg.gapHi], [cfg.gdSlot, cfg.gdSlot + 4], [0x148FFF00, 0x148FFF08], [0x14900000, 0x14900000 + fw.takeover.length]];
      for (const [a] of deck.lw) assert.ok(ok.some(([lo, hi]) => phys(a) >= lo && phys(a) < hi), `LW to ${hex(a)}`);
      assert.deepEqual(deck.staged, [[stage, imgLen(k)]], 'the image only goes where the loader was told');
    });

    it(`${T} picked from the menu: the USB chooser filters to its product id ${hex(cfg.pid, 4)}`, async () => {
      const {p, t} = await run(k, {select: k});
      assert.deepEqual(plain(p.filters[0]), [{vendorId: 0x2B73, productId: cfg.pid}]);
      assert.match(t, /done: FreeDJ is starting/);
    });

    it(`${T} picked, but the other deck is plugged in: the chooser offers nothing, nothing is written`, async () => {
      const deck = new SimDeck(DK[k].other);
      const p = await page({deck, select: k}).click();
      assert.equal(p.stopped(), 'stopped: no deck chosen');
      assert.equal(deck.cmds.length, 0);
    });

    it(`${T} picked on another stock version: forced, but the scratch-gap check still guards`, async () => {
      const ok = await run(k, {select: k, deckOpts: {stock: '0.99'}});
      assert.match(ok.t, /done: FreeDJ is starting/, 'a forced pick installs when the deck looks as expected');
      const {deck, p} = await run(k, {select: k, deckOpts: {stock: '0.99', gapDirty: true}});
      assert.match(p.stopped(), new RegExp(`not as stock ${cfg.stockVersion.replace('.', '\\.')} leaves it`));
      assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
    });

    it(`${T} with the ${title(DK[k].other)}'s loader: the deck crashes on GD and the page says where`, async () => {
      const {deck, p} = await run(k, {files: {[`${dir}/fastload.bin`]: DK[DK[k].other].fw.fastload}});
      assert.match(deck.crash, /not a loader linked there/);
      assert.match(p.stopped(), /padding report \d+ of 150 after GD: the deck stopped taking USB writes once GD ran/, p.stopped());
      assert.ok(!deck.boot);
    });

    it(`${T} with a loader polling the other USB controller: stock keeps answering, GD is restored`, async () => {
      const {deck, p, t} = await run(k, {files: {[`${dir}/fastload.bin`]: onOtherUsb(k)}});
      assert.match(p.stopped(), /stock still answers after GD \(\d+ replies\): the loader did not take the pipe; no data sent/);
      assert.match(t, /loader mailbox 0x4a444631 \(it ran and reported\); got 0, skipped 0 packets, status idle timeout/);
      assert.equal(deck.rd32(cfg.gdSlot), cfg.gdOriginal, 'GD restored');
      assert.ok(gapClean(deck, k), 'scratch gap restored');
      assert.ok(!deck.boot);
    });

    it(`${T}: a corrupted transfer fails the hash; nothing runs, GD and the scratch gap are restored`, async () => {
      const {deck, p, t} = await run(k, {deckOpts: {corrupt: true}});
      assert.equal(p.stopped(), 'stopped: the upload did not verify; nothing was run');
      assert.match(t, /status ok; hash deck 0x[0-9a-f]{8}, ours 0x[0-9a-f]{8}/);
      assert.ok(!deck.boot);
      assert.equal(deck.rd32(cfg.gdSlot), cfg.gdOriginal);
      assert.ok(gapClean(deck, k));
      assert.equal(deck.writesIn(0x14900000, 0x14900100).length, 0, 'no takeover written');
    });

    it(`${T}: a scratch gap not as stock leaves it is refused before anything is written`, async () => {
      const {deck, p} = await run(k, {deckOpts: {gapDirty: true}});
      assert.match(p.stopped(), new RegExp(`the scratch area is not as stock ${cfg.stockVersion.replace('.', '\\.')} leaves it; stopping without changing anything`));
      assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
    });

    it(`${T}: ?stage= moves the staging, and a bad one is refused before anything is written`, async () => {
      const to = k === 'xdj700' ? 0x0B000000 : 0x14000000;
      const {deck, t} = await run(k, {search: `?stage=${hex(to)}`});
      assert.match(t, /done: FreeDJ is starting/, t);
      assert.deepEqual(deck.staged, [[to, imgLen(k)]]);
      assert.equal(deck.boot.src, P2(to), 'the takeover args follow it');
      const bad = await run(k, {search: '?stage=0x14850000'});
      assert.match(bad.p.stopped(), /would overlap the takeover code and its args/);
      assert.equal(bad.deck.lw.length, 0);
    });

    it(`${T}: firmware not published says so, writes nothing, and the build line leaves it out`, async () => {
      const deck = new SimDeck(k);
      const p = await page({deck, files: {[`${dir}/main.bin`]: null, [`${dir}/manifest.json`]: null}}).click();
      assert.equal(p.stopped(), `stopped: ${T} firmware is not published to this page yet (${dir}/)`);
      assert.doesNotMatch(p.el('build').textContent, new RegExp(`${T} `));
      assert.match(p.el('build').textContent, new RegExp(`^${title(DK[k].other)} [0-9a-f]{7}, built `));
      assert.equal(deck.lw.length, 0);
    });

    it(`${T}: an image that does not match its manifest is refused`, async () => {
      const bad = Buffer.from(fw.main); bad[100] ^= 0xFF;
      const {deck, p} = await run(k, {files: {[`${dir}/main.bin`]: bad}});
      assert.match(p.stopped(), /does not match the manifest/);
      assert.equal(deck.lw.length, 0);
    });
  }

  it('XDJ-700 staged in stock\'s RAM (?stage=0x14800000, the MK2\'s address): stock dies; the page stops in seconds and says so', async () => {
    const t0 = performance.now();
    const {deck, p, t} = await run('xdj700', {search: '?stage=0x14800000'});
    assert.equal(deck.crash, `stock's RAM at 0x14800000 overwritten`);
    assert.ok(!deck.boot, 'nothing was run');
    assert.match(p.stopped(), /no reply from the deck|timed out after 5 s/, p.stopped());
    assert.match(t, /restoring GD and the scratch area failed too \(USB write #\d+ failed \(Timeout: timed out after 5 s/);
    assert.match(t, /power-cycle the deck/);
    assert.match(t, /^at: phase "waiting for the loader to report"/m);
    assert.ok((performance.now() - t0) * K < 30000, 'gave up within 30 s of page time');
  });

  it('XDJ-700: nothing is written into stock\'s RAM at 0x14000000..0x148FFF00', async () => {
    const {deck} = await run('xdj700');
    assert.equal(deck.writesIn(0x14000000, 0x148FFF00).length, 0);
  });

  it('a stock version no deck matches: says what it answered and writes nothing', async () => {
    for (const k of DECK_KEYS) {
      const {deck, t} = await run(k, {deckOpts: {stock: '9.99'}});
      assert.match(t, /deck answers \?V -> "9\.99"/);
      assert.match(t, /nothing was written/);
      assert.equal(deck.lw.length, 0, k); assert.ok(!deck.cmds.includes('GD'), k);
    }
  });

  it('the build line lists both decks\' firmware', async () => {
    const p = await page().load();
    assert.match(p.el('build').textContent, /XDJ-1000MK2 [0-9a-f]{7}, built .* · XDJ-700 [0-9a-f]{7}, built /);
  });
});

describe('FreeDJ already running', () => {
  for (const k of DECK_KEYS) {
    const T = title(k), {fw} = DK[k];
    it(`${T}, auto-detect: cannot tell which deck, asks to pick one, writes nothing`, async () => {
      const {deck, p} = await run(k, {deckOpts: {stock: 'FREEDJ'}});
      assert.match(p.stopped(), /pick your deck from the menu/);
      assert.equal(deck.cmds.filter(c => /FL$|GO$|LW$/.test(c)).length, 0);
    });

    it(`${T} picked: reloads its own image and the takeover through FreeDJ's FL, then GO`, async () => {
      const {deck, t} = await run(k, {select: k, deckOpts: {stock: 'FREEDJ'}});
      assert.match(t, /done: FreeDJ is starting/, t);
      assert.deepEqual(deck.go, {to: P2(0x14900000), src: P2(0x14800000), len: imgLen(k)});
      assert.equal(sum(deck.bytes(0x14800000, imgLen(k))), fw.manifest.image_hash, `the ${T} image`);
      assert.ok(deck.bytes(0x14900000, fw.takeover.length).equals(fw.takeover), 'the takeover');
      assert.ok(!deck.cmds.includes('GD'), 'no stock commands');
    });
  }
});

describe('page and device', () => {
  it('no WebHID: the notice shows and the button is disabled', async () => {
    const p = await page({hid: false}).load();
    assert.equal(p.el('nohid').hidden, false);
    assert.equal(p.el('go').disabled, true);
  });

  it('the chooser closed without a deck: "no deck chosen"', async () => {
    const p = await page({deck: null}).click();
    assert.equal(p.stopped(), 'stopped: no deck chosen');
    assert.equal(p.el('go').disabled, false, 'the button is usable again');
  });

  for (const k of DECK_KEYS) {
    const T = title(k), cfg = D[k];
    it(`${T}: the log names the device and the page build first`, async () => {
      const {t} = await run(k);
      assert.match(t, new RegExp(`^device: "${k} HID" 0x2b73:${hex(cfg.pid, 4)}, 1 collection\\(s\\), output reports id 0$`, 'm'));
      assert.match(t, /^page: XDJ-1000MK2 [0-9a-f]{7}, built [0-9-]+ · XDJ-700 [0-9a-f]{7}, built [0-9-]+; /m);
    });

    it(`${T}: ?debug traces commands and replies, but not the ?V padding; without it, none`, async () => {
      const dbg = (await run(k, {search: '?debug'})).t, quiet = (await run(k)).t;
      assert.match(dbg, new RegExp(`^ {2}\\d+ ms > ${P2(cfg.code).toString(16)},[0-9a-f]+LW$`, 'm'), 'the loader written at its code address');
      assert.match(dbg, /^ {2}\d+ ms < "R\\r\\n"$/m);
      assert.doesNotMatch(dbg, /> \?V$/m);
      assert.doesNotMatch(quiet, / ms > /);
    });

    it(`${T}: every step is a timestamped line`, async () => {
      const {t} = await run(k);
      for (const s of ['checking the scratch area', 'saving the scratch area', 'writing the fast loader', 'writing the loader parameters',
                       'pointing GD at the loader', 'GD: starting the fast loader', 'streaming the image', 'waiting for the loader to report',
                       'writing the takeover code', 'handing the deck to FreeDJ'])
        assert.match(t, new RegExp(`^\\[\\d+\\.\\d s\\] ${s}`, 'm'), s);
    });
  }
});

describe('diagnostics', () => {
  it('?probe reads both controllers, finds USB1 in function mode on the XDJ-700, writes nothing', async () => {
    const {deck, t} = await run('xdj700', {search: '?probe'});
    assert.match(t, /USB probe of 0xa4d80000[\s\S]*SYSCFG 0x04e1: HOST mode/);
    assert.match(t, /USB probe of 0xa4d90000[\s\S]*SYSCFG 0x0411: FUNCTION mode/);
    assert.match(t, /device-mode controller\(s\): 0xa4d90000/);
    assert.match(t, /BRDY interrupts on pipes 6;/);
    assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
  });

  it('?probe on the XDJ-1000MK2 finds USB0 in function mode, writes nothing', async () => {
    const {deck, t} = await run('xdj1000mk2', {search: '?probe'});
    assert.match(t, /USB probe of 0xa4d80000[\s\S]*SYSCFG 0x0411: FUNCTION mode/);
    assert.match(t, /device-mode controller\(s\): 0xa4d80000$/m);
    assert.match(t, /probe done: nothing was written/);
    assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
  });

  for (const k of DECK_KEYS) {
    const T = title(k), {hid, otherHid} = DK[k];
    it(`${T}: ?probe=pipes selects each pipe on its function controller only, then restores PIPESEL`, async () => {
      const {deck, t} = await run(k, {search: '?probe=pipes'});
      assert.match(t, /pipe 6: PIPESEL 0x0006 CFG 0x8006 .* -> ep6 OUT intr/);
      assert.match(t, /pipe 7: PIPESEL 0x0007 CFG 0x8017 .* -> ep7 IN intr/);
      assert.match(t, /PIPESEL restored to 0x0007 \(was 0x0007\)/);
      assert.ok(deck.lw.length >= 10 && deck.lw.every(([a]) => a === ((hid | 0x64) >>> 0)), `only ${hex(hid)} PIPESEL written`);
      assert.equal(deck.regs[regKey(otherHid)][0x64], MODELS[k].usb[otherHid >>> 16][0][0x64], `${hex(otherHid)} untouched`);
    });
  }

  it('?probe=pipes where stock reselects its pipe (as the XDJ-700 did): stops after pipe 1 and restores', async () => {
    const {deck, p, t} = await run('xdj700', {search: '?probe=pipes', deckOpts: {pipeselResets: true}});
    assert.match(p.stopped(), /PIPESEL did not take the pipe number/);
    assert.match(t, /PIPESEL restored to 0x0007/);
    assert.equal(deck.lw.length, 2);
  });

  it('?probe and ?memtest refuse to run on FreeDJ', async () => {
    for (const k of DECK_KEYS) for (const search of ['?probe', '?memtest']) {
      const {deck, p} = await run(k, {search, select: k, deckOpts: {stock: 'FREEDJ'}});
      assert.match(p.stopped(), /power-cycle the deck first/, `${k} ${search}`);
      assert.equal(deck.lw.length, 0);
    }
  });

  it('?memtest samples the staging range read-only, then a 4 KB upload away from it, and restores', async () => {
    const {deck, t} = await run('xdj700', {search: '?memtest'});
    assert.match(t, /staging area samples: \d+× /);
    assert.match(t, /uploaded 4096 of 4096 bytes .* status ok/);
    assert.match(t, /after the loader returned, \?V -> "1\.15"/);
    assert.match(t, /test area restored \(reads 0xFF again\)/);
    assert.match(t, /memory test done/);
    assert.equal(deck.writesIn(0x14000000, 0x15000000).length, 0);
    assert.deepEqual(deck.staged, [[0x080f5000, 4096]]);
    assert.ok(deck.bytes(0x080f5000, 4096).every(b => b === 0xFF));
    assert.equal(deck.rd32(MODELS.xdj700.gdSlot), MODELS.xdj700.gdOriginal);
  });

  it('?memtest=long keeps the loader busy as long as the full image, with the same 4 KB', async () => {
    const {deck, t} = await run('xdj700', {search: '?memtest=long'});
    const filler = Math.ceil(pad4(FW.x700.main).length / 64);
    assert.match(t, new RegExp(`sending ${filler} filler reports first`));
    assert.match(t, /memory test done/);
    assert.equal(deck.results[0].skipped, 150 + 1 + filler, 'the loader skipped the padding and the filler');
  });

  // Its 4 KB test area (0x080f5000) is the 0xFF run after the XDJ-700's
  // scratch gap. On a deck where that address holds anything else it must
  // stop before writing; the simulated MK2 has data there.
  it('?memtest on the XDJ-1000MK2: its test area is not 0xFF, so it stops before writing anything', async () => {
    const {deck, p, t} = await run('xdj1000mk2', {search: '?memtest'});
    assert.match(t, /staging area samples: /, 'the read-only part ran');
    assert.match(p.stopped(), /0x080f5000 is not all 0xFF in live RAM: not using it for the test/);
    assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
  });

  it('?memtest=aa: no 0xAA on the XDJ-700 says so; on the MK2 it proposes a ?stage= inside the free run', async () => {
    const x = (await run('xdj700', {search: '?memtest=aa'})).t;
    assert.match(x, /no 0xAA samples at all in main DRAM/);
    const m = (await run('xdj1000mk2', {search: '?memtest=aa'})).t;
    const c = m.match(/candidate: try the install with \?stage=(0x[0-9a-f]+)/);
    assert.ok(c, m.slice(-400));
    const a = parseInt(c[1], 16);
    assert.ok(a >= 0x09400000 && a + 0x100000 <= 0x0A400000, `${c[1]} inside the 0xAA run`);
    assert.match(m, /^ {2}0x09400000 A{64}$/m, 'the map marks it');
  });
});

describe('diagnostics of the DSP, the panel and the ports (?dsp, ?panel, ?ports)', () => {
  const p = page(), cfg = p.g('DECKS').xdj700;
  const make = read('host/payloads/Makefile').toString(), publish = read('web/publish.sh').toString();
  const rule = make.match(/^dspregs_xdj700\.elf peek_xdj700\.elf: %_xdj700\.elf: %\.c\n((?:\t[^\n]*\n)+)/m)?.[1] || '';
  const fill = deck => { for (let a = cfg.gapLo; a < cfg.gapHi; a += 4) deck.wr32(a, (Math.imul(a, 0x01000193) ^ 0x5A5A5A5A) >>> 0); };
  const go = async (model, search, opts = {}) => {
    const deck = new SimDeck(model, opts); fill(deck);
    const before = deck.bytes(cfg.gapLo, cfg.gapHi - cfg.gapLo);
    const pg = await page({search, deck, select: opts.select || ''}).click();
    return {deck, p: pg, t: pg.text(), before};
  };
  // The page's writes: only the scratch gap and the GD slot, and both are back as they were.
  const restored = ({deck, before}) => {
    for (const [a] of deck.lw) assert.ok((phys(a) >= phys(cfg.gapLo) && phys(a) < phys(cfg.gapHi)) || phys(a) === phys(cfg.gdSlot), `LW to ${hex(a)}`);
    assert.equal(deck.rd32(cfg.gdSlot), cfg.gdOriginal, 'GD slot restored');
    assert.ok(deck.bytes(cfg.gapLo, cfg.gapHi - cfg.gapLo).equals(before), 'the scratch gap restored byte for byte');
  };

  it('the Makefile links both payloads at the XDJ-700\'s scratch gap, where the page puts them', () => {
    assert.ok(rule, 'no dspregs_xdj700 / peek_xdj700 rule in host/payloads/Makefile');
    assert.equal(parseInt(rule.match(/-DDR_BASE=(0x[0-9A-Fa-f]+)/)[1], 16), P2(cfg.params), 'DR_BASE is the params block');
    assert.equal(parseInt(rule.match(/-Ttext=(0x[0-9A-Fa-f]+)/)[1], 16), P2(cfg.code), 'linked at the code address');
  });

  it('the payloads fit: code under 256 bytes, tables for 96 words, all inside the gap; they name their tables and the DSP\'s host port', () => {
    for (const [name, bin] of [['dspregs', FW.x700.dspregs], ['peek', FW.x700.peek]]) {
      const w = new Set(words(pad4(bin)));
      assert.ok(bin.length <= 0x100, `${name}: ${bin.length} bytes, from code (params + 0x100) up to the tables (params + 0x200)`);
      assert.equal(cfg.code, cfg.params + 0x100);
      assert.ok(cfg.params + 0x504 <= cfg.gapHi, `${name}: its 'done' word inside the gap`);
      for (const [what, v] of [['the count', P2(cfg.params)], ['the address table', P2(cfg.params + 0x200)],
                               ['the done word', P2(cfg.params + 0x500)], ["'DSPR'", 0x52505344]])
        assert.ok(w.has(v), `${name}: no literal for ${what} (${hex(v)})`);
    }
    const w = new Set(words(pad4(FW.x700.dspregs)));
    assert.ok(w.has(0xB8040000) && w.has(0xB80C0000), 'dspregs: HPIA and the non-incrementing HPID');
  });

  it('publish.sh builds both payloads and puts them in the XDJ-700\'s folder', () => {
    assert.match(publish, /make -s -C host\/payloads [^\n]*dspregs_xdj700\.bin[^\n]*peek_xdj700\.bin/);
    assert.match(publish, /cp host\/payloads\/dspregs_xdj700\.bin web\/installer\/fw\/xdj700\/dspregs\.bin/);
    assert.match(publish, /cp host\/payloads\/peek_xdj700\.bin web\/installer\/fw\/xdj700\/peek\.bin/);
  });

  it('?dsp on stock 1.15: one GD runs dspregs, every register prints with the word it read, gap and GD restored', async () => {
    const r = await go('xdj700', '?dsp', {dsp: {0x01d04044: 0x00001f00, 0x01d040a8: 0x000180f0}});
    assert.match(r.t, /--- DSP registers \(1\.15\) ---/, r.t.slice(-400));
    assert.match(r.t, /^McASP1 GBLCTL +01d04044 {2}0x00001f00$/m);
    assert.match(r.t, /^McASP1 XFMT +01d040a8 {2}0x000180f0$/m);
    const rows = r.t.match(/^.{20} [0-9a-f]{8} {2}0x[0-9a-f]{8}$/gm) || [];
    assert.ok(rows.length > 60 && rows.length <= 96, `${rows.length} registers, at most the payload's 96`);
    for (const row of rows) {
      const [, a, v] = row.match(/ ([0-9a-f]{8}) {2}0x([0-9a-f]{8})$/);
      assert.equal(parseInt(v, 16), r.deck.dspReg(parseInt(a, 16)), row);
    }
    assert.deepEqual(r.deck.payloads, ['dspregs']); assert.equal(r.deck.cmds.filter(c => c === 'GD').length, 1);
    assert.match(r.t, /the scratch area and GD are back as they were/);
    restored(r);
  });

  it('?dsp under FreeDJ reads through its shell\'s DR: no GD, no writes', async () => {
    for (const k of DECK_KEYS) {
      const r = await go(k, '?dsp', {stock: 'FREEDJ', select: k});
      assert.match(r.t, /--- DSP registers \(FREEDJ\) ---/, `${k}: ${r.t.slice(-300)}`);
      assert.match(r.t, new RegExp(`^PSC1 MDSTAT McASP1 +01e27820 {2}${hex(r.deck.dspReg(0x01e27820))}$`, 'm'));
      assert.ok(!r.deck.cmds.includes('GD'), k); assert.equal(r.deck.cmds.filter(c => /LW$|FL$|GO$/.test(c)).length, 0, k);
    }
  });

  it('?dsp under the XDJ-1000MK2\'s stock refuses: its payload is built for the XDJ-700, nothing written', async () => {
    const r = await go('xdj1000mk2', '?dsp');
    assert.match(r.p.stopped(), /\?dsp under stock is built for the XDJ-700/);
    assert.equal(r.deck.lw.length, 0); assert.ok(!r.deck.cmds.includes('GD'));
  });

  it('?dsp when the GD slot is not stock\'s: nothing runs, gap and GD as they were', async () => {
    const deck = new SimDeck('xdj700'); fill(deck); deck.wr32(cfg.gdSlot, 0x08000000);
    const before = deck.bytes(cfg.gapLo, cfg.gapHi - cfg.gapLo);
    const t = (await page({search: '?dsp', deck}).click()).text();
    assert.match(t, /GD slot is not what stock 1\.15 has: nothing run/);
    assert.ok(!deck.cmds.includes('GD')); assert.deepEqual(deck.payloads, []);
    assert.ok(deck.bytes(cfg.gapLo, cfg.gapHi - cfg.gapLo).equals(before), 'the scratch gap restored');
  });

  it('?panel on stock 1.15: finds the DMA channels on SCIF2 and dumps both panel buffers, gap and GD restored', async () => {
    const sh = {0xfe008030: 0xffe20014, 0xfe008034: 0xae906020, 0xfe00803c: 0x40004800,
                0xfe008040: 0xae906040, 0xfe008044: 0xffe2000c, 0xfe00804c: 0x40001800};
    const deck = new SimDeck('xdj700', {sh}); fill(deck);
    const tx = [0x30, 0x02, 0x00, 0x05, 0, 0, 0, 0x33, 0x78, 0x5e, 0x00, 0x10];
    tx.forEach((b, i) => deck.mem.set(0x0e906020 + i, b));
    [0x81, 0x00, 0x00, 0x00, 0x80, 0xe0].forEach((b, i) => deck.mem.set(0x0e906000 + i, b));
    const before = deck.bytes(cfg.gapLo, cfg.gapHi - cfg.gapLo);
    const t = (await page({search: '?panel', deck}).click()).text();
    assert.match(t, /^DMAC0 ch@30 {2}SAR 0xffe20014 DAR 0xae906020 .*<- SCIF2$/m, t.slice(-600));
    assert.match(t, /^DMAC0 ch@40 {2}SAR 0xae906040 DAR 0xffe2000c .*<- SCIF2$/m);
    assert.match(t, /^to panel, read 1, from 0xae906000:$/m);
    assert.match(t, /^from panel, read 1, from 0xae905fe0:$/m);
    assert.match(t, /^ {2}0xae906020 {2}30 02 00 05 00 00 00 33 78 5e 00 10/m, 'the frame stock sends the panel');
    assert.match(t, /^ {2}0xae906000 {2}81 00 00 00 80 e0/m, 'the panel\'s reply');
    assert.deepEqual(deck.payloads, ['peek']);
    restored({deck, before});
  });

  it('?panel refuses under FreeDJ and on the XDJ-1000MK2, writing nothing', async () => {
    for (const [k, opts] of [['xdj700', {stock: 'FREEDJ', select: 'xdj700'}], ['xdj1000mk2', {}]]) {
      const r = await go(k, '?panel', opts);
      assert.match(r.p.stopped(), /\?panel is for stock 1\.15 on the XDJ-700/, k);
      assert.equal(r.deck.lw.length, 0, k); assert.ok(!r.deck.cmds.includes('GD'), k);
    }
  });

  it('?ports reads every port\'s control and data with BR only, and shows each pin', async () => {
    const deck = new SimDeck('xdj700');
    deck.mem.set(0x04050110, 0x40); deck.mem.set(0x04050111, 0x00);   // PJ: pin 3 an output
    deck.mem.set(0x04050130, 0x08);                                    // driven high
    const t = (await page({search: '?ports', deck}).click()).text();
    const rows = t.match(/^P[A-Z] a405[0-9a-f]{4} CR [0-9a-f]{4} DR [0-9a-f]{2} {2}pins 7\.\.0 [HLio.]{8}$/gm) || [];
    assert.equal(rows.length, 23, t.slice(-400));
    assert.match(t, /^PJ a4050130 CR 0040 DR 08 {2}pins 7\.\.0 \.\.\.\.H\.\.\.$/m);
    assert.equal(deck.lw.length, 0); assert.ok(!deck.cmds.includes('GD'));
  });

  it('?ports refuses under FreeDJ', async () => {
    const r = await go('xdj700', '?ports', {stock: 'FREEDJ', select: 'xdj700'});
    assert.match(r.p.stopped(), /\?ports reads stock firmware: power-cycle the deck first/);
    assert.equal(r.deck.lw.length, 0);
  });
});
