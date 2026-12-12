// The EQ (dsp::Eq, API.md §8c) on the page: its response curve, with a point
// per band to drag, and its knobs. Behind the curve, faintly, the output's
// spectrum as it plays (spectrum.js's source, shared with the header's
// analyser), while the EQ is on screen; its corner button turns that off
// (a preference, synthkit:eqSpectrum). A synth's own EQ is a layout control,
// { "type": "eq", "prefix": "eq." }, over parameters named by the convention
// below; the multi's EQ (§5b) is the same view over a model of the layout's
// "eq" (skEqModel), in the FX popover.
//
// The parameters, after the prefix: on, hp, hp.slope, lp, lp.slope, and for
// each band (low, mid, high) .freq, .gain and .q. One that a synth leaves out
// just isn't shown.

const SK_EQ_BANDS = [
  { key: "low", name: "Low", def: 120 },
  { key: "mid", name: "Mid", def: 1000 },
  { key: "high", name: "High", def: 6000 },
];
const SK_EQ_SLOPES = ["12 dB/oct", "24 dB/oct", "48 dB/oct"];
const SK_EQ_SLOPE_DB = [12, 24, 48];
const SK_EQ = {
  fMin: 20, fMax: 20000, dbMax: 20,
  lowCutOff: 20, highCutOff: 20000,
  butterQ: [[0.70710678], [0.5411961, 1.30656296], [0.50979558, 0.60134489, 0.89997622, 2.56291545]],
};

// The response at hz, in dB: the same formula as dsp::Eq::responseDb.
// s: { hp, hpSlope, lp, lpSlope, bands: [{ freq, gain, q }] }; a field left
// undefined is at its default (off, or 0 dB).
function skEqResponseDb(s, hz, sr = 48000) {
  let re = 1, im = 0;
  const stage = (kind, fc, q, gainDb) => {
    const g = Math.tan(Math.PI * Math.min(Math.max(fc, 10), sr * 0.49) / sr);
    const w = Math.tan(Math.PI * Math.min(hz, sr * 0.4999) / sr) / g;
    let k = 1 / q, A2 = 1;
    if (kind === "bell") { A2 = Math.pow(10, gainDb / 20); k = 1 / (q * Math.sqrt(A2)); }
    const dr = 1 - w * w, di = k * w;
    let nr, ni;
    if (kind === "lp") { nr = 1; ni = 0; } else if (kind === "hp") { nr = -w * w; ni = 0; } else { nr = 1 - w * w; ni = k * A2 * w; }
    const d = dr * dr + di * di;
    const ar = (nr * dr + ni * di) / d, ai = (ni * dr - nr * di) / d;
    const r = re * ar - im * ai;
    im = re * ai + im * ar;
    re = r;
  };
  if (s.hp !== undefined && s.hp > SK_EQ.lowCutOff) for (const q of SK_EQ.butterQ[s.hpSlope ?? 1]) stage("hp", s.hp, q, 0);
  if (s.lp !== undefined && s.lp < SK_EQ.highCutOff) for (const q of SK_EQ.butterQ[s.lpSlope ?? 1]) stage("lp", s.lp, q, 0);
  for (const b of s.bands || []) if (b && b.gain) stage("bell", b.freq, b.q, b.gain);
  const m = Math.hypot(re, im);
  return m > 1e-9 ? 20 * Math.log10(m) : -180;
}

// The multi's EQ (the layout's "eq") as parameters with the same names as a
// synth's, so one view does both.
const SK_EQ_DEFAULTS = () => ({ on: false, hp: 20, hpSlope: 24, lp: 20000, lpSlope: 24,
  bands: SK_EQ_BANDS.map((b) => ({ freq: b.def, gain: 0, q: 0.7 })) });
