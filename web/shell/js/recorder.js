// Record (PAGE.md §9): what's played, as a take: a WAV of the sound (without
// the metronome), a MIDI file of the playing and the preset or multi. The
// audio thread stamps the audio and the MIDI with one frame count
// (recorder-worklet.js); this lines them up, writes the files and has the
// button and the list of takes. Takes live in memory until the page closes.
// Browser only: in the plugin, the DAW records.

const SK_REC_MAX_SECONDS = 20 * 60;   // every take together (24-bit stereo: about 350 MB at 48 kHz)
const SK_REC_TAIL_WAIT_MS = 12000;    // longer than the longest tail: the audio thread isn't answering
const SK_REC_PPQ = 960;
// What the page sends that changes the sound, but isn't MIDI.
const SK_REC_EDITS = new Set(["param", "patch", "custom", "mod", "shapes", "layout", "multi", "fxBypass", "msg"]);

// ---- files ----------------------------------------------------------------------

// Interleaved floats as packed 24-bit little-endian.
function skPcm24(f) {
  const out = new Uint8Array(f.length * 3);
  for (let i = 0, o = 0; i < f.length; i++) {
    const v = Math.round(Math.max(-1, Math.min(1, f[i])) * 8388607);
    out[o++] = v & 255; out[o++] = (v >> 8) & 255; out[o++] = (v >> 16) & 255;
  }
  return out;
}

function skWavHeader(frames, sampleRate) {
  const b = new DataView(new ArrayBuffer(44)), data = frames * 6;
  const text = (at, s) => { for (let i = 0; i < 4; i++) b.setUint8(at + i, s.charCodeAt(i)); };
  text(0, "RIFF"); b.setUint32(4, 36 + data, true); text(8, "WAVE");
  text(12, "fmt "); b.setUint32(16, 16, true); b.setUint16(20, 1, true); b.setUint16(22, 2, true);
  b.setUint32(24, sampleRate, true); b.setUint32(28, sampleRate * 6, true); b.setUint16(32, 6, true); b.setUint16(34, 24, true);
  text(36, "data"); b.setUint32(40, data, true);
  return new Uint8Array(b.buffer);
}

