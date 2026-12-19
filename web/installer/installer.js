// FreeDJ for the XDJ-1000MK2, run from the browser over WebHID.
//
// The same steps as host/xdj_takeover.py (and host/xdj_freedj.py reload when
// FreeDJ already runs), over the deck's HID interface:
//   1. "$CDJ", "?V": stock firmware 1.45 answers "1.45" (FreeDJ: "FREEDJ");
//   2. stock: the fast loader (fw/fastload.bin) goes in through stock's
//      shell (LW), GD is pointed at it, and it streams the image to
//      0x14800000 64 bytes a report, then hashes it; we compare the hash;
//   3. the takeover (fw/takeover.bin) is written, read back, and entered
//      through GD: it stops stock, copies the image to DRAM and jumps to it.
// Nothing is written to flash: a power cycle boots stock again.
'use strict';

const VID = 0x2B73, PID = 0x0011;
const P2 = 0xA0000000;
const unc = a => (P2 | (a & 0x1FFFFFFF)) >>> 0;
const SENTINEL = 0xB5BBB9CE, MAGIC = 0x4A444631;
const TICKS_PER_MS = 10416.7;
const STAGE = 0x14800000, TAKEOVER = 0x14900000, ARGS = 0x148FFF00;
const HDR_MAGIC = 0x4B4C4446, PAD_REPORTS = 150;
const STATUS = {1: 'ok', 2: 'idle timeout', 3: 'bad header', 4: 'short packet'};

// The decks this page knows, with their stock-firmware takeover constants.
// TAKEOVER/ARGS are shared, and so is STAGE unless a deck sets `stage`: both
// are SH7724 with the same 256 MB map, but stock uses it differently. Also
// per deck: the GD lever, the scratch gap the fast loader stages its code in,
// and the fast loader build itself (fw/<deck>/fastload.bin: its own addresses
// and USB controller). The XDJ-1000MK2 path is proven on hardware; the
// XDJ-700 one came from static analysis of stock v1.15 (docs/web-loader.md)
// and has now worked on one real deck, so it stays marked experimental. Everything here is RAM-only: a power cycle restores
// stock, so a wrong value crashes/hangs the deck at worst, never bricks it.
const DECKS = {
  xdj1000mk2: {
    title: 'XDJ-1000MK2', experimental: false, pid: 0x0011, stockVersion: '1.45', fwdir: 'fw',
    gdSlot: 0x08088be4, gdOriginal: 0x09249376,
    params: 0x08080A00, code: 0x08080B00, mbox: 0x08080F00, gapLo: 0x08080A00, gapHi: 0x08080F84,
  },
  xdj700: {
    // pid 0x0008: seen on a real XDJ-700 (stock 1.15).
    title: 'XDJ-700', experimental: true, pid: 0x0008, stockVersion: '1.15', fwdir: 'fw/xdj700',
    gdSlot: 0x0806dd40, gdOriginal: 0x08b2b34c,
    // Scratch gap: a 48 KB 0xFF run in stock v1.15 (0x080f43b4..0x08100000),
    // laid out like the MK2's. Not confirmed free in live RAM; if it is not,
    // the fast upload fails and a power cycle restores stock.
    params: 0x080f4400, code: 0x080f4500, mbox: 0x080f4900, gapLo: 0x080f4400, gapHi: 0x080f4984,
    // Image staging: the MK2's 0x14800000 (and 0x14000000) is live stock RAM
    // here, and stock dies once the image lands on it. 0x0A000000 is inside a
    // ~51 MB zeroed block (0x09500000..0x0C840000) that stock leaves alone
    // while no track is loaded; the takeover worked from it on a real XDJ-700.
    stage: 0x0A000000,
  },
};

// ?debug in the page URL logs every command, reply and failed write.
const DEBUG = new URLSearchParams(location.search).has('debug');

const sleep = ms => new Promise(r => setTimeout(r, ms));
const hex = (v, n = 8) => '0x' + (v >>> 0).toString(16).padStart(n, '0');

function padded(u8) {
  const n = (u8.length + 3) & ~3;
  if (n === u8.length) return u8;
  const o = new Uint8Array(n); o.set(u8); return o;
}

// payloads/checksum.c's hash: s = rotl(s, 5) + (w ^ i).
function hostSum(u8) {
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  let s = 0;
  for (let i = 0; i < u8.length / 4; i++) {
    const w = dv.getUint32(i * 4, true);
    s = ((((s << 5) | (s >>> 27)) >>> 0) + ((w ^ i) >>> 0)) >>> 0;
  }
  return s;
}