function skEqOf(l) {
  const d = SK_EQ_DEFAULTS(), e = (l && l.eq) || {};
  const bands = d.bands.map((b, i) => ({ ...b, ...((Array.isArray(e.bands) && e.bands[i]) || {}) }));
  return { ...d, ...e, bands };
}
function skEqModel(model) {
  const hz = skFmt.hz;
  const gain = (v) => `${v > 0 ? "+" : v < 0 ? "−" : ""}${Math.abs(v).toFixed(1)} dB`;
  const specs = [
    { id: "eq.on", name: "EQ", type: "toggle", min: 0, max: 1, def: 0, info: "Turn the multi's EQ on: it shapes everything you hear, every voice and the Room together." },
    { id: "eq.hp", name: "High-pass", type: "float", min: 20, max: 5000, def: 20, log: true, format: hz },
    { id: "eq.hp.slope", name: "Slope", type: "choice", min: 0, max: 2, def: 1, choices: SK_EQ_SLOPES },
    { id: "eq.lp", name: "Low-pass", type: "float", min: 100, max: 20000, def: 20000, log: true, format: hz },
    { id: "eq.lp.slope", name: "Slope", type: "choice", min: 0, max: 2, def: 1, choices: SK_EQ_SLOPES },
  ];
  for (const b of SK_EQ_BANDS) {
    specs.push({ id: `eq.${b.key}.freq`, name: `${b.name} Freq`, type: "float", min: 20, max: 20000, def: b.def, log: true, format: hz });
    specs.push({ id: `eq.${b.key}.gain`, name: `${b.name} Gain`, type: "float", min: -18, max: 18, def: 0, format: gain });
    specs.push({ id: `eq.${b.key}.q`, name: `${b.name} Q`, type: "float", min: 0.3, max: 12, def: 0.7, log: true, format: (v) => v.toFixed(2) });
  }
  const read = (l) => {
    const e = skEqOf(l), o = {
      "eq.on": e.on ? 1 : 0, "eq.hp": e.hp, "eq.hp.slope": Math.max(0, SK_EQ_SLOPE_DB.indexOf(e.hpSlope)),
      "eq.lp": e.lp, "eq.lp.slope": Math.max(0, SK_EQ_SLOPE_DB.indexOf(e.lpSlope)) };
    SK_EQ_BANDS.forEach((b, i) => { o[`eq.${b.key}.freq`] = e.bands[i].freq; o[`eq.${b.key}.gain`] = e.bands[i].gain; o[`eq.${b.key}.q`] = e.bands[i].q; });
    return o;
  };
  const write = (l, id, v) => {
    const e = skEqOf(l);
    if (id === "eq.on") e.on = v >= 0.5;
    else if (id === "eq.hp") e.hp = v;
    else if (id === "eq.lp") e.lp = v;
    else if (id === "eq.hp.slope") e.hpSlope = SK_EQ_SLOPE_DB[v];
    else if (id === "eq.lp.slope") e.lpSlope = SK_EQ_SLOPE_DB[v];
    else {
      const [, band, field] = id.split(".");
      e.bands[SK_EQ_BANDS.findIndex((b) => b.key === band)][field] = v;
    }
    l.eq = e;
  };
  return skLayoutModel(model, specs, read, write);
}