// A MIDI file (format 1: a tempo track, then a track per channel used).
// tempo: [{ frame, bpm, num, den }…], the first at frame 0; events:
// [[frame, bytes]…] in order. Every note is closed: a key pressed again while
// held ends the first press, and whatever is still down at `stop` ends there,
// pedals included. `end` is the audio's length. All in frames from the start.
function skMidiFile({ name, sampleRate, tempo, events, stop, end }) {
  const segs = [];
  for (const t of tempo) {
    const p = segs[segs.length - 1];
    const tick = p ? p.tick + ((t.frame - p.frame) / sampleRate) * (p.bpm / 60) * SK_REC_PPQ : 0;
    segs.push({ ...t, tick });
  }
  const tickAt = (frame) => {
    let s = segs[0];
    for (const q of segs) { if (q.frame > frame) break; s = q; }
    return Math.round(s.tick + ((frame - s.frame) / sampleRate) * (s.bpm / 60) * SK_REC_PPQ);
  };

  const tracks = new Map();   // channel -> [[tick, bytes]…]
  const open = new Map();     // channel << 7 | note -> the tick it started
  const pedals = new Map();   // channel << 7 | controller, while down
  const put = (tick, bytes) => {
    const ch = bytes[0] & 15;
    if (!tracks.has(ch)) tracks.set(ch, []);
    tracks.get(ch).push([tick, bytes]);
  };
  const close = (key, tick, vel = 64) => {
    put(Math.max(tick, open.get(key) + 1), [0x80 | (key >> 7), key & 127, vel]);
    open.delete(key);
  };
  for (const [frame, d] of events) {
    const tick = tickAt(frame), st = d[0] & 0xf0, key = ((d[0] & 15) << 7) | (d[1] & 127);
    if (st === 0x90 && d[2] > 0) {
      if (open.has(key)) close(key, tick);
      open.set(key, tick);
      put(tick, d);
    } else if (st === 0x80 || st === 0x90) {
      if (open.has(key)) close(key, tick, st === 0x80 ? d[2] : 64);
    } else {
      if (st === 0xb0 && [64, 66, 67, 69].includes(d[1])) { if (d[2]) pedals.set(key, true); else pedals.delete(key); }
      put(tick, st === 0xc0 || st === 0xd0 ? d.slice(0, 2) : d);
    }
  }
  const last = tickAt(stop);
  for (const key of [...open.keys()]) close(key, last);
  for (const key of pedals.keys()) put(last, [0xb0 | (key >> 7), key & 127, 0]);

  const endTick = Math.max(tickAt(end), last + 1);
  const vlq = (n) => { const b = [n & 127]; while ((n >>= 7)) b.unshift((n & 127) | 128); return b; };
  const label = [...skUtf8Encode(name)].slice(0, 120);
  const chunk = (list) => {
    const out = [];
    let at = 0;
    list.map((e, i) => [...e, i]).sort((a, b) => a[0] - b[0] || a[2] - b[2]).forEach(([tick, bytes]) => {
      for (const b of vlq(tick - at)) out.push(b);
      for (const b of bytes) out.push(b);
      at = tick;
    });
    out.push(...vlq(Math.max(0, endTick - at)), 0xff, 0x2f, 0);
    const n = out.length;
    return new Uint8Array([0x4d, 0x54, 0x72, 0x6b, n >>> 24, (n >> 16) & 255, (n >> 8) & 255, n & 255].concat(out));
  };
  const meta = [[0, [0xff, 0x03, label.length, ...label]]];
  segs.forEach((s, i) => {
    const p = segs[i - 1], tick = Math.round(s.tick);
    if (!p || p.num !== s.num || p.den !== s.den) meta.push([tick, [0xff, 0x58, 4, s.num, Math.round(Math.log2(s.den)), Math.round(96 / s.den), 8]]);
    if (!p || p.bpm !== s.bpm) { const us = Math.round(60e6 / s.bpm); meta.push([tick, [0xff, 0x51, 3, us >> 16, (us >> 8) & 255, us & 255]]); }
  });
  const parts = [chunk(meta)];
  const channels = [...tracks.keys()].sort((a, b) => a - b);
  for (const ch of channels) {
    const t = [...skUtf8Encode(channels.length > 1 ? `Channel ${ch + 1}` : name)].slice(0, 120);
    parts.push(chunk([[0, [0xff, 0x03, t.length, ...t]], ...tracks.get(ch)]));
  }
  const head = new Uint8Array([0x4d, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 1, 0, parts.length, SK_REC_PPQ >> 8, SK_REC_PPQ & 255]);
  return new Blob([head, ...parts], { type: "audio/midi" });
}

// ---- a take, from what the audio thread sent ---------------------------------------

class SkTake {
  constructor(sampleRate) {
    this.sampleRate = sampleRate;
    this.chunks = [];       // { frame, n, bytes }, in order, no gaps
    this.frames = 0;
    this.events = [];
    this.tempo = [];
    this.start = null;      // the "start" message
    this.sounded = null;    // the first frame that isn't silent
    this.stop = null;       // where the notes end
    this.end = null;
    this.begun = false;     // a note has been played (the sound to keep is the one it met)
    this.changed = false;   // the sound was changed since
  }
  add(m) {
    const n = m.audio.length / 2;
    if (this.sounded === null)
      for (let i = 0; i < m.audio.length; i++) if (Math.abs(m.audio[i]) > 1e-4) { this.sounded = m.frame + (i >> 1); break; }
    if (n) this.chunks.push({ frame: m.frame, n, bytes: skPcm24(m.audio) });
    this.frames += n;
    this.events.push(...m.events);
    this.tempo.push(...m.tempo);
  }

