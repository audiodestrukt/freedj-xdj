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
// STAGE/TAKEOVER/ARGS (the DRAM staging) are shared: both are SH7724 with the
// same 256 MB map. What differs per deck is the GD lever and the scratch gap
// the fast loader stages its code in. The XDJ-1000MK2 path is proven on
// hardware; the XDJ-700 values come from static analysis of stock v1.15
// (docs/web-loader.md), verified in the emulator but NOT on hardware, so it is
// marked experimental. Everything here is RAM-only: a power cycle restores
// stock, so a wrong value crashes/hangs the deck at worst, never bricks it.
const DECKS = {
  xdj1000mk2: {
    title: 'XDJ-1000MK2', experimental: false, pid: 0x0011, stockVersion: '1.45', fwdir: 'fw',
    gdSlot: 0x08088be4, gdOriginal: 0x09249376,
    params: 0x08080A00, code: 0x08080B00, mbox: 0x08080F00, gapLo: 0x08080A00, gapHi: 0x08080F84,
  },
  xdj700: {
    title: 'XDJ-700', experimental: true, pid: null, stockVersion: '1.15', fwdir: 'fw/xdj700',
    gdSlot: 0x0806dd40, gdOriginal: 0x08b2b34c,
    // Scratch gap: a 48 KB 0xFF run in stock v1.15 (0x080f43b4..0x08100000),
    // laid out like the MK2's. Not confirmed free in live RAM; if it is not,
    // the fast upload fails and a power cycle restores stock.
    params: 0x080f4400, code: 0x080f4500, mbox: 0x080f4900, gapLo: 0x080f4400, gapHi: 0x080f4984,
  },
};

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
    dev.addEventListener('inputreport', e => {
      this.q.push(new Uint8Array(e.data.buffer, e.data.byteOffset, e.data.byteLength).slice());
      const w = this.waiters; this.waiters = []; w.forEach(f => f());
    });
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
    await this.dev.sendReport(0, r);
  }
  async send(cmd) {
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
    return out;
  }
  async read(addr, len) {
    const out = new Uint8Array(len);
    for (let o = 0; o < len; o += 16) {
      const n = Math.min(16, len - o);
      const reply = await this.exchange(`${(addr + o).toString(16)},${(n - 1).toString(16)}BR`);
      const toks = reply.match(/(?<![0-9A-Za-z])[0-9a-fA-F]{2}(?![0-9A-Za-z])/g) || [];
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
async function fastUpload(d, cfg, fastload, addr, data, progress) {
  const code = padded(fastload);
  const gap = await d.read(unc(cfg.gapLo), cfg.gapHi - cfg.gapLo);
  let dt, got, h, skipped, status;
  try {
    await d.writeBytes(unc(cfg.code), code);
    await d.writeLong(unc(cfg.params + 0), unc(addr));
    await d.writeLong(unc(cfg.params + 4), data.length);
    await d.writeLong(unc(cfg.params + 8), Math.floor(2000 * TICKS_PER_MS));
    await d.writeLong(unc(cfg.mbox), SENTINEL);
    await d.writeLong(unc(cfg.gdSlot), unc(cfg.code));
    if (await d.readLong(unc(cfg.gdSlot)) !== unc(cfg.code)) throw new Error('GD hook readback failed');
    await d.drain();
    const t0 = performance.now();
    await d.send('GD');
    for (let i = 0; i < PAD_REPORTS; i++) await d.send('?V');
    const replies = await d.drain(200);
    await d.send('?V');                                   // the loader must swallow this one
    if (await d.drain(300)) throw new Error(`stock still answers after GD (${replies} replies): the loader did not take the pipe; no data sent`);
    const hdr = new Uint8Array(16), hv = new DataView(hdr.buffer);
    hv.setUint32(0, HDR_MAGIC, true); hv.setUint32(4, HDR_MAGIC, true); hv.setUint32(8, unc(addr), true); hv.setUint32(12, data.length, true);
    await d.report(hdr);
    for (let o = 0; o < data.length; o += 64) {
      const c = new Uint8Array(64); c.set(data.subarray(o, o + 64));
      await d.report(c);
      if (((o >> 6) & 63) === 63) { await d.drain(); progress(o / data.length); }
    }
    dt = (performance.now() - t0) / 1000;
    await d.drain(500);
    const end = performance.now() + 7000;
    while (await d.readLong(unc(cfg.mbox)) !== MAGIC) {
      if (performance.now() > end) throw new Error('the loader did not report');
      await sleep(200);
    }
    [got, h, skipped, status] = [await d.readLong(unc(cfg.params + 12)), await d.readLong(unc(cfg.params + 16)),
                                 await d.readLong(unc(cfg.params + 20)), await d.readLong(unc(cfg.params + 24))];
  } finally {
    await d.writeLong(unc(cfg.gdSlot), cfg.gdOriginal);
    await d.blastWrite(unc(cfg.gapLo), gap);
    if (await d.readLong(unc(cfg.gdSlot)) !== cfg.gdOriginal) d.log('GD restore failed: power-cycle the deck', 'bad');
  }
  const want = hostSum(data);
  d.log(`uploaded ${got} of ${data.length} bytes in ${dt.toFixed(1)} s (${(data.length / dt / 1024).toFixed(0)} KB/s); ` +
        `status ${STATUS[status] || status}; hash deck ${hex(h)}, ours ${hex(want)}`);
  if (status !== 1 || got !== data.length || h !== want) throw new Error('the upload did not verify; nothing was run');
}

async function fetchBin(path) {
  const r = await fetch(path, {cache: 'no-cache'});
  if (!r.ok) throw new Error(`${path}: ${r.status}`);
  return new Uint8Array(await r.arrayBuffer());
}

// Stock firmware: the full takeover.
async function takeover(d, cfg, fw, progress) {
  if (STAGE + fw.image.length > TAKEOVER) throw new Error('the image overlaps the takeover code');
  const gap = await d.read(unc(cfg.gapLo), 0x100);
  if (!gap.every(b => b === 0xFF)) throw new Error(`the scratch area is not as stock ${cfg.stockVersion} leaves it; stopping without changing anything`);
  d.log('uploading FreeDJ (about 15 s)…');
  await fastUpload(d, cfg, fw.fastload, STAGE, fw.image, f => progress(0.05 + 0.85 * f));
  d.log('writing the takeover code…');
  await d.writeBytes(unc(TAKEOVER), fw.takeover, f => progress(0.9 + 0.08 * f));
  const back = await d.read(unc(TAKEOVER), fw.takeover.length);
  if (!back.every((b, i) => b === fw.takeover[i])) throw new Error('takeover readback mismatch; nothing run');
  await d.writeLong(unc(ARGS + 0), unc(STAGE));
  await d.writeLong(unc(ARGS + 4), fw.image.length);
  await d.writeLong(unc(cfg.gdSlot), unc(TAKEOVER));
  if (await d.readLong(unc(cfg.gdSlot)) !== unc(TAKEOVER)) throw new Error('GD hook readback failed');
  d.log('handing the deck to FreeDJ…');
  await d.send('GD');
  progress(1);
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
    let dev;
    try {
      const picked = DECKS[$('deck').value] || null;       // null = auto-detect
      // Filter to the chosen deck's USB id when known; otherwise any Pioneer deck.
      const filters = [picked && picked.pid ? {vendorId: VID, productId: picked.pid} : {vendorId: VID}];
      [dev] = await navigator.hid.requestDevice({filters});
      if (!dev) throw new Error('no deck chosen');
      if (!dev.opened) await dev.open();
      const d = new Deck(dev, log);
      await d.exchange('$CDJ');
      const v = (await d.exchange('?V')).trim();
      log(`deck answers: ${v || '(nothing)'}`);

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
          log(`${cfg.title}: EXPERIMENTAL takeover, not yet tested on hardware. If it stalls, power-cycle the deck — the flash is untouched, so stock comes back.`, 'bad');
        await takeover(d, cfg, await loadFw(cfg), progress);
      }
      log('done: FreeDJ is starting on the deck. Power-cycle to go back to the stock firmware.', 'good');
    } catch (e) {
      log(`stopped: ${e.message}`, 'bad');
    } finally {
      try { if (dev && dev.opened) await dev.close(); } catch {}
      btn.disabled = false;
    }
  });
});