// The view: the curve and the knobs, over any model with the parameters.
class EqView {
  // app: the page's app (or skLayoutApp for the multi's); model: app.model.
  // opts.lead: an element to put first in the row of knobs (the multi's On).
  constructor(app, prefix = "eq.", opts = {}) {
    this.app = app;
    this.model = app.model;
    this.prefix = prefix;
    const P = (name) => this.model.param(prefix + name) || null;
    this.p = { hp: P("hp"), hpSlope: P("hp.slope"), lp: P("lp"), lpSlope: P("lp.slope"),
      bands: SK_EQ_BANDS.map((b) => ({ ...b, freq: P(b.key + ".freq"), gain: P(b.key + ".gain"), q: P(b.key + ".q") })).filter((b) => b.freq && b.gain) };
    this.controls = [];
    this.drag = null;
    this.focusNode = null;

    // The curve.
    this.svg = svg("svg", { class: "eq-graph", "aria-hidden": "false", role: "group", "aria-label": "EQ curve: drag a point to change its band" });
    this.grid = svg("g", { class: "eq-grid" });
    this.fill = svg("path", { class: "eq-fill" });
    this.line = svg("path", { class: "eq-line" });
    this.nodesG = svg("g", { class: "eq-nodes" });
    this.readout = svg("text", { class: "eq-readout", x: 8, y: 16 });
    this.svg.append(this.grid, this.fill, this.line, this.nodesG, this.readout);
    this.nodes = [];
    const node = (kind, label, band, cls) => {
      const g = svg("g", { class: `eq-node ${cls}`, tabindex: 0, role: "slider", "aria-label": label });
      g.append(svg("circle", { r: 9 }), svg("text", { class: "eq-node-label", "text-anchor": "middle", dy: "0.35em" }));
      g.querySelector("text").textContent = kind === "bell" ? String(this.p.bands.indexOf(band) + 1) : kind === "hp" ? "HP" : "LP";
      const n = { kind, label, band, el: g };
      this.attach(n);
      this.nodes.push(n);
      this.nodesG.append(g);
    };
    if (this.p.hp) node("hp", "High-pass", null, "is-cut");
    for (const b of this.p.bands) node("bell", `${b.name} band`, b, "is-bell is-" + b.key);
    if (this.p.lp) node("lp", "Low-pass", null, "is-cut");

    // The knobs, a column per band.
    const ctl = (p, label, Kind, offAt) => {
      if (!p) return null;
      const c = Kind ? new Kind(app, p, { size: "small", label }) : makeControl(app, p, { size: "small", label });
      if (offAt) {   // a cut at its end is off: say so
        const text = c.text.bind(c);
        c.text = (v) => (offAt(v === undefined ? this.model.get(p.index) : v) ? "Off" : text(v));
        c.update(this.model.get(p.index));
      }
      this.controls.push(c);
      if (Array.isArray(app.controls)) app.controls.push(c);
      return c.root;
    };
    const col = (title, cls, ...els) => h("div", { class: "eq-col " + cls }, h("div", { class: "eq-col-title", text: title }), h("div", { class: "eq-col-ctls" }, ...els.filter(Boolean)));
    this.knobs = h("div", { class: "eq-ctls" }, opts.lead || null,
      this.p.hp ? col("High-pass", "is-cut", ctl(this.p.hp, "Freq", Knob, (v) => v <= SK_EQ.lowCutOff), ctl(this.p.hpSlope, "Slope", Menu)) : null,
      ...this.p.bands.map((b, i) => col(`${i + 1} · ${b.name}`, "is-" + b.key, ctl(b.freq, "Freq", Knob), ctl(b.gain, "Gain", Knob), ctl(b.q, "Q", Knob))),
      this.p.lp ? col("Low-pass", "is-cut", ctl(this.p.lp, "Freq", Knob, (v) => v >= SK_EQ.highCutOff), ctl(this.p.lpSlope, "Slope", Menu)) : null);
    // The spectrum behind the curve.
    this.specKey = "synthkit:eqSpectrum";
    this.specCanvas = h("canvas", { class: "eq-spectrum", "aria-hidden": "true" });
    this.specCurve = new SkSpectrumCurve();
    this.specRaf = 0;
    this.visible = false;
    this.specBtn = h("button", { type: "button", class: "eq-spec-btn", onclick: () => {
      skStore.set(this.specKey, !this.specOn());
      window.dispatchEvent(new Event("sk-eq-spectrum"));   // every EQ on the page (the store tells only other windows)
    } }, "Spectrum");
    const wrap = h("div", { class: "eq-graph-wrap" }, this.specCanvas, this.svg, this.specBtn);
    this.root = h("div", { class: "eq-view", "data-params": this.ids().join(" ") }, wrap, this.knobs);

    for (const id of this.ids()) this.model.on(this.model.param(id).index, () => this.draw());
    if (typeof ResizeObserver === "function") new ResizeObserver(() => this.draw()).observe(this.svg);
    if (typeof IntersectionObserver === "function")
      new IntersectionObserver((es) => { this.visible = es[es.length - 1].isIntersecting; this.specSync(); }).observe(wrap);
    skStore.on(this.specKey, () => this.specSync());
    window.addEventListener("sk-eq-spectrum", () => this.specSync());
    this.specSync();
    requestAnimationFrame(() => this.draw());
  }