  // Lines it up. False: nothing was played. A take made with the tempo clock
  // running starts on the bar line at or before Record (or where the clock
  // started, if that came before the first note), so both files sit on a
  // DAW's grid; any other starts with the first note or sound.
  finish(name) {
    if (!this.start) return false;
    const s = this.start, sr = this.sampleRate;
    const stop = this.stop ?? s.frame + this.frames, end = s.frame + this.frames;
    const heldNote = s.held.some((d) => (d[0] & 0xf0) === 0x90);
    const note = this.events.find(([, d]) => (d[0] & 0xf0) === 0x90 && d[2] > 0);
    const onset = heldNote ? s.frame : Math.min(note ? note[0] : Infinity, this.sounded ?? Infinity);
    if (!Number.isFinite(onset) || end <= onset) return false;

    const first = { frame: s.frame, ...s.transport };
    const clock = first.playing ? first : this.tempo.filter((t, i) => t.playing && !(i ? this.tempo[i - 1] : first).playing && t.frame <= onset).pop();
    const from = clock ? clock.frame : onset;     // the audio kept starts here
    const at = clock || [first, ...this.tempo.filter((t) => t.frame <= from)].pop();
    let lead = 0;                                 // silence before it, back to the bar line
    if (clock) {
      const bar = (clock.num * 4) / clock.den;
      lead = Math.round((clock.beat - Math.floor(clock.beat / bar + 1e-6) * bar) * (60 / clock.bpm) * sr);
      lead = Math.max(0, lead);
    }
    const origin = from - lead;

    // The WAV. A take that starts or ends mid-sound gets a very short fade there.
    const parts = [new Uint8Array(lead * 6)];
    const kept = this.chunks.filter((c) => c.frame + c.n > from).map((c) => {
      const skip = Math.max(0, from - c.frame);
      return { frame: c.frame + skip, n: c.n - skip, bytes: c.bytes.subarray(skip * 6) };
    });
    const fade = (first, count, gain) => {
      for (const c of kept) for (let f = Math.max(first, c.frame); f < Math.min(first + count, c.frame + c.n); f++) {
        for (let k = 0; k < 2; k++) {
          const o = (f - c.frame) * 6 + k * 3, b = c.bytes;
          const v = Math.round((((b[o] | (b[o + 1] << 8) | (b[o + 2] << 16)) << 8) >> 8) * gain(f - first));
          b[o] = v & 255; b[o + 1] = (v >> 8) & 255; b[o + 2] = (v >> 16) & 255;
        }
      }
    };
    if (this.sounded !== null && this.sounded <= from && from === s.frame) fade(from, 64, (i) => i / 64);
    const out = Math.min(240, end - from);
    fade(end - out, out, (i) => 1 - (i + 1) / out);
    for (const c of kept) parts.push(c.bytes);
    const frames = lead + end - from;
    this.wav = new Blob([skWavHeader(frames, sr), ...parts], { type: "audio/wav" });
    this.seconds = frames / sr;
    this.bpm = at.bpm;

    // The MIDI, in frames from the same start.
    const rel = (f) => Math.max(from, f) - origin;
    const tempo = [{ frame: 0, bpm: at.bpm, num: at.num, den: at.den }];
    for (const t of this.tempo) {
      const p = tempo[tempo.length - 1];
      if (t.frame > at.frame && t.frame > from && t.frame < stop && (t.bpm !== p.bpm || t.num !== p.num || t.den !== p.den)) tempo.push({ frame: rel(t.frame), bpm: t.bpm, num: t.num, den: t.den });
    }
    this.name = `${name} ${Math.round(at.bpm * 10) / 10}bpm`;
    this.notes = (heldNote ? s.held.filter((d) => (d[0] & 0xf0) === 0x90).length : 0) + this.events.filter(([, d]) => (d[0] & 0xf0) === 0x90 && d[2] > 0).length;
    const events = [...s.held.map((d) => [(d[0] & 0xf0) === 0x90 ? rel(from) : 0, d]), ...this.events.map(([f, d]) => [rel(f), d])];
    this.mid = skMidiFile({ name, sampleRate: sr, tempo, events, stop: Math.max(rel(stop), 0), end: frames });
    this.chunks = this.events = this.tempo = null;   // the files hold it all now
    return true;
  }
}

// ---- the button and the takes ---------------------------------------------------

