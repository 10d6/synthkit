// The spectrum analyser: the output's frequencies, live. A small button in the
// page's header opens it as a popover under the header, like a multi's FX
// popover (rack.js): it floats until a click elsewhere, or it can be pinned
// open, docked under the header. Pinned or not is a preference
// (synthkit:spectrumPinned), not part of the sound.
//
// The output's spectrum comes from one SkSpectrumSource (app.spectrum.source),
// shared with the EQ's curve (eq.js), which draws it faintly behind: in the
// browser it reads the worklet's output through an AnalyserNode (8192
// samples; the node is only connected while something shows a spectrum). In
// the plugin the page has no audio of its own, so it uses the scope trace in
// each meter frame (1024 samples) and the plugin's sample rate. Both go
// through the same FFT, so the picture reads the same: a full-scale sine is
// 0 dB. SkSpectrumCurve folds a spectrum into a display's pixel columns and
// smooths it, for each display.

const SK_SPEC = {
  fMin: 20, fMax: 20000,
  dbTop: 6, dbBottom: -96,
  browserSize: 8192,
  riseS: 0.01, fallS: 0.14,      // how fast the curve follows a level going up / down
  holdS: 1.2, holdFallDb: 18,    // peaks hold this long, then fall this many dB a second
};

// A radix-2 FFT of a real signal, windowed (4-term Blackman-Harris: its
// sidelobes are below the bottom of the display), giving each bin's level in
// dB, scaled so a full-scale sine reads 0 dB.
class SkFft {
  constructor(n) {
    this.n = n;
    this.re = new Float32Array(n);
    this.im = new Float32Array(n);
    this.db = new Float32Array(n / 2 + 1);
    this.win = new Float32Array(n);
    let sum = 0;
    for (let i = 0; i < n; i++) {
      const x = (2 * Math.PI * i) / (n - 1);
      const w = 0.35875 - 0.48829 * Math.cos(x) + 0.14128 * Math.cos(2 * x) - 0.01168 * Math.cos(3 * x);
      this.win[i] = w;
      sum += w;
    }
    this.scale = 2 / sum;
    this.rev = new Uint32Array(n);
    const bits = Math.log2(n);
    for (let i = 0; i < n; i++) {
      let r = 0;
      for (let b = 0; b < bits; b++) r |= ((i >> b) & 1) << (bits - 1 - b);
      this.rev[i] = r;
    }
    this.cos = new Float32Array(n / 2);
    this.sin = new Float32Array(n / 2);
    for (let i = 0; i < n / 2; i++) { this.cos[i] = Math.cos((2 * Math.PI * i) / n); this.sin[i] = -Math.sin((2 * Math.PI * i) / n); }
  }
  // input: the last n samples (an array or typed array, at least n long).
  run(input) {
    const { n, re, im, win, rev, cos, sin } = this;
    const off = input.length - n;
    for (let i = 0; i < n; i++) { re[rev[i]] = (input[off + i] || 0) * win[i]; im[rev[i]] = 0; }
    for (let size = 2; size <= n; size <<= 1) {
      const half = size >> 1, step = n / size;
      for (let s = 0; s < n; s += size) {
        for (let k = 0; k < half; k++) {
          const c = cos[k * step], si = sin[k * step];
          const a = s + k, b = a + half;
          const tr = re[b] * c - im[b] * si, ti = re[b] * si + im[b] * c;
          re[b] = re[a] - tr; im[b] = im[a] - ti;
          re[a] += tr; im[a] += ti;
        }
      }
    }
    for (let i = 0; i <= n / 2; i++) {
      const m = Math.hypot(re[i], im[i]) * this.scale;
      this.db[i] = m > 1e-9 ? 20 * Math.log10(m) : -180;
    }
    return this.db;
  }
}

// The output's spectrum, for whatever shows one. Each display wants it while
// it shows (want(key, true)), and reads it each animation frame; displays
// reading in the same frame share one FFT.
class SkSpectrumSource {
  constructor(app) {
    this.app = app;
    this.wanted = new Set();
    this.ffts = new Map();
    this.fresh = null;       // { data, rate } from the plugin's meter frames
    this.cache = { at: -1, s: null };
  }
  want(key, on) {
    if (on) this.wanted.add(key); else this.wanted.delete(key);
    if (!this.wanted.size) { this.untap(); this.fresh = null; }
  }
  active() { return this.wanted.size > 0; }
  // Whether there's sound to show: the browser's audio running, or the plugin.
  live() { return !!(this.app.host || this.app.audio.running); }