class Deck {
  constructor(dev, log) {
    this.dev = dev; this.log = log; this.q = [];
    this.waiters = [];
    // Where we are, for the error report: a failed write alone does not say.
    this.phase = 'connect'; this.t0 = performance.now(); this.phaseT0 = this.t0;
    this.reports = 0; this.inReports = 0; this.lastCmd = null; this.lastReply = null;
    dev.addEventListener('inputreport', e => {
      const u8 = new Uint8Array(e.data.buffer, e.data.byteOffset, e.data.byteLength).slice();
      this.inReports++; this.lastReply = u8;
      this.q.push(u8);
      const w = this.waiters; this.waiters = []; w.forEach(f => f());
    });
  }
  ms() { return Math.round(performance.now() - this.t0); }
  step(name) {
    this.phase = name; this.phaseT0 = performance.now();
    this.log(`[${(this.ms() / 1000).toFixed(1)} s] ${name}`, 'dim');
  }
  trace(s) { if (DEBUG) this.log(`  ${this.ms()} ms ${s}`, 'dim'); }
  // What the deck last said, printable.
  lastReplyText() {
    if (!this.lastReply) return '(none)';
    let n = this.lastReply.length; while (n && this.lastReply[n - 1] === 0) n--;
    return JSON.stringify(String.fromCharCode(...this.lastReply.subarray(0, n)));
  }
  // Everything known at the moment something went wrong.
  context() {
    return `phase "${this.phase}" (${((performance.now() - this.phaseT0) / 1000).toFixed(1)} s in, ` +
           `${(this.ms() / 1000).toFixed(1)} s total); ${this.reports} reports sent, ${this.inReports} received; ` +
           `last command ${this.lastCmd ? JSON.stringify(this.lastCmd) : '(none)'}; last reply ${this.lastReplyText()}; ` +
           `device ${this.dev.opened ? 'open' : 'CLOSED'}`;
  }
  // One report waiting (or null after `ms`).
  async next(ms) {
    if (this.q.length) return this.q.shift();
    await Promise.race([new Promise(r => this.waiters.push(r)), sleep(ms)]);
    return this.q.length ? this.q.shift() : null;
  }
  // Discard what is waiting, and whatever comes within `ms`; how many.
  async drain(ms = 0) {
    let n = this.q.length; this.q = [];
    const end = performance.now() + ms;
    while (performance.now() < end) { if (await this.next(end - performance.now())) n++; }
    return n;
  }
  async report(bytes64) {
    const r = new Uint8Array(64); r.set(bytes64.subarray(0, 64));
    try {
      // A deck whose firmware died NAKs forever and sendReport never settles
      // (one run sat 18 minutes): give up after 5 s instead.
      let timer;
      await Promise.race([
        this.dev.sendReport(0, r),
        new Promise((_, rej) => { timer = setTimeout(() => rej(Object.assign(new Error(
          'timed out after 5 s: nothing on the deck is reading USB any more'), {name: 'Timeout'})), 5000); }),
      ]).finally(() => clearTimeout(timer));
    } catch (e) {
      // The browser only says "Failed to write the report": add where, and
      // after how much, so a stalled deck can be told from a refused write.
      const err = new Error(`USB write #${this.reports + 1} failed (${e.name}: ${e.message})`);
      err.deckContext = this.context();
      throw err;
    }
    this.reports++;
  }
  async send(cmd) {
    this.lastCmd = cmd;
    if (DEBUG && cmd !== '?V') this.trace(`> ${cmd}`);
    const raw = new TextEncoder().encode(cmd + '\r\0');
    for (let i = 0; i < raw.length; i += 64) await this.report(raw.subarray(i, i + 64));
  }
  // A command and its reply, up to CRLF (2 s at most).
  async exchange(cmd, ms = 2000) {
    if (cmd !== null) await this.send(cmd);
    let out = '';
    const end = performance.now() + ms;
    while (performance.now() < end) {
      const r = await this.next(end - performance.now());
      if (!r) break;
      let n = r.length; while (n && r[n - 1] === 0) n--;
      out += String.fromCharCode(...r.subarray(0, n));
      if (out.endsWith('\r\n')) break;
    }
    this.trace(`< ${out ? JSON.stringify(out) : '(no reply)'}`);
    return out;
  }
  async read(addr, len) {
    const out = new Uint8Array(len);
    for (let o = 0; o < len; o += 16) {
      const n = Math.min(16, len - o);
      let reply = await this.exchange(`${(addr + o).toString(16)},${(n - 1).toString(16)}BR`);
      // Silence, not a garbled reply: a deck whose firmware died still takes
      // one report into its USB buffer, then never answers it.
      if (!reply) throw new Error(`no reply from the deck to a read of ${hex(addr + o)}: its firmware has stopped (power-cycle it)`);
      const hexOf = r => r.match(/(?<![0-9A-Za-z])[0-9a-fA-F]{2}(?![0-9A-Za-z])/g) || [];
      let toks = hexOf(reply);
      // A reply that is not n bytes is not this read's: one left over from
      // before, late on a slow link (a write's "R" - blastWrite does not wait
      // for each - or an earlier read's). This read's reply comes after it.
      for (let k = 0; k < 4096 && toks.length !== n; k++) {      // (a blastWrite of 4 KB leaves up to 1024)
        const later = await this.exchange(null);
        if (!later) break;
        reply = later; toks = hexOf(reply);
      }
      if (toks.length !== n) throw new Error(`${hex(addr + o)}: unclear memory reply (${toks.length} of ${n} bytes)`);
      toks.forEach((t, i) => { out[o + i] = parseInt(t, 16); });
    }
    return out;
  }
  async readLong(addr) { return new DataView((await this.read(addr, 4)).buffer).getUint32(0, true); }
  async writeLong(addr, v) { await this.exchange(`${(addr >>> 0).toString(16)},${(v >>> 0).toString(16)}LW`); }
  async writeBytes(addr, u8, progress) {
    const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
    for (let o = 0; o < u8.length; o += 4) {
      await this.writeLong(addr + o, dv.getUint32(o, true));
      if (progress && (o & 255) === 0) progress(o / u8.length);
    }
  }
  // Many LWs without waiting for each reply (the scratch gap's restore).
  async blastWrite(addr, u8) {
    const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
    await this.drain();
    for (let i = 0; i < u8.length / 4; i++) {
      await this.send(`${(addr + 4 * i).toString(16)},${dv.getUint32(4 * i, true).toString(16)}LW`);
      if ((i + 1) % 64 === 0) await this.drain();
    }
    await this.drain(300);
  }
}

