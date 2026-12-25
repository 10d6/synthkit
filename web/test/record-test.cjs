// Recording (PAGE.md §9, "Recording"), in headless Chromium:
//   node web/test/record-test.cjs <synth.html> <out dir>
// Uses the example synth's sounds (synthkit's own CI). Takes are made with the
// page's own button and downloads; the files are read here by a WAV and a MIDI
// reader of the test's own, so a mistake in the writers can't hide.
// - the MIDI played back through the offline renderer gives the WAV's sound
// - with the clock running both files start on a bar line, without the click
// - no stuck notes: held before Record, held through Stop, Stop all sound
// - the tail, the sound kept, the takes list, the shortcut and leaving the page
const { chromium } = require("playwright");
const fs = require("fs");
const path = require("path");

function readWav(b) {
  if (b.toString("latin1", 0, 4) !== "RIFF" || b.toString("latin1", 8, 12) !== "WAVE" || b.readUInt32LE(4) !== b.length - 8) throw new Error("not a WAV file");
  const channels = b.readUInt16LE(22), rate = b.readUInt32LE(24), bits = b.readUInt16LE(34), n = b.readUInt32LE(40) / 6;
  if (b.readUInt16LE(20) !== 1 || channels !== 2 || bits !== 24 || b.length !== 44 + n * 6) throw new Error(`WAV: ${channels} channels, ${bits} bits, ${b.length} bytes`);
  const left = new Float64Array(n), right = new Float64Array(n);
  for (let i = 0; i < n; i++) { left[i] = b.readIntLE(44 + i * 6, 3) / 8388607; right[i] = b.readIntLE(47 + i * 6, 3) / 8388607; }
  return { rate, n, left, right, seconds: n / rate };
}

function readMidi(b) {
  let p = 0;
  const u = (n) => { let v = 0; while (n--) v = v * 256 + b[p++]; return v; };
  const vlq = () => { let v = 0, c; do { c = b[p++]; v = v * 128 + (c & 127); } while (c & 128); return v; };
  if (b.toString("latin1", 0, 4) !== "MThd") throw new Error("not a MIDI file");
  p = 4; u(4);
  const format = u(2), count = u(2), ppq = u(2), tracks = [];
  for (let k = 0; k < count; k++) {
    if (b.toString("latin1", p, p + 4) !== "MTrk") throw new Error("no track where one should be");
    p += 4;
    const end = u(4) + p, t = { name: "", events: [], tempo: [], sig: [], endTick: 0 };
    let tick = 0;
    while (p < end) {
      tick += vlq();
      const st = u(1);
      if (st === 0xff) {
        const type = u(1), n = vlq(), d = b.subarray(p, p + n); p += n;
        if (type === 3) t.name = d.toString("utf8");
        if (type === 0x51) t.tempo.push([tick, 60e6 / ((d[0] << 16) | (d[1] << 8) | d[2])]);
        if (type === 0x58) t.sig.push([tick, d[0], 2 ** d[1]]);
        if (type === 0x2f) t.endTick = tick;
      } else {
        if (st < 0x80 || st >= 0xf0) throw new Error(`unexpected status ${st}`);
        const n = (st & 0xf0) === 0xc0 || (st & 0xf0) === 0xd0 ? 1 : 2;
        t.events.push([tick, st, u(1), n === 2 ? u(1) : 0]);
      }
    }
    if (p !== end) throw new Error("track length is wrong");
    tracks.push(t);
  }
  if (p !== b.length) throw new Error("bytes after the last track");
  const tempo = tracks[0].tempo;
  const seconds = (tick) => {
    let s = 0;
    for (let i = 0; i < tempo.length && tempo[i][0] <= tick; i++) s += ((Math.min(tick, i + 1 < tempo.length ? tempo[i + 1][0] : tick) - tempo[i][0]) / ppq) * (60 / tempo[i][1]);
    return s;
  };
  const events = tracks.flatMap((t) => t.events).sort((a, z) => a[0] - z[0]);
  // Every note-on must be matched by one later note-off.
  const open = new Map(), notes = [], stuck = [];
  for (const [tick, st, d1, d2] of events) {
    const key = ((st & 15) << 7) | d1;
    if ((st & 0xf0) === 0x90) { if (open.has(key)) stuck.push(key); open.set(key, { tick, note: d1, ch: st & 15, vel: d2 }); }
    if ((st & 0xf0) === 0x80) { const o = open.get(key); if (!o) stuck.push(-key); else { notes.push({ ...o, end: tick, off: d2, t: seconds(o.tick), t2: seconds(tick) }); open.delete(key); } }
  }
  stuck.push(...open.keys());
  return { format, ppq, tracks, tempo, sig: tracks[0].sig, events, seconds, notes, stuck };
}