  // The browser's own audio: an AnalyserNode on the worklet's output.
  tap() {
    const a = this.app.audio;
    if (this.app.host || !a.ctx || !a.node || !a.running || typeof a.ctx.createAnalyser !== "function") return null;
    if (!this.analyser || this.analyserNode !== a.node) {
      this.untap();
      this.analyser = a.ctx.createAnalyser();
      this.analyser.fftSize = SK_SPEC.browserSize;
      this.analyser.smoothingTimeConstant = 0;
      this.analyserNode = a.node;
      this.buf = new Float32Array(SK_SPEC.browserSize);
      a.node.connect(this.analyser);
    }
    return this.analyser;
  }
  untap() {
    if (!this.analyser) return;
    try { this.analyserNode.disconnect(this.analyser); } catch (e) {}
    this.analyser = this.analyserNode = null;
  }
  // Each meter frame (app.meter): the plugin's scope trace, when there's no
  // AnalyserNode to read.
  meter(mtr) {
    if (!this.active() || this.analyser || !mtr.scope || !mtr.scope.length) return;
    const rate = mtr.sampleRate || (this.app.audio.ctx && this.app.audio.ctx.sampleRate) || 48000;
    this.fresh = { data: mtr.scope, rate };
  }
  fft(n) { if (!this.ffts.has(n)) this.ffts.set(n, new SkFft(n)); return this.ffts.get(n); }

  // The newest spectrum, { db, rate, n }, or null if there's nothing new.
  // `now` is the animation frame's time: a second read in the same frame gets
  // the same spectrum.
  read(now) {
    if (now === this.cache.at) return this.cache.s;
    let s = null;
    const an = this.tap();
    if (an) {
      an.getFloatTimeDomainData(this.buf);
      s = { db: this.fft(this.buf.length).run(this.buf), rate: an.context.sampleRate, n: this.buf.length };
    } else if (this.fresh) {
      const { data, rate } = this.fresh;
      this.fresh = null;
      let n = 1;
      while (n * 2 <= data.length) n *= 2;
      if (n >= 64) s = { db: this.fft(n).run(data), rate, n };
    }
    this.cache = { at: now, s };
    return s;
  }
}

// A spectrum as one display shows it: a level per pixel column across
// SK_SPEC.fMin…fMax (log), following the sound (fast up, slower down), and
// with `peaks`, each column's held peak.
class SkSpectrumCurve {
  constructor() { this.cols = null; this.peaks = null; this.peakAt = null; }
  static xToHz(x, w) { return SK_SPEC.fMin * Math.pow(SK_SPEC.fMax / SK_SPEC.fMin, x / w); }

  // Folds a spectrum into `cols` columns (the loudest bin in a column; a
  // column narrower than a bin reads between bins) and moves the curve and
  // the held peaks toward it. s null: nothing new (the curve falls, unless
  // `hold`).
  update(s, dt, now, width, hold = false) {
    const cols = Math.max(2, Math.round(width));
    if (!this.cols || this.cols.length !== cols) {
      this.cols = new Float32Array(cols).fill(SK_SPEC.dbBottom - 20);
      this.peaks = new Float32Array(cols).fill(SK_SPEC.dbBottom - 20);
      this.peakAt = new Float64Array(cols);
    }
    if (!s && hold) return;
    const target = new Float32Array(cols).fill(SK_SPEC.dbBottom - 20);
    if (s) {
      const binHz = s.rate / s.n, top = s.db.length - 1;
      for (let x = 0; x < cols; x++) {
        const f0 = SkSpectrumCurve.xToHz(x, cols), f1 = SkSpectrumCurve.xToHz(x + 1, cols);
        const b0 = f0 / binHz, b1 = f1 / binHz;
        if (b0 >= top) break;
        let v;
        if (Math.floor(b1) > Math.ceil(b0)) {
          v = -Infinity;
          for (let b = Math.ceil(b0), e = Math.min(top, Math.floor(b1)); b <= e; b++) if (s.db[b] > v) v = s.db[b];
        } else {
          const c = (b0 + b1) / 2, i = Math.min(top - 1, Math.floor(c)), t = c - i;
          v = s.db[i] * (1 - t) + s.db[i + 1] * t;
        }
        target[x] = v;
      }
    }
    const rise = 1 - Math.exp(-dt / SK_SPEC.riseS), fall = 1 - Math.exp(-dt / SK_SPEC.fallS);
    for (let x = 0; x < cols; x++) {
      const t = target[x], c = this.cols[x];
      this.cols[x] = c + (t - c) * (t > c ? rise : fall);
      if (this.cols[x] >= this.peaks[x]) { this.peaks[x] = this.cols[x]; this.peakAt[x] = now; }
      else if (now - this.peakAt[x] > SK_SPEC.holdS * 1000) this.peaks[x] -= SK_SPEC.holdFallDb * dt;
    }
  }
}