class Recorder {
  constructor(app) {
    this.app = app;
    this.takes = [];          // newest first
    this.take = null;         // the one being recorded
    this.state = "idle";      // idle, starting, recording, finishing
    this.pop = null;
    this.playing = null;      // the take being listened to
    this.placed = false;
    this.build();
    app.audio.onRecord = (m) => this.receive(m);
    app.audio.onSend = (m) => this.sending(m);
    document.addEventListener("keydown", (e) => {
      if (e.code !== "KeyR" || !e.shiftKey || e.ctrlKey || e.metaKey || e.altKey || e.repeat || !this.placed) return;
      const t = e.target;
      if (t && ((t.tagName === "INPUT" && !/^(checkbox|radio|button|range)$/.test(t.type)) || /^(TEXTAREA|SELECT)$/.test(t.tagName) || t.isContentEditable)) return;
      e.preventDefault();
      this.toggle();
    });
    window.addEventListener("beforeunload", (e) => {
      if (this.state === "idle" && this.takes.every((t) => t.saved)) return;
      e.preventDefault();
      e.returnValue = "";   // (older browsers need this to ask)
    });
  }

  build() {
    this.label = h("span", { class: "rec-label", text: "Record" });
    this.btn = h("button", { type: "button", class: "btn rec-btn", "aria-pressed": "false", onclick: (e) => {
      if (e.detail) this.btn.blur();   // Space after a click is still Play, not Record again
      this.toggle();
    } }, h("span", { class: "rec-dot", "aria-hidden": "true" }), this.label);
    this.more = h("button", { type: "button", class: "btn btn-quiet btn-icon rec-more", hidden: true, "aria-haspopup": "dialog", "aria-expanded": "false",
      onclick: () => (this.pop ? this.close() : this.open()) }, "▾");
    this.el = h("span", { class: "rec" }, this.btn, this.more);
    this.show();
  }
  // The button's element, for the page to put somewhere: Shift+R works from then on.
  place() { this.placed = true; return this.el; }