// host/xdj_fastload.py's fast_upload.
async function fastUpload(d, cfg, fastload, addr, data, progress, junk = 0) {
  const code = padded(fastload);
  d.step(`saving the scratch area (${cfg.gapHi - cfg.gapLo} bytes at ${hex(cfg.gapLo)})`);
  const gap = await d.read(unc(cfg.gapLo), cfg.gapHi - cfg.gapLo);
  let dt, got, h, skipped, status;
  try {
    d.step(`writing the fast loader (${code.length} bytes at ${hex(cfg.code)})`);
    await d.writeBytes(unc(cfg.code), code);
    d.step('writing the loader parameters');
    await d.writeLong(unc(cfg.params + 0), unc(addr));
    await d.writeLong(unc(cfg.params + 4), data.length);
    await d.writeLong(unc(cfg.params + 8), Math.floor(2000 * TICKS_PER_MS));
    await d.writeLong(unc(cfg.mbox), SENTINEL);
    d.step(`pointing GD at the loader (slot ${hex(cfg.gdSlot)})`);
    const gdBefore = await d.readLong(unc(cfg.gdSlot));
    if (gdBefore !== cfg.gdOriginal)
      d.log(`GD slot holds ${hex(gdBefore)}, not the expected ${hex(cfg.gdOriginal)}: the GD address may be wrong for this firmware`, 'bad');
    await d.writeLong(unc(cfg.gdSlot), unc(cfg.code));
    if (await d.readLong(unc(cfg.gdSlot)) !== unc(cfg.code)) throw new Error('GD hook readback failed');
    await d.drain();
    const t0 = performance.now();
    d.step('GD: starting the fast loader');
    await d.send('GD');
    for (let i = 0; i < PAD_REPORTS; i++) {
      try { await d.send('?V'); }
      catch (e) { e.message += ` (padding report ${i + 1} of ${PAD_REPORTS} after GD: the deck stopped taking USB writes once GD ran)`; throw e; }
    }
    const replies = await d.drain(200);
    d.log(`after GD: ${replies} replies to ${PAD_REPORTS} padding reports`, 'dim');
    await d.send('?V');                                   // the loader must swallow this one
    if (await d.drain(300)) {
      // The loader may have run and timed out (it reports in the mailbox):
      // read what it said before the restore wipes it.
      try {
        const mb = await d.readLong(unc(cfg.mbox));
        const st = [];                                    // P[3..6]: got, hash, skipped, status
        for (let i = 0; i < 4; i++) st.push(await d.readLong(unc(cfg.params + 12 + 4 * i)));
        d.log(`loader mailbox ${hex(mb)} (${mb === MAGIC ? 'it ran and reported' : mb === SENTINEL ? 'never reported: it did not run' : 'unexpected'}); ` +
              `got ${st[0]}, skipped ${st[2]} packets, status ${STATUS[st[3]] || hex(st[3])}; GD took ${((performance.now() - t0) / 1000).toFixed(1)} s`, 'bad');
      } catch (e) { d.log(`could not read the loader's report (${e.message})`, 'bad'); }
      throw new Error(`stock still answers after GD (${replies} replies): the loader did not take the pipe; no data sent`);
    }
    d.step(`streaming the image (${data.length} bytes)`);
    const hdr = new Uint8Array(16), hv = new DataView(hdr.buffer);
    hv.setUint32(0, HDR_MAGIC, true); hv.setUint32(4, HDR_MAGIC, true); hv.setUint32(8, unc(addr), true); hv.setUint32(12, data.length, true);
    if (junk) {
      // Test only: reports the loader skips (all zero, not the header), to keep
      // it running, with interrupts masked, as long as a full upload would.
      d.log(`sending ${junk} filler reports first (the loader skips them)`, 'dim');
      for (let i = 0; i < junk; i++) { await d.report(new Uint8Array(64)); if ((i & 63) === 63) await d.drain(); }
    }
    await d.report(hdr);
    for (let o = 0; o < data.length; o += 64) {
      const c = new Uint8Array(64); c.set(data.subarray(o, o + 64));
      await d.report(c);
      if (((o >> 6) & 63) === 63) { await d.drain(); progress(o / data.length); }
    }
    dt = (performance.now() - t0) / 1000;
    d.step('waiting for the loader to report');
    await d.drain(500);
    const end = performance.now() + 7000;
    while (await d.readLong(unc(cfg.mbox)) !== MAGIC) {
      if (performance.now() > end) throw new Error('the loader did not report');
      await sleep(200);
    }
    [got, h, skipped, status] = [await d.readLong(unc(cfg.params + 12)), await d.readLong(unc(cfg.params + 16)),
                                 await d.readLong(unc(cfg.params + 20)), await d.readLong(unc(cfg.params + 24))];
  } finally {
    // A failure in this restore must not replace the error that got us here
    // (it did: the restore's own failed write was all the log showed).
    try {
      await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
      await d.blastWrite(unc(cfg.gapLo), gap);
      if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) d.log('GD restore failed: power-cycle the deck', 'bad');
    } catch (e) {
      d.log(`restoring GD and the scratch area failed too (${e.message}): power-cycle the deck`, 'bad');
    }
  }
  const want = hostSum(data);
  d.log(`uploaded ${got} of ${data.length} bytes in ${dt.toFixed(1)} s (${(data.length / dt / 1024).toFixed(0)} KB/s); ` +
        `status ${STATUS[status] || status}; hash deck ${hex(h)}, ours ${hex(want)}`);
  if (status !== 1 || got !== data.length || h !== want) throw new Error('the upload did not verify; nothing was run');
}

// ?probe: read the SH7724's two USB controllers' registers through stock's
// own BR (read-only: no LW, no GD), to see which controller, pipe and FIFO
// carry the HID shell. On the MK2 that is USB0 in function mode; on an
// XDJ-700 USB0 read as a HOST (SYSCFG 0x04e1: DCFM, DRPD), i.e. the front
// USB-A port, so the rear (rekordbox) port should be USB1.
// Skips the FIFO ports (0x14..0x1F, 0x100+), which a read would drain.
const USB0 = 0xA4D80000, USB1 = 0xA4D90000;
const isFunction = syscfg => (syscfg & 1) && !(syscfg & 0x40);   // USBE set, DCFM (host) clear
const USBREG = {0x00: 'SYSCFG', 0x04: 'SYSSTS0', 0x08: 'DVSTCTR0', 0x20: 'CFIFOSEL', 0x22: 'CFIFOCTR',
  0x28: 'D0FIFOSEL', 0x2A: 'D0FIFOCTR', 0x2C: 'D1FIFOSEL', 0x2E: 'D1FIFOCTR', 0x30: 'INTENB0', 0x32: 'INTENB1',
  0x36: 'BRDYENB', 0x38: 'NRDYENB', 0x3A: 'BEMPENB', 0x40: 'INTSTS0', 0x42: 'INTSTS1', 0x46: 'BRDYSTS',
  0x48: 'NRDYSTS', 0x4A: 'BEMPSTS', 0x50: 'USBADDR', 0x5C: 'DCPCFG', 0x5E: 'DCPMAXP', 0x60: 'DCPCTR', 0x64: 'PIPESEL',
  0x68: 'PIPECFG', 0x6A: 'PIPEBUF', 0x6C: 'PIPEMAXP', 0x6E: 'PIPEPERI'};
for (let n = 1; n <= 9; n++) USBREG[0x70 + 2 * (n - 1)] = `PIPE${n}CTR`;
const pipes = m => [...Array(10).keys()].filter(i => m & (1 << i)).join(',') || '-';

// BR reads byte by byte, and the controller puts a register's high byte at
// the lower address (seen on an XDJ-700: INTENB0 read 0x0007 = BRDYE|NRDYE|BEMPE).
async function usbRegs(d, lo, hi, base) {
  const raw = await d.read((base | lo) >>> 0, hi - lo), regs = {};
  for (let o = 0; o < raw.length; o += 2) regs[lo + o] = (raw[o] << 8) | raw[o + 1];
  return regs;
}