class Spectrum {
  constructor(app) {
    this.app = app;
    this.key = "synthkit:spectrumPinned";
    this.floating = false;
    this.frozen = false;
    this.source = new SkSpectrumSource(app);
    this.curve = new SkSpectrumCurve();
    this.hover = -1;         // the pointer's x over the canvas, or -1
    this.last = 0;
    this.raf = 0;

    this.btn = h("button", { type: "button", class: "pop-toggle pop-toggle-sm spectrum-btn", "aria-expanded": "false", title: "Spectrum analyser",
      onclick: () => this.toggle() }, skIcon(SK_ICON.spectrum, { size: 15 }), h("span", { text: "Spectrum" }));

    this.canvas = h("canvas", { class: "spectrum-canvas", role: "img", "aria-label": "The output's spectrum" });
    this.canvas.addEventListener("pointermove", (e) => { this.hover = e.clientX - this.canvas.getBoundingClientRect().left; if (this.frozen) this.draw(); });
    this.canvas.addEventListener("pointerleave", () => { this.hover = -1; if (this.frozen) this.draw(); });
    this.freezeBtn = h("button", { type: "button", class: "btn btn-quiet spectrum-freeze", "aria-pressed": "false", title: "Hold the picture still",
      onclick: () => this.setFrozen(!this.frozen) }, "Freeze");
    this.pinBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon pop-pin", onclick: () => this.setPinned(!this.pinned()) }, skIcon(SK_ICON.pin));
    const closeBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon pop-close", title: "Close", "aria-label": "Close the spectrum analyser", onclick: () => this.close() }, skIcon(SK_ICON.close));
    const info = "The output's frequencies as they play: low on the left, high on the right, louder higher up (0 dB is a full-scale sine). " +
      "The thin line holds each peak for a moment. Point at it to read a frequency, its nearest note and its level; Freeze holds the picture still.";
    const head = h("div", { class: "pop-head" },
      h("h2", { class: "pop-title" }, h("span", { text: "Spectrum" }), skInfoButton(info, "Spectrum")),
      h("span", { class: "pop-spacer" }), this.freezeBtn, this.pinBtn, closeBtn);
    this.root = h("section", { class: "sound-pop spectrum-pop", id: "sk-spectrum", "aria-label": "Spectrum analyser", hidden: true }, head, h("div", { class: "spectrum-view" }, this.canvas));
    this.btn.setAttribute("aria-controls", "sk-spectrum");

    // Where it shows: floating over the page just under the header, or pinned
    // in the page's flow there.
    this.slot = h("div", { class: "spectrum-slot" });
    this.dock = h("div", { class: "spectrum-dock", hidden: true });

    document.addEventListener("pointerdown", (e) => {
      if (!this.floating) return;
      if (this.root.contains(e.target) || this.btn.contains(e.target) || e.target.closest(".pop-toggle, .menu, .sk-dialog-back, .info-pop")) return;
      this.floating = false;
      this.show();
    }, true);
    document.addEventListener("keydown", (e) => { if (e.key === "Escape" && this.floating) { this.floating = false; this.show(); } });
    skStore.on(this.key, () => this.show());   // another plugin window pinned or unpinned it
    window.addEventListener("resize", () => { if (this.isOpen()) this.draw(); });
    this.show();
  }

  pinned() { return !!skStore.get(this.key, false); }
  isOpen() { return this.pinned() || this.floating; }