  show() {
    const s = this.state, on = s === "recording" || s === "starting";
    this.btn.setAttribute("aria-pressed", String(on));
    this.btn.classList.toggle("is-on", on);
    this.btn.classList.toggle("is-finishing", s === "finishing");
    this.btn.title = on ? "Stop recording (Shift+R)"
      : s === "finishing" ? "Recording the end of the sound as it fades. Click to end the take now (Shift+R)"
        : "Record what you play, as audio and MIDI (Shift+R)";
    this.btn.setAttribute("aria-label", on ? "Stop recording" : s === "finishing" ? "Finishing the take: end it now" : "Record");
    this.clock();
    this.more.hidden = !this.takes.length;
    const n = this.takes.length;
    this.more.title = `${n} ${n === 1 ? "take" : "takes"}`;
    this.more.setAttribute("aria-label", this.more.title);
  }
  clock() {
    const text = this.state === "idle" ? "Record" : this.state === "finishing" ? "Finishing" : Recorder.time(this.take && this.take.frames ? this.take.frames / this.take.sampleRate : 0);
    if (this.label.textContent !== text) this.label.textContent = text;
  }
  static time(s) { s = Math.floor(s); return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`; }

  toggle() {
    if (this.state === "idle") this.start();
    else if (this.state === "recording") this.stop();
    else if (this.state === "finishing") this.end();
  }

  async start() {
    if (this.room() <= 0) { this.app.toast("The takes are full (20 minutes). Save the ones you want, then discard some.", "warn"); this.open(); return; }
    this.close();
    this.listen(null);
    this.state = "starting";
    this.show();
    if (!this.app.audio.running) await this.app.startAudio();
    if (!this.app.audio.running) { this.state = "idle"; this.show(); return; }   // (startAudio said why)
    this.take = new SkTake(this.app.audio.ctx.sampleRate);
    this.take.sound = this.sound();
    this.take.when = new Date();
    this.state = "recording";
    this.app.audio.send({ t: "rec", cmd: "start" });
    this.show();
  }
  // The notes end here; the take ends once the sound has faded.
  stop() {
    this.state = "finishing";
    this.app.audio.send({ t: "rec", cmd: "stop" });
    this.expect(SK_REC_TAIL_WAIT_MS);
    this.show();
  }
  end() {
    this.app.audio.send({ t: "rec", cmd: "end" });
    this.expect(1000);
  }
  // If the audio thread doesn't answer (the device went away), keep what arrived.
  expect(ms) {
    clearTimeout(this.timer);
    this.timer = setTimeout(() => this.finish(), ms);
  }

  // Frames left before the takes are full.
  room() {
    const used = this.takes.reduce((s, t) => s + t.seconds, 0) + (this.take ? this.take.frames / this.take.sampleRate : 0);
    return SK_REC_MAX_SECONDS - used;
  }

  // From the audio thread (recorder-worklet.js).
  receive(m) {
    const t = this.take;
    if (!t) return;
    if (m.k === "start") {
      t.start = m;
      if (m.held.some((d) => (d[0] & 0xf0) === 0x90)) t.begun = true;
    } else if (!t.start) return;   // the end of an earlier take that was given up on
    else if (m.k === "chunk") {
      t.add(m);
      this.clock();
      if (this.state === "recording" && this.room() <= 0) {
        this.state = "finishing";
        this.app.toast("Recording stopped: the takes are full (20 minutes).", "warn");
        this.end();
        this.show();
      }
    } else if (m.k === "stop") t.stop = m.frame;
    else if (m.k === "end") this.finish();
  }

  // Something is about to go to the synth: the sound a take keeps is the one
  // its first note met; changes after that are only in the audio.
  sending(m) {
    const t = this.take;
    if (!t || this.state !== "recording") return;
    if (m.t === "midi") {
      if (!t.begun && (m.d[0] & 0xf0) === 0x90 && m.d[2] > 0) { t.begun = true; t.changed = false; t.sound = this.sound(); }
    } else if (SK_REC_EDITS.has(m.t)) t.changed = true;
  }

  // The preset or multi as it is now, as Export writes it.
  sound() {
    const { model, sound } = this.app;
    if (sound && !sound.isSingle) {
      const name = sound.shown().name || "Multi";
      return { name, ext: ".multi.json", text: JSON.stringify(model.multiSave(name), null, 2) + "\n" };
    }
    const patch = model.savePatch();
    return { name: patch.name || model.info.synth.name, ext: ".json", text: JSON.stringify(patch, null, 2) + "\n" };
  }

  finish() {
    clearTimeout(this.timer);
    const t = this.take;
    if (!t) return;
    this.take = null;
    this.state = "idle";
    const p = (n) => String(n).padStart(2, "0"), d = t.when;
    const name = `${t.sound.name.replace(/[\\/:*?"<>|\x00-\x1f]+/g, " ").trim() || "Take"} ${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}-${p(d.getMinutes())}`;
    if (!t.finish(name)) {
      this.app.toast("Nothing was recorded: no notes and no sound.");
      this.show();
      return;
    }
    for (let k = 2, base = t.name; this.takes.some((o) => o.name === t.name); k++) t.name = `${base} ${k}`;
    this.takes.unshift(t);
    this.show();
    this.open();
  }

  // ---- saving and listening ------------------------------------------------------

  static files = {
    wav: (t) => [t.wav, ".wav"],
    mid: (t) => [t.mid, ".mid"],
    sound: (t) => [new Blob([t.sound.text], { type: "application/json" }), t.sound.ext],
  };
  save(t, kinds) {
    // A little apart: some browsers drop downloads started at the same moment.
    kinds.forEach((k, i) => setTimeout(() => {
      const [blob, ext] = Recorder.files[k](t);
      const a = h("a", { href: URL.createObjectURL(blob), download: t.name + ext });
      document.body.append(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(a.href), 60000);
    }, i * 250));
    t.saved = true;
    this.fill();
  }
  async discard(t) {
    if (!t.saved) {
      const c = await skDialog({ title: "Discard this take?", message: `“${t.name}” hasn't been saved.`,
        buttons: [{ label: "Cancel", value: "cancel" }, { label: "Discard", value: "discard", danger: true }] });
      if (c !== "discard") return;
    }
    if (this.playing === t) this.listen(null);
    this.takes = this.takes.filter((o) => o !== t);
    this.show();
    if (this.takes.length) this.fill(); else this.close();
  }
  // Plays a take back (null: stops). It isn't part of the synth's output, so it can't end up in a recording.
  listen(t) {
    if (this.player) { this.player.pause(); URL.revokeObjectURL(this.player.src); this.player = null; }
    this.playing = t;
    if (t) {
      this.player = h("audio", { src: URL.createObjectURL(t.wav) });
      this.player.addEventListener("ended", () => { if (this.playing === t) this.listen(null); });
      this.player.play().catch((err) => { if (this.playing === t) { this.listen(null); this.app.toast(`The take couldn't play: ${err.message}`, "error"); } });
    }
    this.fill();
  }

  open() {
    this.close();
    if (!this.takes.length) return;
    this.pop = h("div", { class: "menu rec-pop", role: "dialog", "aria-label": "Takes" });
    document.body.append(this.pop);
    this.fill();
    this.more.setAttribute("aria-expanded", "true");
    this.onDoc = (e) => { if (this.pop && !this.pop.contains(e.target) && !this.el.contains(e.target) && !(e.target.closest && e.target.closest(".sk-dialog-back"))) this.close(); };
    this.onKey = (e) => { if (e.key === "Escape") this.close(); };
    setTimeout(() => { if (this.pop) { document.addEventListener("pointerdown", this.onDoc); document.addEventListener("keydown", this.onKey); } });
  }
  close() {
    if (!this.pop) return;
    this.pop.remove();
    this.pop = null;
    this.more.setAttribute("aria-expanded", "false");
    document.removeEventListener("pointerdown", this.onDoc);
    document.removeEventListener("keydown", this.onKey);
  }
  fill() {
    if (!this.pop) return;
    const row = (t) => {
      const on = this.playing === t;
      const btn = (label, title, kinds) => h("button", { type: "button", class: "btn btn-small", title, onclick: () => this.save(t, kinds) }, label);
      return h("div", { class: "rec-take" },
        h("div", { class: "rec-head" },
          h("button", { type: "button", class: "btn btn-icon rec-play", "aria-label": on ? "Stop" : "Listen", title: on ? "Stop" : "Listen", onclick: () => this.listen(on ? null : t) }, on ? "■" : "▶"),
          h("div", { class: "rec-what" },
            h("div", { class: "rec-name", text: t.name, title: t.name }),
            h("div", { class: "rec-info", text: `${Recorder.time(Math.round(t.seconds))} · ${t.notes} ${t.notes === 1 ? "note" : "notes"}${t.saved ? " · saved" : ""}` }))),
        t.changed ? h("p", { class: "rec-note", text: "You changed the sound during this take. Those moves are in the WAV, not the MIDI." }) : null,
        h("div", { class: "rec-actions" },
          h("button", { type: "button", class: "btn btn-small btn-primary", title: "Download the WAV, the MIDI and the sound", onclick: () => this.save(t, ["wav", "mid", "sound"]) }, "Save all"),
          btn("WAV", "Download the audio", ["wav"]),
          btn("MIDI", "Download the notes", ["mid"]),
          btn("Sound", "Download the preset or multi, to import in the plugin or here", ["sound"]),
          h("span", { class: "rec-gap" }),
          h("button", { type: "button", class: "btn btn-small btn-quiet", onclick: () => this.discard(t) }, "Discard")));
    };
    this.pop.replaceChildren(...this.takes.map(row));
    // Under the button, or above it when the tempo bar is near the bottom.
    const r = this.el.getBoundingClientRect(), w = this.pop.offsetWidth, hh = this.pop.offsetHeight;
    const below = r.bottom + 6 + hh <= window.innerHeight - 8;
    this.pop.style.left = `${Math.max(8, Math.min(window.innerWidth - w - 8, r.left))}px`;
    this.pop.style.top = `${Math.max(8, below ? r.bottom + 6 : r.top - hh - 6)}px`;
  }
}