// ?probe=pipes: also select each pipe 1..9 (PIPESEL, a window register) and
// read its PIPECFG/BUF/MAXP/PERI, as host/xdj_usbprobe.py does on the MK2.
// This writes PIPESEL (one LW per pipe; the LW's upper half lands on the
// reserved word at 0x66) and puts it back. Controller registers only.
// A 32-bit write lands big-endian like the byte reads: the HIGH half goes to
// 0x64 (seen on an XDJ-700: LW 0x64,n set PIPESEL to 0), so PIPESEL = n << 16.
const pipeSel = n => ((n & 0xFFFF) << 16) >>> 0;
const TYPES = ['-', 'bulk', 'intr', 'iso'];
async function pipeProbe(d, base) {
  const R = (lo, hi) => usbRegs(d, lo, hi, base);
  d.step(`pipe probe on ${hex(base)} (writes PIPESEL, then restores it)`);
  const sel = (await R(0x64, 0x66))[0x64];
  try {
    for (let n = 1; n <= 9; n++) {
      await d.writeLong((base | 0x64) >>> 0, pipeSel(n));
      if (n === 1 && ((await R(0x64, 0x66))[0x64] & 0xF) !== 1) throw new Error(`PIPESEL did not take the pipe number (reads ${hex((await R(0x64, 0x66))[0x64], 4)}): stopping`);
      const r = await R(0x64, 0x70), ctr = (await R(0x70 + 2 * (n - 1), 0x72 + 2 * (n - 1)))[0x70 + 2 * (n - 1)];
      const cfg = r[0x68];
      d.log(`  pipe ${n}: PIPESEL ${hex(r[0x64], 4)} CFG ${hex(cfg, 4)} BUF ${hex(r[0x6A], 4)} MAXP ${hex(r[0x6C], 4)} PERI ${hex(r[0x6E], 4)} CTR ${hex(ctr, 4)}` +
            ` -> ep${cfg & 0xF} ${cfg & 0x10 ? 'IN' : 'OUT'} ${TYPES[cfg >> 14]}`);
    }
  } finally {
    await d.writeLong((base | 0x64) >>> 0, pipeSel(sel));
    d.log(`PIPESEL restored to ${hex((await R(0x64, 0x66))[0x64], 4)} (was ${hex(sel, 4)})`, 'dim');
  }
}

// Returns the SYSCFG it read, so the caller can tell host from function mode.
async function usbProbe(d, base, passes = 3) {
  d.step(`USB probe of ${hex(base)} (read-only)`);
  let syscfg = 0;
  for (let pass = 1; pass <= passes; pass++) {          // a few passes: stock may switch FIFOs between packets
    const regs = {...await usbRegs(d, 0x00, 0x0A, base), ...await usbRegs(d, 0x20, 0x84, base)};
    syscfg = regs[0x00];
    if (pass === 1) d.log(`  SYSCFG ${hex(syscfg, 4)}: ${!(syscfg & 1) ? 'controller off' : syscfg & 0x40 ? 'HOST mode (a USB-A port)' : 'FUNCTION mode (a device port: the HID shell is here)'}`);
    const r16 = o => hex(regs[o], 4);
    d.log(`pass ${pass}: ` + Object.entries(USBREG).map(([o, n]) => `${n} ${r16(+o)}`).join(', '));
    d.log(`  BRDY interrupts on pipes ${pipes(regs[0x36])}; ` +
          `CFIFO -> pipe ${regs[0x20] & 0xF}, D0FIFO -> pipe ${regs[0x28] & 0xF}, D1FIFO -> pipe ${regs[0x2C] & 0xF} ` +
          `(MK2: BRDY pipe 6, D1FIFOSEL 0x0806); PIPESEL shows pipe ${regs[0x64] & 0xF}: ` +
          `CFG ${r16(0x68)} -> ep${regs[0x68] & 0xF} ${regs[0x68] & 0x10 ? 'IN' : 'OUT'}`);
    await sleep(100);
  }
  return syscfg;
}

async function fetchBin(path) {
  const r = await fetch(path, {cache: 'no-cache'});
  if (!r.ok) throw new Error(`${path}: ${r.status}`);
  return new Uint8Array(await r.arrayBuffer());
}

// Where the image is staged: the deck's `stage`, else STAGE. 0x14800000 is
// free on the MK2, but on the XDJ-700 the stock firmware dies once 850 KB land
// there (?memtest=long ruled out the loader's run time). ?stage=0x... tries
// another address, for finding one that is free on a deck: in main DRAM from
// 0x08200000 or in 0x14000000..0x15000000, clear of ARGS/TAKEOVER.
function stageFor(cfg, len, takeoverLen) {
  const q = new URLSearchParams(location.search).get('stage');
  const a = q ? parseInt(q, 16) : (cfg.stage || STAGE);
  // Main DRAM from 0x08200000 (clear of the image's final home at 0x08000000
  // and the scratch gap), or the 0x14000000 range the MK2 uses.
  const inRange = (lo, hi) => a >= lo && a + len <= hi;
  if (!Number.isFinite(a) || (a & 3) || !(inRange(0x08200000, 0x10000000) || inRange(0x14000000, 0x15000000)))
    throw new Error(`?stage=${q}: want a word-aligned hex address in 0x08200000..0x10000000 or 0x14000000..0x15000000 that fits the ${len}-byte image`);
  if (a < TAKEOVER + takeoverLen && a + len > ARGS)
    throw new Error(`staging at ${hex(a)} would overlap the takeover code and its args (${hex(ARGS)}..${hex(TAKEOVER + takeoverLen)})`);
  return a;
}

// Stock firmware: the full takeover.
async function takeover(d, cfg, fw, progress) {
  const stage = stageFor(cfg, fw.image.length, fw.takeover.length);
  d.log(`staging the image at ${hex(stage)}`, 'dim');
  d.step(`checking the scratch area (${hex(cfg.gapLo)})`);
  const gap = await d.read(unc(cfg.gapLo), 0x100);
  if (!gap.every(b => b === 0xFF)) throw new Error(`the scratch area is not as stock ${cfg.stockVersion} leaves it; stopping without changing anything`);
  d.log('uploading FreeDJ (15–30 s)…');
  await fastUpload(d, cfg, fw.fastload, stage, fw.image, f => progress(0.05 + 0.85 * f));
  d.step('writing the takeover code');
  await d.writeBytes(unc(TAKEOVER), fw.takeover, f => progress(0.9 + 0.08 * f));
  const back = await d.read(unc(TAKEOVER), fw.takeover.length);
  if (!back.every((b, i) => b === fw.takeover[i])) throw new Error('takeover readback mismatch; nothing run');
  await d.writeLong(unc(ARGS + 0), unc(stage));
  await d.writeLong(unc(ARGS + 4), fw.image.length);
  await d.writeLong(unc(cfg.gdSlot), unc(TAKEOVER));
  if (await d.readLong(unc(cfg.gdSlot)) !== unc(TAKEOVER)) throw new Error('GD hook readback failed');
  d.step('handing the deck to FreeDJ');
  await d.send('GD');
  progress(1);
}