const envelope = (x, w) => { const e = []; for (let i = 0; i + w <= x.length; i += w) { let s = 0; for (let k = 0; k < w; k++) s += x[i + k] * x[i + k]; e.push(Math.sqrt(s / w)); } return e; };
const firstSound = (w, above = 1e-4) => { for (let i = 0; i < w.n; i++) if (Math.abs(w.left[i]) > above) return i / w.rate; return Infinity; };

async function main() {
  const [html, outDir] = process.argv.slice(2);
  fs.mkdirSync(outDir, { recursive: true });
  const browser = await chromium.launch({ args: ["--autoplay-policy=no-user-gesture-required"] });
  let failed = 0;
  const check = (ok, what) => { console.log(`  ${ok ? "PASS" : "FAIL"}  ${what}`); if (!ok) failed++; };
  const page = await browser.newPage({ viewport: { width: 1440, height: 900 }, acceptDownloads: true });
  page.on("pageerror", (e) => check(false, `page error: ${e}`));
  page.on("console", (m) => { if (m.type() === "error" && !/Failed to load resource/.test(m.text())) check(false, `console: ${m.text()}`); });
  await page.goto("file://" + path.resolve(html));
  await page.waitForFunction(() => window.synthkit && window.synthkit.model);
  const ev = (fn, arg) => page.evaluate(fn, arg);
  const wait = (ms) => page.waitForTimeout(ms);
  const midi = (...d) => ev((d) => window.synthkit.app.sendMidi(d), d);
  const state = () => ev(() => window.synthkit.app.recorder.state);
  const idle = () => page.waitForFunction(() => window.synthkit.app.recorder.state === "idle", null, { timeout: 15000 });
  const press = () => page.click(".rec-btn");
  const count = () => ev(() => window.synthkit.app.recorder.takes.length);
  // Until the audio thread has begun the take. The button shows it recording a little before
  // that, longer on a page just loaded, and a short take played in between would be empty.
  const rolling = () => page.waitForFunction(() => { const r = window.synthkit.app.recorder; return r.state === "recording" && r.take && r.take.start; });
  // (Looked at and pressed in one go: a take that ended in between would start another.)
  const stopAndEnd = async () => { await press(); await wait(60); await ev(() => { if (window.synthkit.app.recorder.state === "finishing") document.querySelector(".rec-btn").click(); }); await idle(); };
  // Until the last echoes are gone (a sound still ringing starts a take at once).
  const silence = () => ev(() => new Promise((res) => {
    const taps = window.synthkit.app.meterTaps || (window.synthkit.app.meterTaps = new Set());
    let quiet = 0;
    const tap = (m) => { quiet = m.peak < 5e-5 ? quiet + 1 : 0; if (quiet >= 20) { taps.delete(tap); res(); } };
    taps.add(tap);
  }));
  // The newest take's files, as they'd be downloaded.
  const files = async () => {
    const f = await ev(async () => {
      const t = window.synthkit.app.recorder.takes[0];
      const b64 = async (b) => { const u = new Uint8Array(await b.arrayBuffer()); let s = ""; for (let i = 0; i < u.length; i += 32768) s += String.fromCharCode(...u.subarray(i, i + 32768)); return btoa(s); };
      return { name: t.name, wav: await b64(t.wav), mid: await b64(t.mid), sound: JSON.parse(t.sound.text), ext: t.sound.ext, changed: t.changed };
    });
    return { ...f, wav: readWav(Buffer.from(f.wav, "base64")), mid: readMidi(Buffer.from(f.mid, "base64")) };
  };
  // The take's MIDI file through the offline renderer, with its own sound.
  const replay = (f, transport = {}) => ev(async ({ events, sound, seconds, sampleRate, transport }) => {
    const r = await window.synthkit.renderOffline({ patch: JSON.stringify(sound), multi: undefined, custom: undefined, events, seconds, sampleRate, transport });
    return Array.from(r.left);
  }, { events: f.mid.events.map(([t, ...d]) => ({ t: f.mid.seconds(t), d })), sound: f.sound, seconds: f.wav.seconds, sampleRate: f.wav.rate, transport });
  // How far apart two sounds' levels are, dB, over 20 ms windows that aren't quiet (the 95th percentile).
  const apart = (a, b, rate) => {
    const w = Math.round(rate * 0.02), x = envelope(a, w), y = envelope(b, w), d = [];
    for (let i = 0; i < Math.min(x.length, y.length); i++) if (Math.max(x[i], y[i]) > 0.01) d.push(Math.abs(20 * Math.log10((x[i] + 1e-6) / (y[i] + 1e-6))));
    d.sort((p, q) => p - q);
    return d.length ? d[Math.floor(d.length * 0.95)] : Infinity;
  };

  // ---- the button, before anything's recorded
  check(await ev(() => !!document.querySelector(".tempo .play-btn + .rec .rec-btn")), "Record is beside Play");
  check(await ev(() => document.querySelector(".rec-more").hidden), "no takes menu before the first take");
  await ev(() => window.synthkit.prefs.set({ warnUnsaved: false }));

  // ---- a take with the clock stopped: Record starts the sound; it begins at the first note
  await press();
  await page.waitForFunction(() => window.synthkit.app.recorder.state === "recording" && window.synthkit.app.audio.running);
  check(await ev(() => document.activeElement !== document.querySelector(".rec-btn")), "a clicked Record gives up the focus (Space is still Play)");
  await wait(600);
  check(/^0:0\d$/.test(await page.textContent(".rec-label")), "the button shows the time");
  await midi(0xb0, 1, 40);
  for (const n of [60, 64, 67]) { await midi(0x90, n, 70 + n % 10 * 5); await wait(180); }
  await midi(0xe0, 0, 80); await wait(80); await midi(0xe0, 0, 64);
  for (const n of [60, 64, 67]) { await midi(0x80, n, 30); await wait(90); }
  await page.screenshot({ path: path.join(outDir, "recording.png") });
  await press();
  check((await state()) === "finishing", "Stop keeps the tail");
  await idle();
  let f = await files();
  check(f.mid.format === 1 && f.mid.tracks.length === 2 && f.mid.notes.length === 3 && !f.mid.stuck.length, `three notes, all closed (${JSON.stringify(f.mid.notes.map((n) => [n.note, n.vel, n.off]))})`);
  check(f.mid.notes.every((n) => n.vel === 70 + n.note % 10 * 5 && n.off === 30), "velocities and release velocities are kept");
  check(f.mid.events.some((e) => e[1] === 0xb0 && e[2] === 1 && e[3] === 40 && e[0] === 0) && f.mid.events.some((e) => e[1] === 0xe0 && e[3] === 80), "the mod wheel (moved before the first note) and the bend are there");
  check(f.mid.notes[0].t === 0 && firstSound(f.wav) < 0.03, `it starts at the first note (sound at ${(firstSound(f.wav) * 1000).toFixed(1)} ms)`);
  const tail = f.wav.seconds - Math.max(...f.mid.notes.map((n) => n.t2));
  check(tail > 0.4 && tail < 10.5, `the tail is kept (${tail.toFixed(2)} s)`);
  check(Math.abs(f.mid.seconds(f.mid.tracks[1].endTick) - f.wav.seconds) < 0.002, "both files are the same length");
  {
    const d = apart(f.wav.left, await replay(f), f.wav.rate);
    check(d < 1.5, `the MIDI, replayed, sounds like the WAV (levels within ${d.toFixed(2)} dB)`);
  }
  check(/ \d{4}-\d\d-\d\d \d\d-\d\d 120bpm$/.test(f.name) && f.ext === ".json" && f.sound.synth, `the name says when and how fast (${f.name})`);
  check(!f.changed, "nothing was changed during it, and it says so");
  await page.screenshot({ path: path.join(outDir, "takes.png") });

  // ---- saving: three downloads with one name
  {
    const got = [];
    const on = (d) => got.push(d);
    page.on("download", on);
    await page.click('.rec-take .btn:text-is("Save all")');
    for (let i = 0; i < 40 && got.length < 3; i++) await wait(100);
    page.off("download", on);
    const names = got.map((d) => d.suggestedFilename()).sort();
    check(JSON.stringify(names) === JSON.stringify([".json", ".mid", ".wav"].map((x) => f.name + x)), `Save all downloads the three files (${names.join(", ")})`);
    const wav = got.find((d) => /\.wav$/.test(d.suggestedFilename()));
    if (wav) check(readWav(fs.readFileSync(await wav.path())).n === f.wav.n, "the downloaded WAV is the take");
    check(await ev(() => window.synthkit.app.recorder.takes[0].saved === true && /saved/.test(document.querySelector(".rec-info").textContent)), "the take is marked saved");
  }

  // ---- with the clock running, and the metronome on
  await page.keyboard.press("Escape");
  check(await ev(() => !document.querySelector(".rec-pop") && !document.querySelector(".rec-more").hidden), "Escape closes the list; ▾ brings it back");
  await ev(() => { const a = window.synthkit.app; a.bpm.value = 100; a.bpm.dispatchEvent(new Event("change")); a.metronome.set({ on: true, volume: 0 }); });
  await page.click(".play-btn");
  await wait(900);
  await ev(() => { window.beats = []; window.synthkit.app.meterTaps = new Set([(m) => window.beats.push(m.beat)]); });
  const beat0 = await ev(() => new Promise((r) => setTimeout(() => r(window.beats.at(-1)), 80)));
  await press();
  await wait(1500);
  const quiet = await ev(() => window.synthkit.app.recorder.take.sounded);
  check(quiet === null, "the metronome isn't in the recording");
  const beat1 = await ev(() => window.beats.at(-1));
  await midi(0x90, 60, 100); await wait(300); await midi(0x80, 60, 64); await wait(200);
  await stopAndEnd();
  f = await files();
  check(Math.abs(f.mid.tempo[0][1] - 100) < 0.01 && f.mid.sig[0].join() === "0,4,4", "the MIDI has the tempo and time signature");
  {
    const beat = f.mid.notes[0].tick / f.mid.ppq + Math.floor(beat0 / 4) * 4;
    check(Math.abs(beat - beat1) < 0.35, `the note is on the clock's own beat, counted from the bar line (${beat.toFixed(2)}, clock ${beat1.toFixed(2)})`);
    check(Math.abs(firstSound(f.wav) - f.mid.notes[0].t) < 0.03, "and at the same place in the WAV");
    check(/100bpm$/.test(f.name), "the name has the tempo");
  }
  await ev(() => window.synthkit.app.metronome.set({ on: false }));

  // A tempo change during the take: the MIDI still lines up with the audio.
  await press();
  await midi(0x90, 60, 100); await wait(200); await midi(0x80, 60, 64);
  await wait(300);
  await ev(() => { const a = window.synthkit.app; a.bpm.value = 150; a.bpm.dispatchEvent(new Event("change")); });
  await wait(1200);
  await midi(0x90, 72, 100); await wait(200); await midi(0x80, 72, 64);
  await stopAndEnd();
  f = await files();
  {
    const x = f.wav.left, from = Math.round((f.mid.notes[1].t - 0.05) * f.wav.rate), before = Math.max(...x.slice(from, from + 1500).map(Math.abs)), after = Math.max(...x.slice(from + 2400, from + 7000).map(Math.abs));
    check(f.mid.tempo.length === 2 && Math.abs(f.mid.tempo[1][1] - 150) < 0.01 && after > before * 2 && after > 0.01, `a tempo change is in the MIDI, and notes after it still line up (${before.toFixed(4)} then ${after.toFixed(4)})`);
  }
  await page.click(".play-btn");

  // Record, then Play, then a note: the clock's start is bar 1.
  await silence();
  await press(); await wait(400);
  await page.keyboard.press("Space");
  check(await ev(() => window.synthkit.app.transport.playing) && (await state()) === "recording", "Space after clicking Record starts the clock and leaves the recording on");
  await wait(500);
  await midi(0x90, 60, 100); await wait(150); await midi(0x80, 60, 64);
  await stopAndEnd();
  f = await files();
  check(f.mid.notes[0].t > 0.35 && f.mid.notes[0].t < 0.8 && Math.abs(firstSound(f.wav) - f.mid.notes[0].t) < 0.03, `Play after Record, before the first note: the files start where the clock did (note at ${f.mid.notes[0].t.toFixed(2)} s)`);
  await page.keyboard.press("Space");

  // ---- held notes
  await wait(300);
  await midi(0xb0, 64, 127); await midi(0x90, 48, 90); await wait(200);
  await press(); await wait(300);
  await midi(0x90, 55, 90); await wait(200);
  await midi(0x90, 55, 60); await wait(100);   // pressed again without a release
  await stopAndEnd();
  await midi(0x80, 48, 64); await midi(0x80, 55, 64); await midi(0xb0, 64, 0);
  f = await files();
  check(!f.mid.stuck.length && f.mid.notes.length === 3 && f.mid.notes.find((n) => n.note === 48).tick === 0, "a key held before Record is there from the start, and everything held at Stop ends");
  {
    const p = f.mid.events.filter((e) => (e[1] & 0xf0) === 0xb0 && e[2] === 64).map((e) => e[3]);
    check(p[0] === 127 && p.at(-1) === 0, `the pedal is down at the start and up at the end (${p})`);
  }
  await wait(300);
  await press(); await midi(0xb0, 64, 127); await midi(0x90, 60, 100); await midi(0x93, 64, 100); await wait(200);
  await ev(() => window.synthkit.app.panic()); await wait(300);
  await midi(0x90, 62, 100); await wait(100); await midi(0x80, 62, 64);
  await stopAndEnd();
  f = await files();
  {
    const n60 = f.mid.notes.find((n) => n.note === 60), n62 = f.mid.notes.find((n) => n.note === 62);
    check(!f.mid.stuck.length && n60.t2 < n62.t - 0.2, "Stop all sound ends the notes in the MIDI there");
    check(f.mid.tracks.length === 3 && f.mid.tracks[1].name === "Channel 1" && f.mid.tracks[2].name === "Channel 4", "a track per MIDI channel");
  }

  // ---- a new note ends the tail, and isn't in the take
  await press(); await midi(0x90, 60, 100); await wait(200); await midi(0x80, 60, 64);
  await press(); await wait(30);
  const before = await count();
  await midi(0x90, 72, 100); await wait(150);
  check((await state()) === "idle" && (await count()) === before + 1, "a new note during the tail ends the take");
  await midi(0x80, 72, 64);
  f = await files();
  check(f.mid.notes.length === 1, "and isn't in it");

  // ---- the sound a take keeps
  await wait(200);
  await press(); await wait(100);
  await ev(() => window.synthkit.model.set("filter.cutoff", 500, "ui"));
  await midi(0x90, 60, 100); await wait(200);
  await midi(0x80, 60, 64); await stopAndEnd();
  f = await files();
  check(Math.abs(f.sound.params["filter.cutoff"] - 500) < 1 && !f.changed, "a change before the first note is in the sound kept");
  await press(); await midi(0x90, 60, 100); await wait(100);
  await ev(() => window.synthkit.model.set("filter.cutoff", 4000, "ui")); await wait(100);
  await midi(0x80, 60, 64); await stopAndEnd();
  f = await files();
  check(Math.abs(f.sound.params["filter.cutoff"] - 500) < 1 && f.changed && (await ev(() => /not the MIDI/.test(document.querySelector(".rec-note")?.textContent || ""))), "a change during it isn't, and the take says so");

  // ---- nothing played, the shortcut, plain R
  await silence();
  const n0 = await count();
  await page.keyboard.press("r");
  check((await state()) === "idle", "plain R does nothing");
  await page.keyboard.press("Shift+R");
  await page.waitForFunction(() => window.synthkit.app.recorder.state === "recording");
  await wait(300);
  await page.keyboard.press("Shift+R"); await idle();
  check((await count()) === n0, "Shift+R starts and stops; a take with nothing in it isn't kept");
  // Computer keys and the on-screen keys.
  await page.keyboard.press("Shift+R"); await wait(100);
  await page.keyboard.down("a"); await wait(120); await page.keyboard.up("a");
  await page.locator(".keys").click({ position: { x: 200, y: 60 } });
  await wait(50); await page.keyboard.press("Shift+R"); await wait(40); await page.keyboard.press("Shift+R"); await idle();
  f = await files();
  check(f.mid.notes.length === 2 && !f.mid.stuck.length, "the computer keys and the screen keys are recorded");

  // ---- the list: listening, discarding, leaving
  await page.click(".rec-play");
  check(await ev(() => !!window.synthkit.app.recorder.player), "a take can be listened to");
  await wait(300);
  check(await ev(() => { const p = window.synthkit.app.recorder.player; return !p || p.currentTime > 0; }), "and it plays");
  await ev(() => window.synthkit.app.recorder.listen(null));
  const n1 = await count();
  await page.click('.rec-take .btn:text-is("Discard")');
  check(await page.isVisible('.sk-dialog:has-text("hasn\'t been saved")'), "discarding an unsaved take asks first");
  await page.click('.sk-dialog .btn:text-is("Cancel")');
  check((await count()) === n1, "Cancel keeps it");
  await page.click('.rec-take .btn:text-is("Discard")');
  await page.click('.sk-dialog .btn:text-is("Discard")');
  await wait(50);
  check((await count()) === n1 - 1, "Discard removes it");
  {
    // A stand-in for a long session: no room left.
    await ev(() => { const r = window.synthkit.app.recorder; r.keep = r.takes; r.takes = [{ ...r.takes[0], seconds: 1200 }]; });
    await press(); await wait(100);
    check((await state()) === "idle" && (await ev(() => [...document.querySelectorAll(".toast")].some((t) => /full/.test(t.textContent)))), "with 20 minutes of takes, Record says they're full");
    await ev(() => { const r = window.synthkit.app.recorder; r.takes = [{ ...r.keep[0], seconds: 1199.5 }]; });
    await press(); await midi(0x90, 60, 100);
    await idle();
    await midi(0x80, 60, 64);
    check((await count()) === 2, "reaching 20 minutes ends the take and keeps it");
    await ev(() => { const r = window.synthkit.app.recorder; r.takes = r.keep; r.show(); });
  }
  let asked = 0;
  page.on("dialog", async (d) => { asked++; await (d.type() === "beforeunload" ? d.accept() : d.dismiss()); });
  await page.reload();
  await page.waitForFunction(() => window.synthkit && window.synthkit.model);
  check(asked === 1, "leaving the page with unsaved takes asks first");
  await page.reload();
  await page.waitForFunction(() => window.synthkit && window.synthkit.model);
  check(asked === 1, "and with none, doesn't");

  // ---- a multi keeps the whole multi; a phone's width
  await page.setViewportSize({ width: 390, height: 844 });
  if (await ev(() => window.synthkit.model.multi)) {
    await ev(async () => { const s = window.synthkit.app.sound; await s.load(s.entries().find((e) => e.type === "multi" || e.kind === "multi" || /thirds/i.test(e.name))); });
    const single = await ev(() => window.synthkit.app.sound.isSingle);
    check(!single, "a multi is loaded");
    await press(); await rolling();
    await midi(0x90, 60, 100); await wait(200); await midi(0x80, 60, 64);
    await stopAndEnd();
    f = await files();
    check(f.ext === ".multi.json" && Array.isArray(f.sound.parts), "a multi's take keeps the multi");
    await page.screenshot({ path: path.join(outDir, "takes-phone.png") });
    const box = await page.locator(".rec-pop").boundingBox();
    check(box.x >= 0 && box.x + box.width <= 390 && box.y >= 0, "the list fits a phone");
  }

  await browser.close();
  console.log(failed ? `FAILED: ${failed}` : "OK");
  process.exit(failed ? 1 : 0);
}
main().catch((e) => { console.error(e); process.exit(1); });