  // The header's button: open it floating, or close it (pinned or not).
  toggle() {
    if (this.pinned()) { this.setPinned(false); this.floating = false; this.show(); return; }
    this.floating = !this.floating;
    this.show();
  }
  close() {
    if (this.pinned()) skStore.set(this.key, false);
    this.floating = false;
    this.show();
  }
  setPinned(on) {
    skStore.set(this.key, !!on);
    this.floating = !on;   // unpinned: it stays open, floating, until a click elsewhere
    this.show();
  }
  setFrozen(on) {
    this.frozen = !!on;
    this.freezeBtn.setAttribute("aria-pressed", String(this.frozen));
    this.freezeBtn.classList.toggle("is-on", this.frozen);
    this.freezeBtn.title = this.frozen ? "Frozen: click to follow the sound again" : "Hold the picture still";
  }

  show() {
    const pin = this.pinned(), open = pin || this.floating;
    if (pin) this.floating = false;
    this.root.hidden = !open;
    this.root.classList.toggle("is-pinned", pin);
    const t = pin ? "Unpin the spectrum (closes when you click elsewhere)" : "Pin open";
    this.pinBtn.title = t;
    this.pinBtn.setAttribute("aria-label", t);
    this.pinBtn.setAttribute("aria-pressed", String(pin));
    this.pinBtn.classList.toggle("is-on", pin);
    const where = pin ? this.dock : this.slot;
    if (this.root.parentNode !== where) where.append(this.root);
    this.dock.hidden = !pin;
    this.btn.classList.toggle("is-open", open);
    this.btn.setAttribute("aria-expanded", String(open));
    if (open) this.run(); else this.stop();
  }

  // The plugin's meter frames, for the source (app.meter).
  meter(mtr) { if (!this.frozen) this.source.meter(mtr); }

  // ---- drawing ----------------------------------------------------------------

  run() {
    if (this.raf) return;
    this.last = performance.now();
    this.source.want(this, true);
    const frame = (now) => {
      this.raf = requestAnimationFrame(frame);
      const dt = Math.min(0.1, (now - this.last) / 1000);
      this.last = now;
      // Without new data (the plugin sends ~30 frames a second) the curve holds.
      if (!this.frozen) this.curve.update(this.source.read(now), dt, now, this.size().w, !!this.app.host);
      this.draw();
    };
    this.raf = requestAnimationFrame(frame);
  }
  stop() {
    if (this.raf) cancelAnimationFrame(this.raf);
    this.raf = 0;
    this.source.want(this, false);
  }

  size() {
    const c = this.canvas, dpr = window.devicePixelRatio || 1;
    const w = Math.max(1, c.clientWidth), ht = Math.max(1, c.clientHeight);
    if (c.width !== Math.round(w * dpr) || c.height !== Math.round(ht * dpr)) { c.width = Math.round(w * dpr); c.height = Math.round(ht * dpr); }
    return { w, ht, dpr };
  }
  xToHz(x, w) { return SK_SPEC.fMin * Math.pow(SK_SPEC.fMax / SK_SPEC.fMin, x / w); }
  hzToX(f, w) { return (Math.log(f / SK_SPEC.fMin) / Math.log(SK_SPEC.fMax / SK_SPEC.fMin)) * w; }