// ?memtest: is the staging RAM (STAGE..TAKEOVER, shared with the MK2) free on
// this deck, and does the stock firmware survive the fast loader returning?
//  1. read 16 bytes every 64 KB over 0x14000000..0x15000000 (read-only);
//  2. fast-upload 4 KB of test data into the 0xFF run after the scratch gap
//     (saved first and written back after), check the hash, and check that
//     the stock firmware still answers. Nothing touches STAGE or TAKEOVER.
const MEMTEST_DEST = 0x080f5000, MEMTEST_LEN = 4096;
// ?memtest=aa: stock fills unused DRAM with 0xAA (host/payloads/scan.c), so
// all-zero memory is allocated, not free. Read 16 bytes every 64 KB of main
// DRAM (0x08000000..0x10000000; read-only) and list the 0xAA runs, longest
// first: each is a staging candidate for ?stage=.
async function aaScan(d, progress) {
  const LO = 0x08000000, HI = 0x10000000, STEP = 0x10000;
  d.step(`looking for unused (0xAA) RAM in ${hex(LO)}..${hex(HI)} (read-only, 16 bytes every 64 KB)`);
  const runs = [], map = [];
  let runAt = -1, line = '';
  for (let a = LO; a < HI; a += STEP) {
    const b = await d.read(unc(a), 16);
    const aa = b.every(x => x === 0xaa);
    line += aa ? 'A' : b.every(x => x === 0) ? '0' : b.every(x => x === 0xff) ? 'F' : '#';
    if ((a + STEP) % 0x400000 === 0) { map.push(`${hex(a + STEP - 0x400000)} ${line}`); line = ''; }
    if (aa && runAt < 0) runAt = a;
    if ((!aa || a + STEP >= HI) && runAt >= 0) { runs.push([runAt, (aa ? a + STEP : a) - runAt]); runAt = -1; }
    if ((a & 0xFFFFF) === 0) progress((a - LO) / (HI - LO));
  }
  d.log('map, one character per 64 KB (A = 0xAA, unused; 0 = zeros; F = 0xFF; # = data), 4 MB a line:', 'dim');
  for (const l of map) d.log('  ' + l, 'dim');
  runs.sort((x, y) => y[1] - x[1]);
  if (!runs.length) { d.log('no 0xAA samples at all in main DRAM', 'bad'); return; }
  d.log(`0xAA runs (as sampled), longest first: ${runs.slice(0, 8).map(([a, n]) => `${hex(a)} (${(n / 1024 / 1024).toFixed(2)} MB)`).join(', ')}`, 'good');
  // A candidate: 64 KB into the longest run (its sampled edges are only known
  // to 64 KB), needing about 1 MB.
  const best = runs.find(([a, n]) => a + STEP >= 0x08200000 && n >= 0x120000);
  if (!best) { d.log('no 0xAA run of 1.1 MB or more past 0x08200000', 'bad'); return; }
  const [a] = best;
  if (true) d.log(`candidate: try the install with ?stage=${hex(a + STEP)}`, 'good');
  progress(1);
}

async function memTest(d, cfg, fw, progress) {
  if (new URLSearchParams(location.search).get('memtest') === 'aa') return aaScan(d, progress);
  if (new URLSearchParams(location.search).get('memtest') !== 'long') {
  d.step('reading the staging area 0x14000000..0x15000000 (read-only, 16 bytes every 64 KB)');
  const kinds = {};
  for (let a = 0x14000000; a < 0x15000000; a += 0x10000) {
    const b = await d.read(unc(a), 16);
    const kind = b.every(x => x === 0xff) ? 'ff' : b.every(x => x === 0) ? '00' : 'data';
    kinds[kind] = (kinds[kind] || 0) + 1;
    const mark = a === STAGE ? '  <- STAGE (image)' : a === TAKEOVER ? '  <- TAKEOVER' : (a === (ARGS & ~0xFFFF)) ? '  <- ARGS page' : '';
    if (kind === 'data' || mark || (a & 0xFFFFF) === 0)
      d.log(`  ${hex(a)}: ${[...b].map(x => x.toString(16).padStart(2, '0')).join(' ')}${mark}`, 'dim');
    progress(0.5 * (a - 0x14000000) / 0x1000000);
  }
  d.log(`staging area samples: ${Object.entries(kinds).map(([k, n]) => `${n}× ${k}`).join(', ')}`);
  }

  d.step(`small fast upload: ${MEMTEST_LEN} bytes to ${hex(MEMTEST_DEST)}`);
  const before = await d.read(unc(MEMTEST_DEST), MEMTEST_LEN);
  if (!before.every(x => x === 0xff)) throw new Error(`${hex(MEMTEST_DEST)} is not all 0xFF in live RAM: not using it for the test`);
  const data = new Uint8Array(MEMTEST_LEN);
  let s = 0x12345678, alive = false;
  // ?memtest=long: as long a run as the full image (its report count), same 4 KB.
  const junk = new URLSearchParams(location.search).get('memtest') === 'long' ? Math.ceil(fw.image.length / 64) : 0;
  if (junk) d.log(`long run: the loader stays in charge (interrupts masked) for about as long as the full ${fw.image.length}-byte upload`);
  for (let i = 0; i < data.length; i++) { s = (Math.imul(s, 1103515245) + 12345) >>> 0; data[i] = s >>> 24; }
  try {
    await fastUpload(d, cfg, fw.fastload, MEMTEST_DEST, data, f => progress(0.5 + 0.4 * f), junk);
  } finally {
    try {
      d.step('checking the stock firmware still answers');
      const v = (await d.exchange('?V')).trim();
      d.log(`after the loader returned, ?V -> ${v ? JSON.stringify(v) : '(nothing)'}`, v === cfg.stockVersion ? 'good' : 'bad');
      if ((alive = v === cfg.stockVersion)) {
        await d.blastWrite(unc(MEMTEST_DEST), before);
        const back = await d.read(unc(MEMTEST_DEST), 16);
        d.log(`test area restored (${back.every(x => x === 0xff) ? 'reads 0xFF again' : 'readback differs!'})`, 'dim');
      }
    } catch (e) { d.log(`stock check failed (${e.message})`, 'bad'); }
  }
  if (!alive) throw new Error('the stock firmware did not survive the loader returning (with only 4 KB written, away from STAGE)');
  progress(1);
  d.log('memory test done: the loader works and stock survives it. Power-cycle the deck before installing.', 'good');
}