  // ---- the spectrum behind the curve ------------------------------------------
  specOn() { return skStore.get(this.specKey, true) !== false; }
  specSync() {
    const on = this.specOn();
    this.specBtn.classList.toggle("is-on", on);
    this.specBtn.setAttribute("aria-pressed", String(on));
    this.specBtn.title = on ? "Hide the output's spectrum behind the curve" : "Show the output's spectrum behind the curve";
    const src = this.app.spectrum && this.app.spectrum.source;
    const run = on && this.visible && !!src;
    if (run && !this.specRaf) {
      src.want(this, true);
      let last = performance.now();
      const frame = (now) => {
        this.specRaf = requestAnimationFrame(frame);
        const dt = Math.min(0.1, (now - last) / 1000);
        last = now;
        this.specDraw(src, src.read(now), dt, now);
      };
      this.specRaf = requestAnimationFrame(frame);
    } else if (!run && this.specRaf) {
      cancelAnimationFrame(this.specRaf);
      this.specRaf = 0;
      if (src) src.want(this, false);
      this.specCurve = new SkSpectrumCurve();
      const c = this.specCanvas;
      c.getContext("2d").clearRect(0, 0, c.width, c.height);
    }
  }
  // Faint and on its own scale (0 dB at the top, -84 at the bottom): it shows
  // where the sound's energy is, not the EQ's dB.
  specDraw(src, s, dt, now) {
    const c = this.specCanvas, dpr = window.devicePixelRatio || 1;
    const w = Math.max(1, c.clientWidth), ht = Math.max(1, c.clientHeight);
    if (c.width !== Math.round(w * dpr) || c.height !== Math.round(ht * dpr)) { c.width = Math.round(w * dpr); c.height = Math.round(ht * dpr); }
    const g = c.getContext("2d");
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, ht);
    if (!src.live()) return;
    this.specCurve.update(s, dt, now, w / 2, !!this.app.host);   // a column per 2 px is plenty behind the curve
    const cols = this.specCurve.cols, n = cols.length, sx = w / n;
    const y = (db) => Math.min(ht + 1, Math.max(0, (-db / 84) * ht));
    g.beginPath();
    g.moveTo(0, ht + 1);
    for (let x = 0; x < n; x++) g.lineTo((x + 0.5) * sx, y(cols[x]));
    g.lineTo(w, ht + 1);
    g.closePath();
    const cs = getComputedStyle(c);
    g.fillStyle = cs.color;
    g.globalAlpha = 0.16;
    g.fill();
    g.globalAlpha = 0.35;
    g.strokeStyle = cs.color;
    g.lineWidth = 1;
    g.stroke();
    g.globalAlpha = 1;
  }

  ids() {
    const p = this.p, out = [];
    for (const x of [p.hp, p.hpSlope, p.lp, p.lpSlope]) if (x) out.push(x.id);
    for (const b of p.bands) for (const x of [b.freq, b.gain, b.q]) if (x) out.push(x.id);
    return out;
  }
  get(p) { return p ? this.model.get(p.index) : undefined; }
  settings() {
    const p = this.p;
    return { hp: this.get(p.hp), hpSlope: p.hpSlope ? Math.round(this.get(p.hpSlope)) : 1, lp: this.get(p.lp), lpSlope: p.lpSlope ? Math.round(this.get(p.lpSlope)) : 1,
      bands: p.bands.map((b) => ({ freq: this.get(b.freq), gain: this.get(b.gain), q: b.q ? this.get(b.q) : 0.7 })) };
  }
  sampleRate() { const a = this.app.audio; return (a && a.ctx && a.ctx.sampleRate) || 48000; }

  // Geometry: log frequency across, dB up (±20; deep cuts run off the bottom).
  size() { const r = this.svg.getBoundingClientRect(); return { w: Math.max(50, r.width), ht: Math.max(40, r.height) }; }
  x(f, w) { return (Math.log(f / SK_EQ.fMin) / Math.log(SK_EQ.fMax / SK_EQ.fMin)) * w; }
  f(x, w) { return SK_EQ.fMin * Math.pow(SK_EQ.fMax / SK_EQ.fMin, Math.min(1, Math.max(0, x / w))); }
  y(db, ht) { const pad = 12; return pad + ((SK_EQ.dbMax - db) / (2 * SK_EQ.dbMax)) * (ht - 2 * pad); }
  db(y, ht) { const pad = 12; return SK_EQ.dbMax - ((y - pad) / (ht - 2 * pad)) * 2 * SK_EQ.dbMax; }

  // Where a node sits: a bell at its frequency and gain, a cut at its
  // frequency on the curve (at the 0 dB line while it's off).
  nodePos(n, s, w, ht) {
    if (n.kind === "bell") return { x: this.x(this.get(n.band.freq), w), y: this.y(this.get(n.band.gain), ht) };
    const f = n.kind === "hp" ? s.hp : s.lp;
    const off = n.kind === "hp" ? f <= SK_EQ.lowCutOff : f >= SK_EQ.highCutOff;
    return { x: this.x(f, w), y: this.y(off ? 0 : Math.max(-SK_EQ.dbMax, skEqResponseDb(s, f, this.sampleRate())), ht), off };
  }

  draw() {
    const { w, ht } = this.size();
    this.svg.setAttribute("viewBox", `0 0 ${w.toFixed(1)} ${ht.toFixed(1)}`);
    // Grid.
    this.grid.textContent = "";
    for (const db of [-18, -12, -6, 0, 6, 12, 18]) {
      const yy = this.y(db, ht);
      this.grid.append(svg("line", { x1: 0, x2: w, y1: yy, y2: yy, class: db === 0 ? "eq-zero" : "" }));
      if (db % 12 === 0 && db) { const t = svg("text", { x: 4, y: yy - 3, class: "eq-grid-label" }); t.textContent = (db > 0 ? "+" : "−") + Math.abs(db); this.grid.append(t); }
    }
    for (const [f, label] of [[50, "50"], [100, "100"], [200, "200"], [500, "500"], [1000, "1k"], [2000, "2k"], [5000, "5k"], [10000, "10k"]]) {
      const xx = this.x(f, w);
      this.grid.append(svg("line", { x1: xx, x2: xx, y1: 0, y2: ht }));
      const t = svg("text", { x: xx + 3, y: ht - 4, class: "eq-grid-label" });
      t.textContent = label;
      this.grid.append(t);
    }
    // The curve.
    const s = this.settings(), sr = this.sampleRate(), y0 = this.y(0, ht);
    let d = "";
    for (let px = 0; px <= w; px += 2) {
      const yy = Math.min(ht + 2, this.y(skEqResponseDb(s, this.f(px, w), sr), ht));
      d += (px ? "L" : "M") + px.toFixed(1) + " " + yy.toFixed(1);
    }
    this.line.setAttribute("d", d);
    this.fill.setAttribute("d", `${d} L${w.toFixed(1)} ${y0.toFixed(1)} L0 ${y0.toFixed(1)} Z`);
    // The points.
    for (const n of this.nodes) {
      const pos = this.nodePos(n, s, w, ht);
      n.el.setAttribute("transform", `translate(${Math.min(w - 10, Math.max(10, pos.x)).toFixed(1)} ${Math.min(ht - 10, Math.max(10, pos.y)).toFixed(1)})`);
      n.el.classList.toggle("is-off", !!pos.off || (n.kind === "bell" && this.get(n.band.gain) === 0));
      n.el.setAttribute("aria-valuetext", this.describe(n));
    }
    const shown = this.drag ? this.drag.n : this.focusNode;
    this.readout.textContent = shown ? this.describe(shown) : "";
  }

  describe(n) {
    const m = this.model;
    if (n.kind === "bell") {
      const b = n.band;
      return `${b.name}: ${m.format(b.freq.index)}, ${m.format(b.gain.index)}` + (b.q ? `, Q ${this.get(b.q).toFixed(2)}` : "");
    }
    const p = n.kind === "hp" ? this.p.hp : this.p.lp, sl = n.kind === "hp" ? this.p.hpSlope : this.p.lpSlope;
    const off = n.kind === "hp" ? this.get(p) <= SK_EQ.lowCutOff : this.get(p) >= SK_EQ.highCutOff;
    return `${n.label}: ${off ? "off" : m.format(p.index)}` + (!off && sl ? `, ${m.format(sl.index)}` : "");
  }

  // Dragging a point: across is frequency, up and down a bell's gain. The
  // wheel sets a bell's Q (a cut's slope); a double-click puts it back.
  params(n) { return n.kind === "bell" ? [n.band.freq, n.band.gain, n.band.q].filter(Boolean) : [n.kind === "hp" ? this.p.hp : this.p.lp, n.kind === "hp" ? this.p.hpSlope : this.p.lpSlope].filter(Boolean); }
  freqParam(n) { return n.kind === "bell" ? n.band.freq : n.kind === "hp" ? this.p.hp : this.p.lp; }
  setFrom(n, px, py) {
    const { w, ht } = this.size(), m = this.model, fp = this.freqParam(n);
    m.set(fp.index, Math.min(fp.max, Math.max(fp.min, this.f(px, w))), "ui");
    if (n.kind === "bell") {
      let g = Math.min(n.band.gain.max, Math.max(n.band.gain.min, this.db(py, ht)));
      if (Math.abs(g) < 0.4) g = 0;   // a little stickiness at 0 dB
      m.set(n.band.gain.index, Math.round(g * 10) / 10, "ui");
    }
  }
  attach(n) {
    const el = n.el;
    el.addEventListener("pointerdown", (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      e.stopPropagation();
      el.setPointerCapture(e.pointerId);
      const r = this.svg.getBoundingClientRect();
      const ps = this.params(n);
      for (const p of ps) this.model.gesture(p.index, true);
      this.drag = { n, ps, ox: e.clientX - r.left - this.nodePos(n, this.settings(), r.width, r.height).x, oy: n.kind === "bell" ? e.clientY - r.top - this.y(this.get(n.band.gain), r.height) : 0 };
      el.classList.add("is-active");
      el.focus({ preventScroll: true });
      this.draw();
    });
    el.addEventListener("pointermove", (e) => {
      if (!this.drag || this.drag.n !== n) return;
      const r = this.svg.getBoundingClientRect();
      this.setFrom(n, e.clientX - r.left - this.drag.ox, e.clientY - r.top - this.drag.oy);
    });
    const end = () => {
      if (!this.drag || this.drag.n !== n) return;
      for (const p of this.drag.ps) this.model.gesture(p.index, false);
      this.drag = null;
      el.classList.remove("is-active");
      this.draw();
    };
    el.addEventListener("pointerup", end);
    el.addEventListener("pointercancel", end);
    el.addEventListener("dblclick", (e) => { e.stopPropagation(); for (const p of this.params(n)) this.model.reset(p.index); });
    el.addEventListener("wheel", (e) => {
      e.preventDefault();
      const up = e.deltaY < 0;
      if (n.kind === "bell" && n.band.q) this.model.setNorm(n.band.q.index, this.model.norm(n.band.q.index) + (up ? 0.03 : -0.03), "ui");
      else if (n.kind !== "bell") { const sl = n.kind === "hp" ? this.p.hpSlope : this.p.lpSlope; if (sl) this.model.set(sl.index, Math.min(2, Math.max(0, Math.round(this.get(sl)) + (up ? 1 : -1))), "ui"); }
    }, { passive: false });
    el.addEventListener("focus", () => { this.focusNode = n; this.draw(); });
    el.addEventListener("blur", () => { if (this.focusNode === n) this.focusNode = null; this.draw(); });
    el.addEventListener("pointerenter", () => { if (!this.drag) { this.focusNode = n; this.draw(); } });
    el.addEventListener("pointerleave", () => { if (!this.drag && document.activeElement !== el) { this.focusNode = null; this.draw(); } });
    // Keys: left and right move the frequency, up and down a bell's gain.
    el.addEventListener("keydown", (e) => {
      const m = this.model, fp = this.freqParam(n), big = e.shiftKey ? 0.002 : 0.01;
      if (e.key === "ArrowLeft" || e.key === "ArrowRight") m.setNorm(fp.index, m.norm(fp.index) + (e.key === "ArrowRight" ? big : -big), "ui");
      else if ((e.key === "ArrowUp" || e.key === "ArrowDown") && n.kind === "bell") m.set(n.band.gain.index, Math.min(18, Math.max(-18, this.get(n.band.gain) + (e.key === "ArrowUp" ? 0.5 : -0.5))), "ui");
      else if (e.key === "Delete" || e.key === "Backspace") { for (const p of this.params(n)) m.reset(p.index); }
      else return;
      e.preventDefault();
      e.stopPropagation();
    });
  }
}

// The multi's EQ, for the FX popover: an On switch and the view, over the
// layout's "eq".
class MultiEqPanel {
  constructor(app) {
    this.app = app;
    this.model = app.model;
    this.lm = skEqModel(this.model);
    const la = skLayoutApp(app, this.lm);
    this.on = new Toggle(la, this.lm.param("eq.on"), { size: "small", label: "On" });
    this.view = new EqView(la, "eq.");
    this.root = h("div", { class: "fx-eq" }, this.view.root);   // the On switch (this.on) goes in the FX popover's EQ title
    this.lm.on("eq.on", () => this.render());
    this.render();
  }
  render() { this.root.classList.toggle("is-on", this.lm.get("eq.on") >= 0.5); }
}