  draw() {
    const { w, ht, dpr } = this.size();
    const g = this.canvas.getContext("2d");
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, ht);
    const cs = getComputedStyle(this.canvas);
    const accent = cs.color, grid = cs.getPropertyValue("--edge").trim() || "#888", soft = cs.getPropertyValue("--ink-soft").trim() || "#999";
    const { dbTop, dbBottom } = SK_SPEC;
    const y = (db) => ((dbTop - db) / (dbTop - dbBottom)) * ht;
    g.font = "10px " + (cs.fontFamily || "sans-serif");
    g.lineWidth = 1;
    // The grid: every 12 dB, and the frequencies.
    g.strokeStyle = grid;
    g.fillStyle = soft;
    g.textBaseline = "top";
    for (let db = 0; db > dbBottom; db -= 12) {
      const yy = Math.round(y(db)) + 0.5;
      g.beginPath(); g.moveTo(0, yy); g.lineTo(w, yy); g.stroke();
      g.fillText(db === 0 ? "0 dB" : "−" + Math.abs(db), 4, yy + 2);
    }
    const labels = { 50: "50", 100: "100", 200: "200", 500: "500", 1000: "1k", 2000: "2k", 5000: "5k", 10000: "10k" };
    for (const dec of [10, 100, 1000, 10000]) {
      for (let m = 1; m <= 9; m++) {
        const f = dec * m;
        if (f < SK_SPEC.fMin || f > SK_SPEC.fMax) continue;
        const xx = Math.round(this.hzToX(f, w)) + 0.5;
        g.globalAlpha = labels[f] ? 1 : 0.45;
        g.beginPath(); g.moveTo(xx, 0); g.lineTo(xx, ht); g.stroke();
        g.globalAlpha = 1;
        if (labels[f]) { g.textBaseline = "bottom"; g.fillText(labels[f], xx + 3, ht - 3); g.textBaseline = "top"; }
      }
    }
    if (!this.source.live()) {
      g.textAlign = "center"; g.textBaseline = "middle"; g.font = "13px " + (cs.fontFamily || "sans-serif");
      g.fillText("Sound is off: click anywhere to start it", w / 2, ht / 2);
      g.textAlign = "start";
      return;
    }
    const cols = this.curve.cols, peaks = this.curve.peaks;
    if (!cols) return;
    const n = cols.length, sx = w / n;
    const yc = (v) => Math.max(-1, Math.min(ht + 1, y(v)));
    // The curve, filled.
    g.beginPath();
    g.moveTo(0, ht + 1);
    for (let x = 0; x < n; x++) g.lineTo((x + 0.5) * sx, yc(cols[x]));
    g.lineTo(w, ht + 1);
    g.closePath();
    const fill = g.createLinearGradient(0, 0, 0, ht);
    fill.addColorStop(0, accent);
    fill.addColorStop(1, "transparent");
    g.globalAlpha = 0.35; g.fillStyle = fill; g.fill(); g.globalAlpha = 1;
    g.beginPath();
    for (let x = 0; x < n; x++) { const px = (x + 0.5) * sx, py = yc(cols[x]); if (x) g.lineTo(px, py); else g.moveTo(px, py); }
    g.strokeStyle = accent; g.lineWidth = 1.5; g.stroke();
    // The held peaks.
    g.beginPath();
    for (let x = 0; x < n; x++) { const px = (x + 0.5) * sx, py = yc(peaks[x]); if (x) g.lineTo(px, py); else g.moveTo(px, py); }
    g.strokeStyle = soft; g.lineWidth = 1; g.globalAlpha = 0.8; g.stroke(); g.globalAlpha = 1;
    // The pointer's frequency, note and level.
    if (this.hover >= 0 && this.hover <= w) {
      const xx = Math.round(this.hover) + 0.5, f = this.xToHz(this.hover, w);
      const lv = cols[Math.max(0, Math.min(n - 1, Math.floor(this.hover / sx)))];
      g.strokeStyle = soft; g.beginPath(); g.moveTo(xx, 0); g.lineTo(xx, ht); g.stroke();
      const text = `${skHzText(f)} · ${skNoteText(f)} · ${lv <= dbBottom ? "silent" : (lv < 0 ? "−" : "") + Math.abs(lv).toFixed(1) + " dB"}`;
      g.font = "11px " + (cs.fontFamily || "sans-serif");
      const tw = g.measureText(text).width + 12;
      const bx = Math.min(w - tw - 4, Math.max(4, this.hover + 8));
      g.fillStyle = cs.getPropertyValue("--panel").trim() || "#222";
      g.strokeStyle = grid;
      g.beginPath(); g.rect(bx, 6, tw, 20); g.fill(); g.stroke();
      g.fillStyle = cs.getPropertyValue("--ink").trim() || "#eee";
      g.textBaseline = "middle";
      g.fillText(text, bx + 6, 16.5);
    }
  }
}

function skHzText(f) { return f >= 1000 ? `${(f / 1000).toFixed(f >= 10000 ? 1 : 2)} kHz` : `${Math.round(f)} Hz`; }
// The nearest note (A4 = 440 Hz) and how far off it is, in cents.
function skNoteText(f) {
  const m = 69 + 12 * Math.log2(f / 440), n = Math.round(m), c = Math.round((m - n) * 100);
  const name = SK_KEY_NAMES[((n % 12) + 12) % 12] + (Math.floor(n / 12) - 1);
  return c ? `${name} ${c > 0 ? "+" : "−"}${Math.abs(c)} ct` : name;
}