// FreeDJ already running: its own fast load (FL) and GO (host/xdj_freedj.py reload).
async function freedjLoad(d, addr, data, progress) {
  if ((await d.exchange(`${(addr >>> 0).toString(16)},${data.length.toString(16)}FL`)).trim() !== 'FL go') throw new Error('FL not accepted');
  for (let o = 0; o < data.length; o += 64) {
    const c = new Uint8Array(64); c.set(data.subarray(o, o + 64));
    await d.report(c);
    if (progress && ((o >> 6) & 63) === 63) progress(o / data.length);
  }
  const r = (await d.exchange(null, 10000)).trim();
  const want = hostSum(data);
  if (r !== `FL ${(want >>> 0).toString(16).padStart(8, '0')}`) throw new Error(`load did not verify (${r}, want ${hex(want)})`);
}

async function reload(d, fw, progress) {
  d.log('FreeDJ is running: loading the new image through its shell…');
  await freedjLoad(d, unc(STAGE), fw.image, f => progress(0.9 * f));
  await freedjLoad(d, unc(TAKEOVER), fw.takeover);
  await d.exchange(`${unc(ARGS).toString(16)},${unc(STAGE).toString(16)}LW`);
  await d.exchange(`${unc(ARGS + 4).toString(16)},${fw.image.length.toString(16)}LW`);
  await d.send(`${unc(TAKEOVER).toString(16)}GO`);
  progress(1);
}

// A deck whose stock version this page does not recognise: report what it
// said and write nothing. (Pick a specific deck from the menu to force it.)
function identify(v, log) {
  log(`deck answers ?V -> ${v ? JSON.stringify(v) : '(nothing)'}`);
  log('this is not a deck this page recognises, so nothing was written.', 'bad');
  log('If it is a Pioneer deck you want supported, send the ?V reply above to the FreeDJ project.');
}

