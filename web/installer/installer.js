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
// host/xdj_bigscreen.py and host/xdj_takeover.py
const GD_SLOT = 0x08088be4, GD_ORIGINAL = 0x09249376;
const SENTINEL = 0xB5BBB9CE, MAGIC = 0x4A444631;
const PARAMS = 0x08080A00, CODE = 0x08080B00, SCREEN_MBOX = 0x08080F00;
const GAP_LO = 0x08080A00, GAP_HI = 0x08080F84;
const TICKS_PER_MS = 10416.7;
const STAGE = 0x14800000, TAKEOVER = 0x14900000, ARGS = 0x148FFF00;
const HDR_MAGIC = 0x4B4C4446, PAD_REPORTS = 150;
const STATUS = {1: 'ok', 2: 'idle timeout', 3: 'bad header', 4: 'short packet'};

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
async function fastUpload(d, fastload, addr, data, progress) {
  const code = padded(fastload);
  const gap = await d.read(unc(GAP_LO), GAP_HI - GAP_LO);
  let dt, got, h, skipped, status;
  try {
    await d.writeBytes(unc(CODE), code);
    await d.writeLong(unc(PARAMS + 0), unc(addr));
    await d.writeLong(unc(PARAMS + 4), data.length);
    await d.writeLong(unc(PARAMS + 8), Math.floor(2000 * TICKS_PER_MS));
    await d.writeLong(unc(SCREEN_MBOX), SENTINEL);
    await d.writeLong(unc(GD_SLOT), unc(CODE));
    if (await d.readLong(unc(GD_SLOT)) !== unc(CODE)) throw new Error('GD hook readback failed');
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
    while (await d.readLong(unc(SCREEN_MBOX)) !== MAGIC) {
      if (performance.now() > end) throw new Error('the loader did not report');
      await sleep(200);
    }
    [got, h, skipped, status] = [await d.readLong(unc(PARAMS + 12)), await d.readLong(unc(PARAMS + 16)),
                                 await d.readLong(unc(PARAMS + 20)), await d.readLong(unc(PARAMS + 24))];
  } finally {
    await d.writeLong(unc(GD_SLOT), GD_ORIGINAL);
    await d.blastWrite(unc(GAP_LO), gap);
    if (await d.readLong(unc(GD_SLOT)) !== GD_ORIGINAL) d.log('GD restore failed: power-cycle the deck', 'bad');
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

// Stock 1.45: the full takeover.
async function takeover(d, fw, progress) {
  if (STAGE + fw.image.length > TAKEOVER) throw new Error('the image overlaps the takeover code');
  const gap = await d.read(unc(GAP_LO), 0x100);
  if (!gap.every(b => b === 0xFF)) throw new Error('the scratch area is not as stock 1.45 leaves it; stopping without changing anything');
  d.log('uploading FreeDJ (about 15 s)…');
  await fastUpload(d, fw.fastload, STAGE, fw.image, f => progress(0.05 + 0.85 * f));
  d.log('writing the takeover code…');
  await d.writeBytes(unc(TAKEOVER), fw.takeover, f => progress(0.9 + 0.08 * f));
  const back = await d.read(unc(TAKEOVER), fw.takeover.length);
  if (!back.every((b, i) => b === fw.takeover[i])) throw new Error('takeover readback mismatch; nothing run');
  await d.writeLong(unc(ARGS + 0), unc(STAGE));
  await d.writeLong(unc(ARGS + 4), fw.image.length);
  await d.writeLong(unc(GD_SLOT), unc(TAKEOVER));
  if (await d.readLong(unc(GD_SLOT)) !== unc(TAKEOVER)) throw new Error('GD hook readback failed');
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

window.addEventListener('DOMContentLoaded', async () => {
  const $ = id => document.getElementById(id);
  const logEl = $('log'), bar = $('bar'), btn = $('go');
  const log = (s, cls) => { const p = document.createElement('div'); p.textContent = s; if (cls) p.className = cls; logEl.appendChild(p); logEl.scrollTop = 1e9; };
  const progress = f => { bar.style.width = `${Math.round(f * 100)}%`; };

  let manifest = null;
  try {
    manifest = await (await fetch('fw/manifest.json', {cache: 'no-cache'})).json();
    $('build').textContent = `${manifest.commit.slice(0, 7)}, built ${manifest.built}`;
  } catch { $('build').textContent = 'no firmware published here'; }

  if (!('hid' in navigator)) {
    $('nohid').hidden = false; btn.disabled = true; return;
  }
  btn.addEventListener('click', async () => {
    btn.disabled = true; logEl.textContent = ''; progress(0);
    let dev;
    try {
      const fw = {image: padded(await fetchBin('fw/main.bin')), fastload: padded(await fetchBin('fw/fastload.bin')),
                  takeover: padded(await fetchBin('fw/takeover.bin'))};
      if (manifest && hostSum(fw.image) !== manifest.image_hash) throw new Error('the downloaded image does not match the manifest; reload the page');
      [dev] = await navigator.hid.requestDevice({filters: [{vendorId: VID, productId: PID}]});
      if (!dev) throw new Error('no deck chosen');
      if (!dev.opened) await dev.open();
      const d = new Deck(dev, log);
      await d.exchange('$CDJ');
      const v = (await d.exchange('?V')).trim();
      log(`deck answers: ${v || '(nothing)'}`);
      if (v === 'FREEDJ') await reload(d, fw, progress);
      else if (v === '1.45') await takeover(d, fw, progress);
      else throw new Error(`firmware ${JSON.stringify(v)}: this needs stock 1.45 (or FreeDJ running)`);
      log('done: FreeDJ is starting on the deck. Power-cycle to go back to the stock firmware.', 'good');
    } catch (e) {
      log(`stopped: ${e.message}`, 'bad');
    } finally {
      try { if (dev && dev.opened) await dev.close(); } catch {}
      btn.disabled = false;
    }
  });
});