window.addEventListener('DOMContentLoaded', async () => {
  const $ = id => document.getElementById(id);
  const logEl = $('log'), bar = $('bar'), btn = $('go');
  const log = (s, cls) => { const p = document.createElement('div'); p.textContent = s; if (cls) p.className = cls; logEl.appendChild(p); logEl.scrollTop = 1e9; };
  const progress = f => { bar.style.width = `${Math.round(f * 100)}%`; };

  // One line per deck whose firmware is actually published here, so the page
  // never implies a build it cannot serve.
  const builds = [];
  for (const [key, cfg] of Object.entries(DECKS)) {
    try {
      const m = await (await fetch(`${cfg.fwdir}/manifest.json`, {cache: 'no-cache'})).json();
      builds.push(`${cfg.title} ${m.commit.slice(0, 7)}, built ${m.built}`);
    } catch { /* not published for this deck */ }
  }
  $('build').textContent = builds.length ? builds.join(' \u00b7 ') : 'no firmware published here';

  if (!('hid' in navigator)) {
    $('nohid').hidden = false; btn.disabled = true; return;
  }
  const loadFw = async (cfg) => {
    let man = null;
    try { man = await (await fetch(`${cfg.fwdir}/manifest.json`, {cache: 'no-cache'})).json(); } catch {}
    let fw;
    try {
      fw = {image: padded(await fetchBin(`${cfg.fwdir}/main.bin`)), fastload: padded(await fetchBin(`${cfg.fwdir}/fastload.bin`)),
            takeover: padded(await fetchBin(`${cfg.fwdir}/takeover.bin`))};
    } catch { throw new Error(`${cfg.title} firmware is not published to this page yet (${cfg.fwdir}/)`); }
    if (man && hostSum(fw.image) !== man.image_hash) throw new Error('the downloaded image does not match the manifest; reload the page');
    return fw;
  };
  btn.addEventListener('click', async () => {
    btn.disabled = true; logEl.textContent = ''; progress(0);
    let dev, d = null;
    // A deck that crashes or resets drops off USB: say so, and when.
    const onDisconnect = e => {
      if (e.device === dev) log(`USB: the deck disconnected${d ? ` during ${d.context()}` : ''}`, 'bad');
    };
    navigator.hid.addEventListener('disconnect', onDisconnect);
    try {
      const picked = DECKS[$('deck').value] || null;       // null = auto-detect
      // Filter to the chosen deck's USB id when known; otherwise any Pioneer deck.
      const filters = [picked && picked.pid ? {vendorId: VID, productId: picked.pid} : {vendorId: VID}];
      [dev] = await navigator.hid.requestDevice({filters});
      if (!dev) throw new Error('no deck chosen');
      if (!dev.opened) await dev.open();
      const outs = dev.collections.flatMap(c => (c.outputReports || []).map(r => `id ${r.reportId}`));
      log(`device: ${JSON.stringify(dev.productName)} ${hex(dev.vendorId, 4)}:${hex(dev.productId, 4)}, ` +
          `${dev.collections.length} collection(s), output reports ${outs.length ? outs.join(', ') : '(none listed)'}`, 'dim');
      log(`page: ${(document.getElementById('build') || {}).textContent || '?'}; ${navigator.userAgent}${DEBUG ? '; debug on' : ''}`, 'dim');
      d = new Deck(dev, log);
      await d.exchange('$CDJ');
      const v = (await d.exchange('?V')).trim();
      log(`deck answers: ${v || '(nothing)'}`);
      if (new URLSearchParams(location.search).has('probe')) {
        if (v === 'FREEDJ') throw new Error('the USB probe reads stock firmware: power-cycle the deck first');
        const fn = [];
        for (const base of [USB0, USB1]) if (isFunction(await usbProbe(d, base))) fn.push(base);
        log(`device-mode controller(s): ${fn.length ? fn.map(b => hex(b)).join(', ') : 'none found'}`, fn.length === 1 ? 'good' : 'bad');
        if (new URLSearchParams(location.search).get('probe') === 'pipes' && fn.length === 1) {
          await pipeProbe(d, fn[0]);
          log('probe done: only PIPESEL was written, and it is restored. Power-cycle the deck before installing.', 'good');
        } else log('probe done: nothing was written to the deck.', 'good');
        return;
      }
      if (new URLSearchParams(location.search).has('panel')) {
        // ?panel (stock 1.15 only): the frame stock sends the front panel. The
        // peek payload (host/payloads/peek.c) reads both DMA controllers with
        // 32-bit reads; the channel that moves bytes to or from SCIF2 (the
        // panel link) names stock's buffers, which are then read as memory.
        // Read-only; the scratch gap and GD are restored.
        const cfg = picked || Object.values(DECKS).find(c => c.stockVersion === v);
        if (v === 'FREEDJ' || !cfg || cfg.title !== 'XDJ-700') throw new Error('?panel is for stock 1.15 on the XDJ-700');
        const chans = [0x20, 0x30, 0x40, 0x50, 0x70, 0x80], ctrls = [['DMAC0', 0xfe008000], ['DMAC1', 0xfdc08000]];
        const addrs = [];
        for (const [, b] of ctrls) for (const c of chans) for (let k = 0; k < 4; k++) addrs.push(b + c + 4 * k);
        const code = padded(await fetchBin(`${cfg.fwdir}/peek.bin`));
        const base = cfg.params, n = addrs.length;
        const gap = await d.read(unc(cfg.gapLo), cfg.gapHi - cfg.gapLo);
        let words;
        try {
          await d.writeBytes(unc(cfg.code), code);
          await d.writeLong(unc(base), n);
          for (let i = 0; i < n; i++) await d.writeLong(unc(base + 0x200 + 4 * i), addrs[i]);
          await d.writeLong(unc(base + 0x500), 0);
          const back = await d.read(unc(cfg.code), code.length);
          if (back.some((x, i) => x !== code[i])) throw new Error('peek: code readback mismatch; nothing run');
          if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) throw new Error('GD slot is not what stock 1.15 has: nothing run');
          await d.writeLong(unc(cfg.gdSlot), unc(cfg.code));
          await d.drain();
          await d.send('GD');
          await d.drain(300);
          await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
          if ((await d.readLong(unc(base + 0x500))) !== 0x52505344) throw new Error('peek did not report back');
          const raw = await d.read(unc(base + 0x380), 4 * n), dv = new DataView(raw.buffer);
          words = addrs.map((_, i) => dv.getUint32(4 * i, true));
        } finally {
          try {
            await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
            await d.blastWrite(unc(cfg.gapLo), gap);
            if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) log('GD restore failed: power-cycle the deck', 'bad');
          } catch (e) { log(`restoring GD and the scratch area failed (${e.message}): power-cycle the deck`, 'bad'); }
        }
        const out = [], bufs = [];
        let i = 0;
        for (const [cn] of ctrls) for (const c of chans) {
          const [sar, dar, tcr, chcr] = words.slice(i, i + 4); i += 4;
          const scif2 = a => ((a & 0x1fff0000) >>> 0) === 0x1fe20000;
          out.push(`${cn} ch@${c.toString(16)}  SAR ${hex(sar, 8)} DAR ${hex(dar, 8)} TCR ${hex(tcr, 8)} CHCR ${hex(chcr, 8)}${scif2(sar) || scif2(dar) ? '  <- SCIF2' : ''}`);
          if (scif2(dar) && !scif2(sar)) bufs.push(['to panel', sar]);
          if (scif2(sar) && !scif2(dar)) bufs.push(['from panel', dar]);
        }
        for (const [what, a] of bufs) {
          const start = ((a & ~0x1f) - 0x40) >>> 0;
          for (let r = 0; r < 3; r++) {
            const b = await d.read(unc(start), 0xa0);
            out.push(`${what}, read ${r + 1}, from ${hex(start, 8)}:`);
            for (let o = 0; o < b.length; o += 32)
              out.push('  ' + hex(start + o, 8) + '  ' + Array.from(b.slice(o, o + 32), x => x.toString(16).padStart(2, '0')).join(' '));
          }
        }
        if (!bufs.length) out.push('no DMA channel is on SCIF2 right now');
        log(`--- panel (${v}) ---\n${out.join('\n')}\n--- end ---`);
        log('panel read; the scratch area and GD are back as they were.', 'good');
        return;
      }
      if (new URLSearchParams(location.search).has('dsp')) {
        // ?dsp: the C6747's audio set-up, to compare stock's (playing) with
        // FreeDJ's. Under FreeDJ, its shell's DR. Under stock, whose shell
        // reads only bytes (which the host port's data register does not
        // answer), the dspregs payload (host/payloads/dspregs.c) goes in the
        // scratch gap and runs through GD: interrupts masked, HPIA put back as
        // stock had it. The gap and the GD slot are restored afterwards.
        const regs = [];
        const m1 = 0x01d04000, m2 = 0x01d08000;
        for (const [n, o] of [['PFUNC', 0x10], ['PDIR', 0x14], ['PDOUT', 0x18], ['GBLCTL', 0x44], ['AMUTE', 0x48], ['XMASK', 0xa4], ['XFMT', 0xa8],
                              ['AFSXCTL', 0xac], ['ACLKXCTL', 0xb0], ['AHCLKXCTL', 0xb4], ['XTDM', 0xb8], ['XINTCTL', 0xbc], ['XSTAT', 0xc0],
                              ['XCLKCHK', 0xc8], ['XEVTCTL', 0xcc], ['SRCTL0', 0x180], ['SRCTL1', 0x184], ['SRCTL2', 0x188], ['SRCTL3', 0x18c], ['SRCTL4', 0x190]])
          regs.push([`McASP1 ${n}`, m1 + o]);
        for (const [n, o] of [['PFUNC', 0x10], ['PDIR', 0x14], ['PDOUT', 0x18], ['GBLCTL', 0x44], ['XFMT', 0xa8], ['AFSXCTL', 0xac], ['AHCLKXCTL', 0xb4], ['SRCTL3', 0x18c]])
          regs.push([`McASP2 ${n}`, m2 + o]);
        for (let i = 0; i < 20; i++) regs.push([`PINMUX${i}`, 0x01c14120 + 4 * i]);
        for (let i = 0; i < 5; i++) regs.push([`CFGCHIP${i}`, 0x01c1417c + 4 * i]);
        for (const [n, a] of [['GPIO DIR01', 0x01e26010], ['GPIO OUT01', 0x01e26014], ['GPIO DIR23', 0x01e26038], ['GPIO OUT23', 0x01e2603c],
                              ['GPIO DIR45', 0x01e26060], ['GPIO OUT45', 0x01e26064], ['GPIO DIR67', 0x01e26088], ['GPIO OUT67', 0x01e2608c],
                              ['SPI1 GCR1', 0x01e12004], ['SPI1 PC0', 0x01e12014], ['SPI1 FMT0', 0x01e12050], ['SPI1 DEF', 0x01e1204c],
                              ['I2C0 PFUNC', 0x01c22048], ['I2C0 PDIR', 0x01c2204c], ['I2C0 PDOUT', 0x01c22054],
                              ['PSC1 MDSTAT McASP1', 0x01e27820], ['PSC1 MDSTAT McASP2', 0x01e27824], ['PSC1 MDSTAT SPI1', 0x01e27828],
                              ['PLLC0 PLLCTL', 0x01c11100], ['PLLC0 CKEN', 0x01c11148], ['PLLC0 OCSEL', 0x01c11104],
                              ['EDMA EER', 0x01c01020], ['EDMA IER', 0x01c01050], ['EDMA IPR', 0x01c01068],
                              ['DAC copy 11|10', 0x1182e988], ['DAC copy 13|12', 0x1182e98c], ['DAC copy 15|14', 0x1182e990], ['DAC copy 17|16', 0x1182e994]])
          regs.push([n, a]);
        let words;
        if (v === 'FREEDJ') {
          words = [];
          for (const [, a] of regs) words.push(parseInt((await d.exchange(`${a.toString(16)}DR`)).trim(), 16) >>> 0);
        } else {
          const cfg = picked || Object.values(DECKS).find(c => c.stockVersion === v);
          if (!cfg || cfg.title !== 'XDJ-700') throw new Error('?dsp under stock is built for the XDJ-700 (stock 1.15) only');
          const code = padded(await fetchBin(`${cfg.fwdir}/dspregs.bin`));
          const base = cfg.params, n = regs.length;
          if (n > 96 || code.length > 0x100) throw new Error('dspregs: too many registers or too big');
          const gap = await d.read(unc(cfg.gapLo), cfg.gapHi - cfg.gapLo);
          try {
            await d.writeBytes(unc(cfg.code), code);
            await d.writeLong(unc(base), n);
            for (let i = 0; i < n; i++) await d.writeLong(unc(base + 0x200 + 4 * i), regs[i][1]);
            await d.writeLong(unc(base + 0x500), 0);
            const back = await d.read(unc(cfg.code), code.length);
            if (back.some((x, i) => x !== code[i])) throw new Error('dspregs: code readback mismatch; nothing run');
            if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) throw new Error('GD slot is not what stock 1.15 has: nothing run');
            await d.writeLong(unc(cfg.gdSlot), unc(cfg.code));
            await d.drain();
            await d.send('GD');
            await d.drain(300);
            await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
            if ((await d.readLong(unc(base + 0x500))) !== 0x52505344) throw new Error('dspregs did not report back');
            const raw = await d.read(unc(base + 0x380), 4 * n), dv = new DataView(raw.buffer);
            words = regs.map((_, i) => dv.getUint32(4 * i, true));
          } finally {
            try {
              await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
              await d.blastWrite(unc(cfg.gapLo), gap);
              if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) log('GD restore failed: power-cycle the deck', 'bad');
            } catch (e) { log(`restoring GD and the scratch area failed (${e.message}): power-cycle the deck`, 'bad'); }
          }
        }
        const out = regs.map(([n, a], i) => `${n.padEnd(20)} ${a.toString(16).padStart(8, '0')}  ${hex(words[i], 8)}`);
        log(`--- DSP registers (${v}) ---\n${out.join('\n')}\n--- end ---`);
        log('DSP registers read; the scratch area and GD are back as they were.', 'good');
        return;
      }
      if (new URLSearchParams(location.search).has('ports')) {
        // ?ports: the SH7724's GPIO as stock drives it, read-only through
        // stock's shell (BR): each port's control register (2 bits a pin: 0 a
        // function, 1 output, 2 input, 3 input with pull-up) and its data.
        // Run it playing and paused: a pin that differs is an audio mute.
        if (v === 'FREEDJ') throw new Error('?ports reads stock firmware: power-cycle the deck first (FreeDJ has its own console)');
        const names = 'ABCDEFGHJKLMNQRSTUVWXYZ', rows = [];
        for (let i = 0; i < names.length; i++) {
          const cr = i < 16 ? 0xa4050100 + 2 * i : 0xa4050140 + 2 * (i - 16), drA = cr + 0x20;
          const cb = await d.read(cr, 2), c = cb[0] | cb[1] << 8, dv = (await d.read(drA, 1))[0];
          const pins = [];
          for (let p = 7; p >= 0; p--) { const m = (c >> (2 * p)) & 3; pins.push(m === 1 ? (dv >> p & 1 ? 'H' : 'L') : m === 0 ? '.' : (dv >> p & 1 ? 'i' : 'o')); }
          rows.push(`P${names[i]} ${drA.toString(16)} CR ${c.toString(16).padStart(4, '0')} DR ${dv.toString(16).padStart(2, '0')}  pins 7..0 ${pins.join('')}`);
        }
        log(`--- stock ports (${v}) ---\n${rows.join('\n')}\n(H/L an output driven high/low, i/o an input reading 1/0, . a function)\n--- end ---`);
        log('ports read: nothing was written to the deck.', 'good');
        return;
      }
      if (new URLSearchParams(location.search).has('memtest')) {
        if (v === 'FREEDJ') throw new Error('the memory test needs stock firmware: power-cycle the deck first');
        const cfg = picked || Object.values(DECKS).find(c => c.stockVersion === v);
        if (!cfg) { identify(v, log); return; }
        await memTest(d, cfg, await loadFw(cfg), progress);
        return;
      }

      if (v === 'FREEDJ') {
        // FreeDJ is already running, so ?V no longer says which deck this is:
        // the staging addresses are shared, but the image is per deck, and
        // pushing the wrong one would hang the deck. Ask instead of guessing.
        if (!picked) throw new Error('FreeDJ is already running, so this page cannot tell which deck it is: pick your deck from the menu above and press the button again');
        await reload(d, await loadFw(picked), progress);
      } else {
        const cfg = picked || Object.values(DECKS).find(c => c.stockVersion === v);
        if (!cfg) { identify(v, log); return; }
        if (cfg.experimental)
          log(`${cfg.title}: EXPERIMENTAL takeover (it has worked on one deck so far). If it stalls, power-cycle the deck — the flash is untouched, so stock comes back.`, 'bad');
        await takeover(d, cfg, await loadFw(cfg), progress);
      }
      log('done: FreeDJ is starting on the deck. Power-cycle to go back to the stock firmware.', 'good');
    } catch (e) {
      log(`stopped: ${e.message}`, 'bad');
      const ctx = e.deckContext || (d && d.context());
      if (ctx) log(`at: ${ctx}`, 'bad');
      log('When reporting this, copy the whole log above (open the page with ?debug for more detail).', 'dim');
      console.error(e);
    } finally {
      navigator.hid.removeEventListener('disconnect', onDisconnect);
      try { if (dev && dev.opened) await dev.close(); } catch {}
      btn.disabled = false;
    }
  });
});
