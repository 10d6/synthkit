// The sequencer's and the arpeggiator's automation (API.md §4b, PAGE.md §10):
// curves under the piano roll that move a control, stand in for a wheel or act
// as a mod source as the pattern plays. Each of the two has its own. What each
// of the four moves is saved once per sound, under "sk.seq".auto (the
// arpeggiator's: "sk.arp".auto); its curves with each pattern, under patterns[i].auto[id]:
// points [x, y, line, bend], x in steps, y in the control's own units.

const SK_AUTO = { max: 4, maxPoints: 256, maxLen: 64, line: 0, step: 1, scurve: 2, ease: 0.45,
  height: 280, minHeight: 140, maxHeight: 1000, rowH: 16,
  reaches: [1, 2, 3, 5, 7, "octave"],   // how far the wheels go when a pitch is recorded
  grids: [[1, "1 step"], [0.5, "½ step"], [0.25, "¼ step"], [0.125, "⅛ step"], [0.0625, "1⁄16 step"], [0, "Off"]] };
// A place in time as the ruler counts it: 5¼ is a quarter into step 5.
function skStepName(x) {
  const i = Math.floor(x + 1e-4), f = x - i, n = Math.round(f * 16);
  if (Math.abs(f * 16 - n) > 0.02) return (x + 1).toFixed(2);
  return `${i + 1}${n ? { 2: "⅛", 4: "¼", 6: "⅜", 8: "½", 10: "⅝", 12: "¾", 14: "⅞" }[n] || ` ${n}⁄16` : ""}`;
}

// ---- curves. This must match AutoCurve::eval in the engine. ---------------------

function skAutoS(t, bend) {
  const n = Math.pow(2, 3 * bend);
  return t < 0.5 ? 0.5 * Math.pow(2 * t, n) : 1 - 0.5 * Math.pow(2 * (1 - t), n);
}
function skAutoEase(t, p) {
  const bend = p[3] || 0;
  return p[2] === SK_AUTO.scurve ? skAutoS(t, bend) : bend ? Math.pow(t, Math.pow(2, 3 * bend)) : t;
}
// The last point at or before x (-1: x is before them all).
function skAutoAt(pts, x) {
  let i = -1;
  while (i + 1 < pts.length && pts[i + 1][0] <= x + 1e-9) i++;
  return i;
}
function skAutoEval(pts, x, glide = 0) {
  if (!pts.length) return 0;
  const i = skAutoAt(pts, x);
  if (i < 0) return pts[0][1];
  const a = pts[i], b = pts[i + 1], before = pts[i - 1];
  let y = a[1];
  if (b && a[2] !== SK_AUTO.step) y += (b[1] - a[1]) * skAutoEase(Math.min(1, Math.max(0, b[0] - a[0] > 1e-6 ? (x - a[0]) / (b[0] - a[0]) : 1)), a);
  if (glide > 0 && before && before[2] === SK_AUTO.step && before[1] !== a[1]) {
    const g = b ? Math.min(glide, b[0] - a[0]) : glide, t = g > 1e-6 ? (x - a[0]) / g : 1;
    if (t < 1) y = before[1] + (y - before[1]) * skAutoS(Math.max(0, t), 0.38);
  }
  return y;
}
// Cutting into an eased line first turns it into short straight ones, so what's
// left of it keeps its shape.
function skAutoBake(pts, cuts) {
  const out = [];
  pts.forEach((p, i) => {
    const b = pts[i + 1];
    if (!b || p[2] === SK_AUTO.step || !p[3] || !cuts.some((x) => x > p[0] + 1e-6 && x < b[0] - 1e-6)) { out.push(p); return; }
    for (let k = 0; k < 12; k++) { const x = p[0] + ((b[0] - p[0]) * k) / 12; out.push([x, skAutoEval(pts, x), 0, 0]); }
  });
  return out;
}
// Puts `ins` in place of what lies from a to b; outside, the curve stays as it was.
function skAutoSplice(pts, a, b, ins, len) {
  pts = skAutoBake(pts, [a, b]);
  const E = 1e-4, gap = 0.002, ia = skAutoAt(pts, a - E), ib = skAutoAt(pts, b);
  const out = pts.filter((p) => p[0] < a - E || p[0] > b + E);
  if (a > 0.01 && ia >= 0 && pts[ia][2] !== SK_AUTO.step && !out.some((p) => Math.abs(p[0] - a) < 0.01)) out.push([a - gap, skAutoEval(pts, a - gap), 0, 0]);
  out.push(...ins);
  // A held level hands over exactly at b; a line needs somewhere to end first.
  const d = ins[ins.length - 1][2] === SK_AUTO.step ? 0 : gap;
  if (b < len - 0.01) {
    const from = ib >= 0 ? pts[ib] : null, same = d === 0 && from && Math.abs(from[0] - b) < E;
    out.push([b + d, skAutoEval(pts, b + d), from ? from[2] : SK_AUTO.step, same ? from[3] || 0 : 0]);
  }
  return out.sort((p, q) => p[0] - q[0]);
}
// Drops the points a freehand line doesn't need. `size` is the curve's full height.
function skAutoSimplify(pts, size, tolerance = 0.012) {
  const straight = (p) => p[2] !== SK_AUTO.step && !p[3], keep = pts.map(() => false);
  const thin = (i, j) => {
    keep[i] = keep[j] = true;
    let m = -1, worst = tolerance * size;
    for (let k = i + 1; k < j; k++) {
      const t = (pts[k][0] - pts[i][0]) / Math.max(1e-6, pts[j][0] - pts[i][0]), e = Math.abs(pts[k][1] - pts[i][1] - (pts[j][1] - pts[i][1]) * t);
      if (e > worst) { worst = e; m = k; }
    }
    if (m > 0) { thin(i, m); thin(m, j); }
  };
  for (let i = 0; i < pts.length;) {
    let j = i;
    while (j + 1 < pts.length && straight(pts[j])) j++;
    thin(i, j);
    i = j === i ? i + 1 : straight(pts[j]) ? j + 1 : j;   // (an eased or held point also starts its own segment)
    if (j < pts.length && !straight(pts[j])) { keep[j] = true; i = j + 1; }
  }
  const out = pts.filter((p, i) => keep[i]);
  return out.filter((p, i) => !(i && p[2] === SK_AUTO.step && out[i - 1][2] === SK_AUTO.step && Math.abs(out[i - 1][1] - p[1]) < 1e-6 * size));
}

// ---- the editor -------------------------------------------------------------------

class SeqAutomation {
  // panel: the piano roll, whose steps the curves line up with.
  constructor(app, panel) {
    this.app = app; this.m = app.model; this.panel = panel;
    app.automation = this;
    this.evaluate = skAutoEval;   // (for the page's tests)
    this.tool = "draw";
    this.open = 0;        // the automation unfolded (its id)
    this.sel = -1;        // selected point of the open one
    this.strips = new Map();
    this.views = new Map();   // id → how the open curve is scrolled and zoomed: { ch, v1, x0, x1 } (view())
    this.height = Math.min(SK_AUTO.maxHeight, Math.max(SK_AUTO.minHeight, Number(skStore.get("synthkit:auto-height", 0)) || SK_AUTO.height));
    const grid = skStore.get("synthkit:auto-grid", 0.25);
    this.grid = SK_AUTO.grids.some(([v]) => v === grid) ? grid : 0.25;   // steps; 0: none
    const reach = skStore.get("synthkit:auto-reach", "octave");
    this.reach = SK_AUTO.reaches.includes(reach) ? reach : "octave";
    // A page being scrolled doesn't stop because a curve passes under the pointer.
    this.pageWheel = 0;
    window.addEventListener("wheel", (e) => {
      const t = performance.now(), inside = e.target.closest && e.target.closest(".auto-strip.is-open .auto-area");
      if (!inside || t - this.pageWheel < 250) this.pageWheel = t;
    }, { capture: true, passive: true });
    this.lanes = [];      // where each playing key is, in steps, newest first
    const m = this.m;
    this.laneAt = m.mod.sources.length + m.params.length + (m.mod.shapes || 0) * 2;

    const seg = h("div", { class: "seg seg-small", role: "radiogroup", "aria-label": "Drawing tool" });
    this.toolBtns = [["draw", "Draw"], ["points", "Points"], ["steps", "Steps"]].map(([k, t]) =>
      h("button", { type: "button", class: "seg-btn", role: "radio", text: t, "data-tool": k, onclick: () => { this.tool = k; this.sel = -1; this.build(); } }));
    seg.append(...this.toolBtns);
    this.toolSeg = seg;
    this.hint = h("span", { class: "shape-hint" });
    this.gridSel = h("select", { class: "menu-select", "aria-label": "Grid", "data-k": "grid", onchange: () => { this.grid = Number(this.gridSel.value); skStore.set("synthkit:auto-grid", this.grid); this.drawAll(); } },
      ...SK_AUTO.grids.map(([v, t]) => h("option", { value: v, text: t })));
    this.gridSel.value = String(this.grid);
    this.gridBox = h("span", { class: "auto-field" }, h("span", { class: "arp-label" }, "Grid", skInfoButton("The smallest block of time Draw and Points work in. The block under the pointer is lit: a click draws exactly that, a drag every block it touches. Hold Shift to ignore the grid. Steps always uses whole steps.", "Grid")), this.gridSel);
    this.addBtn = h("button", { type: "button", class: "btn btn-small auto-add", onclick: () => this.addMenu() }, "Add automation");
    this.list = h("div", { class: "auto-list" });
    this.root = h("div", { class: "auto" }, h("div", { class: "shape-bar" }, h("span", { class: "auto-title", text: "Automation" }), seg, this.gridBox, this.hint, this.addBtn), this.list);

    this.rec = new SkAutoRecorder(this);
    for (const id of ["sk.arp", "sk.seq"]) m.onCustom(id, () => { if (!this.writing && id === panel.bankId()) this.build(); });
    m.on("arp.pattern", () => { this.sel = -1; this.build(); });
    // The arpeggiator and the sequencer each have their own curves.
    m.on("arp.on", () => { this.rec.arm(0); this.open = 0; this.sel = -1; this.views.clear(); this.lanes = []; this.build(); });
    m.on("arp.mode", () => this.drawAll());
    m.onMod(() => this.sync());
    m.onAny((i, v, source) => {
      if (i < 0) return;
      if (source === "ui") this.pauseFor(i);
      if (this.layers().some((l) => l.target === m.params[i].id)) { this.drawAll(); this.rec.sync(); }
    });
    if (m.param("sk.scaleSlot")) skPatchScales(m).watch(() => this.drawAll()); else m.onLayout(() => this.drawAll());
    if (m.sourceIndex.has("arp.phrase"))
      app.modMeters.onSource("arp.phrase", () => { panel.follow(app.modMeters.latest); this.playheads(app.modMeters.latest); });
    // A plugin's engine outlives its window: a curve paused in an earlier one
    // would stay so, with nothing here to show it. Send each part's once.
    if (app.host) {
      const sent = new Set();
      this.greet = () => {
        if (!m.sink || sent.has(m.part)) return;
        sent.add(m.part);
        for (const id of ["sk.arp", "sk.seq"]) { const b = m.custom(id); if (b && this.layers(b).length) m.sink.custom(id, JSON.stringify(b)); }
      };
      m.onPart(this.greet);
      setTimeout(this.greet);
    }
    this.build();
  }

  // ---- data ---------------------------------------------------------------------
  bank() { return this.m.custom(this.panel.bankId()) || {}; }
  layers(bank = this.bank()) { return Array.isArray(bank.auto) ? bank.auto : []; }
  layer(id) { return this.layers().find((l) => l.id === id); }
  points(id, bank = this.bank(), pattern = this.panel.index()) {
    const p = (bank.patterns || [])[pattern];
    return ((p && p.auto && p.auto[id]) || []).map((q) => [q[0], q[1], q[2] || 0, q[3] || 0]);
  }
  // Changes the bank through fn, as one undo step. quiet: what the page does by
  // itself (a pause), neither undone nor a change to the sound.
  write(fn, quiet) {
    const bank = this.bank();
    fn(bank);
    if (bank.auto && !bank.auto.length) delete bank.auto;
    this.writing = true;
    try { this.m.setCustom(this.panel.bankId(), bank, { quiet }); } finally { this.writing = false; }
    this.build();
  }
  writePoints(id, pts, pattern = this.panel.index()) {
    this.write((bank) => { const p = (bank.patterns || [])[pattern]; if (!p) return; p.auto = { ...p.auto, [id]: pts.slice(0, SK_AUTO.maxPoints).map((q) => q.map((v) => Math.round(v * 1e5) / 1e5)) }; });
  }
  change(id, patch) { this.write((bank) => Object.assign(bank.auto.find((l) => l.id === id), patch)); }

  // The vertical axis: 0…1 up the editor to and from saved values.
  scaleSize() { const s = skScaleNow(this.m); return s ? s.scale.notes.length : 12; }
  isPitch(l) { return l.target === "sk.pitch"; }
  isAdd(l) { return l.mode === "add"; }
  isWheel(l) { return l.target === "sk.modwheel" || l.target === "sk.bend"; }
  // How far up and down the wheels reach on a pitch curve, in its units.
  reachOf(l) { return this.reach === "octave" ? this.span(l) : Math.min(this.span(l), this.reach); }
  span(l) { return l.snap === "scale" ? this.scaleSize() : 12; }   // pitch: this far up and down
  toV(l, y) { return !l.target ? y : this.isPitch(l) ? 0.5 + y / (2 * this.span(l)) : this.isAdd(l) || l.target === "sk.bend" ? 0.5 + y / 2 : this.isWheel(l) ? y : this.m.toNorm(l.target, y); }
  fromV(l, v) { return !l.target ? v : this.isPitch(l) ? (v - 0.5) * 2 * this.span(l) : this.isAdd(l) || l.target === "sk.bend" ? (v - 0.5) * 2 : this.isWheel(l) ? v : this.m.fromNorm(l.target, v); }
  snapV(l, v) {
    v = Math.min(1, Math.max(0, v));
    if (!this.snaps(l)) return v;
    const n = 2 * this.span(l);
    return Math.round(v * n) / n;
  }
  snaps(l) { return this.isPitch(l) && l.snap !== "off"; }
  centred(l) { return !!l.target && (this.isPitch(l) || this.isAdd(l) || l.target === "sk.bend"); }
  // Where its control is under the curve, 0…1; a wheel is taken to be at rest.
  knob(l) { return !l.target || this.isWheel(l) ? 0 : this.m.norm(l.target); }
  // axis: down the side, where there's room for one thing.
  text(l, v, axis = false) {
    if (this.isPitch(l)) {
      const y = Math.round(this.fromV(l, v) * 10) / 10, n = (y > 0 ? "+" : y < 0 ? "−" : "") + Math.abs(y);
      return l.snap === "scale" ? `${n} ${Math.abs(y) === 1 ? "step" : "steps"}` : `${n} st`;
    }
    if (l.target && !this.isAdd(l) && !this.isWheel(l)) return this.m.format(l.target, this.fromV(l, v));
    const p = Math.round((this.centred(l) ? v * 2 - 1 : v) * 100), out = (this.centred(l) && p > 0 ? "+" : p < 0 ? "−" : "") + Math.abs(p) + "%";
    if (l.target !== "sk.bend" || !this.m.param("bendRange") || !p) return out;
    const st = Math.round(p * this.m.get("bendRange") / 10) / 10;   // what that bends by
    if (axis) return `${st < 0 ? "−" : "+"}${Math.abs(st)} st`;
    return `${out} (${st < 0 ? "−" : "+"}${Math.abs(st)} st)`;
  }
  // Points with y up the editor.
  viewPoints(l) { return this.points(l.id).map((p) => [p[0], this.toV(l, p[1]), p[2], p[3]]); }
  // Where a curve starts from before anything is drawn: the knob, or no change.
  neutral(l) { return this.centred(l) ? 0.5 : this.knob(l); }
  len(l) { return l.length || this.panel.pattern.steps; }

  name(id) {
    if (id === "sk.modwheel") return "Mod wheel";
    if (id === "sk.bend") return "Bend wheel";
    const p = id && this.m.param(id); return id ? (p ? skDestinationName(p) : id) : "Mod source";
  }
  // Controls the engine lets a curve move (automation.cpp, autoTargetAllowed).
  targets() {
    const ok = (id) => !id.startsWith("arp.") || (this.panel.isSeq() && (id === "arp.keyLevel" || id === "arp.seqLevel"));
    const groups = skDestinationGroups(this.m).map((g) => ({ label: g.label, items: g.items.filter((it) => ok(it.id)) })).filter((g) => g.items.length);
    return [{ label: "Many controls", items: [{ id: "mod", name: "Mod source", hint: "routed in Modulation" }] },
      { label: "Wheels", items: [{ id: "sk.modwheel", name: this.name("sk.modwheel"), hint: "whatever it does in this sound" }, { id: "sk.bend", name: this.name("sk.bend"), hint: "by the sound's bend range" }] }, ...groups];
  }

  // ---- what each one does -----------------------------------------------------------
  addMenu() {
    skPicker.open(this.app, this.addBtn, { title: "Automate", groups: this.targets(), value: "", onPick: (t) => this.add(t === "mod" ? "" : t) });
  }
  settingsFor(target, bank, id) {
    if (!target) return { follow: "tail" };
    // A second curve on the same control adds to the first.
    const taken = this.layers(bank).some((l) => l.id !== id && l.target === target && l.mode !== "add");
    return { target, mode: taken ? "add" : "set", ...(target === "sk.pitch" ? { snap: "semitones", follow: "held" } : { follow: target === "sk.bend" ? "held" : "tail" }) };
  }
  add(target) {
    let id = 0;
    this.write((bank) => {
      const used = new Set(this.layers(bank).map((l) => l.id));
      id = [1, 2, 3, 4].find((k) => !used.has(k)) || 0;
      if (!id) return;
      for (const p of bank.patterns || []) if (p.auto) delete p.auto[id];
      bank.auto = [...this.layers(bank), { id, ...this.settingsFor(target, bank, id) }];
      this.open = id; this.sel = -1;
    });
  }
  remove(id) {
    if (this.rec.armed === id) this.rec.arm(0);
    this.m.history ? this.m.history.batch("removing automation", () => this.removeNow(id)) : this.removeNow(id);
  }
  removeNow(id) {
    // (The other of the two may use the same mod source.)
    const other = this.m.custom(this.panel.isSeq() ? "sk.arp" : "sk.seq") || {}, shared = this.layers(other).some((l) => l.id === id && !l.target);
    const routes = this.m.routes(), left = shared ? routes : routes.filter((r) => r.src !== `arp.auto${id}` && r.via !== `arp.auto${id}`);
    if (left.length !== routes.length) this.m.setRoutes(left);
    this.write((bank) => {
      bank.auto = this.layers(bank).filter((l) => l.id !== id);
      for (const p of bank.patterns || []) if (p.auto) delete p.auto[id];
    });
  }
  // Changing what a curve moves, or how, keeps what's drawn: every pattern's
  // points go through `map` (old y, up the editor) into the new units.
  convert(id, next, map) {
    this.write((bank) => {
      const i = bank.auto.findIndex((l) => l.id === id), old = bank.auto[i];
      bank.auto[i] = next;
      this.views.delete(id);
      for (const p of bank.patterns || []) {
        const pts = p.auto && p.auto[id];
        if (pts) p.auto[id] = pts.map((q) => [q[0], this.fromV(next, this.snapV(next, map(this.toV(old, q[1]), q[1]))), q[2] || 0, q[3] || 0]);
      }
    });
  }
  setTarget(id, target) {
    const bank = this.bank(), l = this.layer(id), next = { id, ...this.settingsFor(target, bank, id) };
    for (const k of ["length", "glide", "keys", "on"]) if (l[k] !== undefined) next[k] = l[k];
    this.convert(id, next, (v) => v);
  }
  // Set to Add and back sound the same, for the knob where it is now.
  setMode(id, mode) {
    const l = this.layer(id);
    if ((l.mode || "set") === mode) return;
    if (this.isPitch(l) || l.target === "sk.bend") { this.change(id, { mode }); return; }
    const knob = this.knob(l);
    this.convert(id, { ...l, mode }, mode === "add" ? (v) => 0.5 + (v - knob) / 2 : (v) => knob + (v - 0.5) * 2);
  }
  setSnap(id, snap) {
    const l = this.layer(id), was = l.snap === "scale", will = snap === "scale", size = this.scaleSize();
    const next = { ...l, snap };
    this.convert(id, next, (v, y) => this.toV(next, was === will ? y : will ? (y * size) / 12 : (y * 12) / size));
  }
  setLength(id, d) {
    const l = this.layer(id), n = Math.min(SK_AUTO.maxLen, Math.max(1, this.len(l) + d));
    this.write((bank) => { const q = bank.auto.find((x) => x.id === id); if (n === this.panel.pattern.steps) delete q.length; else q.length = n; });
  }

  // A pattern repeated to double its length: curves that follow its length
  // repeat with it (as long as they have points to spare).
  doubled(curves, steps) {
    const layers = this.layers(), out = { ...curves };
    for (const id of Object.keys(out)) {
      const l = layers.find((q) => String(q.id) === id), pts = out[id].filter((p) => p[0] < steps + 1e-6);
      if (!l || l.length || !pts.length || pts.length * 2 + 1 > SK_AUTO.maxPoints) continue;
      const first = pts.filter((p) => p[0] < steps - 0.003), at = pts[0][0] > 0 ? [[0, pts[0][1], SK_AUTO.step, 0]] : [];
      const end = pts.find((p) => p[0] >= steps - 0.003);
      out[id] = [...first, ...(end ? [[steps - 0.002, end[1], 0, 0]] : []), ...[...at, ...pts].map((p) => [p[0] + steps, p[1], p[2] || 0, p[3] || 0])];
    }
    return Object.keys(out).length ? out : undefined;
  }

  // A knob turned by hand while a curve is setting it takes over until Resume,
  // as in a DAW. The sound itself doesn't change: saved, the curve is on.
  pauseFor(i) {
    if (!this.lanes.length) return;
    const id = this.m.params[i].id;
    const hit = this.layers().filter((l) => l.target === id && l.mode !== "add" && l.on !== false && !l.paused && this.points(l.id).length);
    if (hit.length) this.write((bank) => { for (const l of bank.auto) if (hit.some((x) => x.id === l.id)) l.paused = true; }, true);
  }
  resume(id) { this.write((bank) => { delete bank.auto.find((l) => l.id === id).paused; }, true); }

  // ---- the strips --------------------------------------------------------------------
  build() {
    this.root.hidden = this.panel.type() === 0;
    this.rec.sync();
    if (this.root.hidden) { this.lanes = []; this.badges(); return; }
    if (this.drag) { this.drag = null; }
    const focus = document.activeElement && this.root.contains(document.activeElement) ? document.activeElement.dataset.k : null;
    const layers = this.layers();
    if (this.open && !layers.some((l) => l.id === this.open)) this.open = 0;
    this.strips.clear();
    this.list.replaceChildren(...layers.map((l) => this.strip(l)));
    this.toolSeg.hidden = this.hint.hidden = this.gridBox.hidden = !layers.length;
    this.gridSel.disabled = this.tool === "steps";
    this.toolBtns.forEach((b) => b.setAttribute("aria-checked", String(b.dataset.tool === this.tool)));
    this.hint.textContent = { draw: "Click or drag: the lit blocks are what gets drawn.", points: "Drag a point to move it, or a line to bend it. Double-click adds or removes a point.", steps: "Click or drag: each lit step gets one level." }[this.tool];
    this.addBtn.disabled = layers.length >= SK_AUTO.max;
    this.sync();
    this.drawAll();
    this.badges();
    if (focus) { const el = this.root.querySelector(`[data-k="${focus}"]`); if (el) el.focus({ preventScroll: true }); }
  }
  strip(l) {
    const id = l.id, armed = this.rec.armed === id, open = this.open === id, k = (n) => `${id}-${n}`, on = l.on !== false;
    const btn = (key, text, run, more = {}) => h("button", { type: "button", class: "btn btn-small", "data-k": k(key), onclick: run, ...more }, text);
    const select = (key, label, value, options, run) => {
      const s = h("select", { class: "menu-select", "aria-label": label, "data-k": k(key), onchange: () => run(s.value) }, ...options.map(([v, t]) => h("option", { value: v, text: t })));
      s.value = value;
      return s;
    };
    const field = (label, info, ...els) => { const name = h("span", { class: "arp-label", text: label }); if (info) name.append(skInfoButton(info, label)); return h("span", { class: "auto-field" }, name, ...els); };
    const seg = (key, label, value, options, run) => h("div", { class: "seg seg-small", role: "radiogroup", "aria-label": label }, ...options.map(([v, t, title]) =>
      h("button", { type: "button", class: "seg-btn", role: "radio", "aria-checked": String(v === value), text: t, title: title || null, "data-k": k(key + v), onclick: () => run(v) })));

    const fold = btn("fold", open ? "▾" : "▸", () => { this.open = open ? 0 : id; this.sel = -1; this.build(); }, { "aria-expanded": String(open), "aria-label": `${open ? "Fold" : "Unfold"} automation ${id}` });
    const target = skPickButton(this.app, { title: "Automate", groups: this.targets(), value: l.target || "mod", label: `What automation ${id} moves`, onchange: (t) => this.setTarget(id, t === "mod" ? "" : t) });
    target.dataset.k = k("target");
    const note = h("span", { class: "auto-note" });
    const head = h("div", { class: "auto-row" }, fold, h("span", { class: "auto-num", text: String(id) }), target);
    if (!l.target && this.m.mod.slots) head.append(btn("route", "Add route…", (e) => skPicker.open(this.app, e.currentTarget, { title: `Automation ${id} moves`, groups: skDestinationGroups(this.m),
      onPick: (dst) => { if (this.app.matrix) this.app.matrix.addRoute(`arp.auto${id}`, dst, 0.5); } })));
    if (l.paused) head.append(btn("resume", "Resume", () => this.resume(id), { class: "btn btn-small auto-resume", title: "Its knob was turned, so the curve stands aside. Resume it." }));
    const rec = btn("rec", "", () => this.rec.arm(armed ? 0 : id), { class: "btn btn-small auto-rec", "aria-pressed": String(armed), "aria-label": `Record automation ${id}`,
      title: armed ? "Stop recording" : `Record: hold a key, then move ${l.target && !this.isWheel(l) ? this.name(l.target) + ", or " : ""}the bend or mod wheel` });
    rec.append(h("span", { class: "auto-rec-dot", "aria-hidden": "true" }), "Record");
    head.append(note, h("span", { class: "auto-gap" }), rec,
      btn("on", on ? "On" : "Off", () => this.change(id, { on: !on }), { "aria-pressed": String(on), "aria-label": `Automation ${id}` }),
      btn("remove", "Remove", () => this.remove(id), { "aria-label": `Remove automation ${id}`, title: "Remove this automation and its curves" }));
    const root = h("div", { class: `auto-strip auto-c${id}` + (open ? " is-open" : "") + (armed ? " is-armed" : "") + (this.rec.take && this.rec.take.id === id ? " is-recording" : "") + (on && !l.paused ? "" : " is-idle") }, head);
    const st = { l, root, note, shape: null };

    if (open) {
      const zoom = (key, text, label, run) => btn(key, text, run, { "aria-label": label, title: label });
      head.insertBefore(h("span", { class: "auto-field auto-zoom" }, h("span", { class: "arp-label" }, "Zoom", skInfoButton("Ctrl and the wheel (or a pinch) zooms up and down, Alt and the wheel zooms in time, around the pointer. The wheel and the bars at the edges scroll, and so does dragging the piano or the step numbers.", "Zoom")),
        "↕", zoom("zv-", "−", "Zoom out, up and down", () => this.zoom(st, "v", 1 / 1.5)), zoom("zv+", "+", "Zoom in, up and down", () => this.zoom(st, "v", 1.5)),
        "↔", zoom("zx-", "−", "Zoom out in time", () => this.zoom(st, "x", 1 / 1.5)), zoom("zx+", "+", "Zoom in, in time", () => this.zoom(st, "x", 1.5)),
        zoom("zall", "All", "Show the whole curve", () => { this.views.set(id, { ch: 1, v1: 2, x0: 0, x1: 0 }); this.draw(st, st.pts); })),
        rec);
      const row = h("div", { class: "auto-row" });
      if (l.target) row.append(seg("mode", "Set or add", l.mode || "set", [["set", "Set", "The curve is the value; the knob waits underneath"], ["add", "Add", "The curve moves the control up or down from its knob"]], (v) => this.setMode(id, v)));
      if (this.isPitch(l)) row.append(field("Snap", "", select("snap", "Snap", l.snap || "semitones", [["semitones", "Semitones"], ["scale", "Scale steps"], ["off", "Off"]], (v) => this.setSnap(id, v))));
      if (this.isPitch(l)) row.append(field("Wheel range", "How far the Bend and Mod wheels go when you record this curve: less is easier to hit exactly.",
        select("reach", "Wheel range", String(this.reach), SK_AUTO.reaches.map((v) => [String(v), v === "octave" ? "±1 octave" : `±${v} ${l.snap !== "scale" ? "st" : v === 1 ? "step" : "steps"}`]),
          (v) => { this.reach = v === "octave" ? v : Number(v); skStore.set("synthkit:auto-reach", this.reach); this.rec.sync(); })));
      const glides = [0, 0.125, 0.25, 0.5, 1], g = l.glide || 0;
      row.append(field("Glide", "How long each jump takes, easing in and out. The curve you drew doesn't change.",
        select("glide", "Glide", String(g), [...new Set([...glides, g])].sort((a, b) => a - b).map((v) => [String(v), { 0: "Off", 0.125: "⅛ step", 0.25: "¼ step", 0.5: "½ step", 1: "1 step" }[v] || `${v} steps`]), (v) => this.change(id, { glide: Number(v) }))));
      row.append(field("Length", "A loop of its own length runs against the pattern's.", btn("len-", "−", () => this.setLength(id, -1), { "aria-label": "Shorter loop" }),
        h("span", { class: "auto-len", text: l.length ? `${l.length} steps` : "Pattern" }), btn("len+", "+", () => this.setLength(id, 1), { "aria-label": "Longer loop" })));
      row.append(field("Notes follow", "Whether a note that has ended, but is still ringing, keeps moving with the curve.",
        select("follow", "Notes follow", l.follow || "tail", [["tail", "To the end of the tail"], ["held", "Until they're let go"], ["start", "Only where they start"]], (v) => this.change(id, { follow: v }))));
      const keys = h("input", { type: "checkbox", "data-k": k("keys"), checked: !!l.keys, onchange: () => this.change(id, { keys: keys.checked }) });
      if (this.panel.isSeq()) row.append(h("label", { class: "auto-field" }, keys, h("span", { class: "arp-label", text: "The held key too" })));
      root.append(row);
      if (this.tool === "points") {
        const shapes = [["step", "Step", "M1 11H9V1H17"], ["line", "Line", "M1 11L17 1"], ["in", "Ease in", "M1 11C10 11 15 8 17 1"], ["out", "Ease out", "M1 11C3 4 8 1 17 1"], ["s", "Ease in and out", "M1 11C10 11 8 1 17 1"]];
        st.shape = shapes.map(([v, t, d]) => {
          const icon = svg("svg", { viewBox: "0 0 18 12", width: 18, height: 12, "aria-hidden": "true" });
          icon.append(svg("path", { d, fill: "none", stroke: "currentColor", "stroke-width": 1.6 }));
          return h("button", { type: "button", class: "seg-btn auto-shape", role: "radio", "data-shape": v, "data-k": k("shape" + v), onclick: () => this.setShape(v) }, icon, t);
        });
        root.append(h("div", { class: "auto-row" }, h("span", { class: "arp-label", text: "From the selected point to the next" }), h("div", { class: "seg seg-small auto-shapes", role: "radiogroup", "aria-label": "Line" }, ...st.shape)));
      }
    }
    st.svg = svg("svg", { class: "auto-svg", "aria-hidden": "true" });
    st.area = h("div", { class: "shape-area auto-area", tabindex: open ? 0 : -1, role: "application", "data-k": k("area"),
      "aria-label": `Automation ${id}: ${this.name(l.target)}. Comma and period select points, arrow keys move the selected one, Delete removes it.` }, st.svg);
    root.append(st.area);
    if (open) root.append(this.grip(st, k("grip")));
    st.root = root;
    this.strips.set(id, st);
    this.bind(st);
    return root;
  }
  // Notes beside a strip's name that follow other panels.
  sync() {
    const routes = this.strips.size ? this.m.routes() : [];
    for (const { l, note } of this.strips.values()) {
      if (this.rec.armed === l.id) {
        const p = l.target && this.m.param(l.target);
        note.textContent = this.rec.take && this.rec.take.id === l.id ? "Recording" : `Ready: hold a key, then move ${p ? skDestinationName(p) + ", " : ""}Bend or Mod`;
        continue;
      }
      if (l.target) {
        const p = this.m.param(l.target);
        note.textContent = !p && !this.isWheel(l) ? "This synth has no such control" : l.paused ? "Paused: you turned its knob" : "";
        continue;
      }
      const mine = routes.filter((r) => r.src === `arp.auto${l.id}`);
      note.textContent = mine.length ? "Moves " + mine.map((r) => `${this.name(r.dst)} ${r.amt > 0 ? "+" : r.amt < 0 ? "−" : ""}${Math.round(Math.abs(r.amt) * 100)}%`).join(", ") : "Moves nothing yet: add a route";
    }
  }
  // Which curve moves a control, on the control itself.
  badges() {
    const by = new Map();
    if (!this.root.hidden) for (const l of this.layers()) if (l.target && l.on !== false && !l.paused && this.points(l.id).length) by.set(l.target, l);
    for (const c of this.app.controls) {
      const l = by.get(c.p.id);
      c.root.classList.toggle("is-automated", !!l);
      if (l) { c.root.dataset.auto = l.id; c.root.classList.toggle("is-auto-set", l.mode !== "add"); }
      else { delete c.root.dataset.auto; c.root.classList.remove("is-auto-set"); }
    }
  }

  // ---- drawing --------------------------------------------------------------------
  geo(st) {
    const l = st.l, big = this.open === l.id, L = this.panel.layout(), W = this.panel.W, H = big ? this.height : 38;
    const len = this.len(l), n = Math.max(len, this.panel.pattern.steps), x0 = L.labelW, right = W - L.padR;
    const view = big ? this.view(l) : { ch: 0, v1: 2, x0: 0, x1: 0 }, b = view.x1 || n, a = view.x0, sideways = b - a < n - 1e-3;
    const top = big ? 27 : 5, pad = big ? (sideways ? 20 : 8) : 5, plot = H - top - pad;
    // Pitches are rows as tall as a key: half of one shows past either end.
    const past = big && this.isPitch(l) ? 1 / (4 * this.span(l)) : 0, lo = -past, hi = 1 + past;
    const ch = Math.max(view.ch, plot), py1 = ch / (hi - lo);   // the whole's height, and one unit's
    const v1 = Math.min(hi, Math.max(lo + plot / py1, view.v1)), v0 = v1 - plot / py1, sw = (right - x0) / (b - a);
    return { l, big, W, H, top, plot, len, n, x0, right, sideways, lo, hi, ch, h: py1, v0, v1, a, b, sw, bottom: top + plot, end: Math.min(right, x0 + (n - a) * sw),
      px: (x) => x0 + (x - a) * sw, py: (v) => top + (v1 - v) * py1,
      x: (px) => Math.min(len, b, Math.max(0, a, a + (px - x0) / sw)), v: (py) => Math.min(1, v1, Math.max(0, v0, v1 - (py - top) / py1)) };
  }
  // How the open curve is seen. ch: how tall the whole of it is, in pixels (the
  // window shows part of it if that's more than fits, and stretches it if
  // less). v1: what's at the top edge. x0…x1: the steps shown (x1 0: to the end).
  view(l) {
    let v = this.views.get(l.id);
    if (!v) {
      const ys = this.viewPoints(l).map((p) => p[1]), mid = ys.length ? (Math.min(...ys) + Math.max(...ys)) / 2 : 0.5;
      const ch = this.isPitch(l) ? (2 * this.span(l) + 1) * SK_AUTO.rowH : 0;
      v = { ch, v1: ch ? mid + (this.height - 35) / 2 / ch : 2, x0: 0, x1: 0 };
      this.views.set(l.id, v);
    }
    return v;
  }
  // Scrolls and zooms: { ch, v1, a, b }, whichever change. True if it moved.
  setView(st, to) {
    const G = this.geo(st), least = Math.min(0.5, G.n);
    let a = to.a === undefined ? G.a : to.a, b = to.b === undefined ? G.b : to.b;
    const w = Math.min(G.n, Math.max(least, b - a));
    a = Math.min(G.n - w, Math.max(0, a)); b = a + w;
    this.views.set(st.l.id, { ch: to.ch === undefined ? this.view(st.l).ch : to.ch, v1: to.v1 === undefined ? G.v1 : to.v1, x0: a, x1: b > G.n - 1e-3 && a < 1e-3 ? 0 : b });
    const N = this.geo(st), v = this.views.get(st.l.id);
    v.v1 = N.v1;   // (kept inside the whole)
    const moved = Math.abs(N.v1 - G.v1) + Math.abs(N.v0 - G.v0) + Math.abs(N.a - G.a) + Math.abs(N.b - G.b) > 1e-6;
    if (moved) this.draw(st, st.pts);
    return moved;
  }
  // by: above 1 zooms in. at: what stays in place; without it the selected
  // point, or the middle.
  zoom(st, axis, by, at) {
    const G = this.geo(st), p = this.tool === "points" ? st.pts[this.sel] : null;
    const pick = (i, lo, hi) => Math.min(hi, Math.max(lo, at !== undefined ? at : p ? p[i] : (lo + hi) / 2));
    if (axis === "v") {
      const c = pick(1, G.v0, G.v1), most = this.isPitch(st.l) ? (G.plot / 3) * (2 * this.span(st.l) + 1) : G.plot * 20;
      const ch = Math.min(Math.max(most, G.plot), Math.max(G.plot, G.ch * by)), y = (G.v1 - c) * G.h;
      return this.setView(st, { ch: ch <= G.plot + 0.5 ? 1 : ch, v1: c + (y * (G.hi - G.lo)) / ch });
    }
    const c = pick(0, G.a, G.b), f = (c - G.a) / (G.b - G.a), w = Math.min(G.n, Math.max(0.5, (G.b - G.a) / by));
    return this.setView(st, { a: c - w * f, b: c + w * (1 - f) });
  }
  // Scrolls so a point chosen by keyboard is in sight.
  reveal(st, p) {
    const G = this.geo(st), m = 8 / G.h, dv = p[1] - m < G.v0 ? p[1] - m - G.v0 : p[1] + m > G.v1 ? p[1] + m - G.v1 : 0, dx = p[0] < G.a ? p[0] - G.a : p[0] > G.b ? p[0] - G.b : 0;
    if (dv || dx) this.setView(st, { v1: G.v1 + dv, a: G.a + dx, b: G.b + dx });
  }
  // The scroll bars, where the whole doesn't fit: [start, length] of each thumb.
  bars(G) {
    const vl = Math.max(28, (G.plot * G.plot) / G.ch), wide = G.right - G.x0, hl = Math.max(28, (wide * (G.b - G.a)) / G.n), room = G.hi - G.lo - (G.v1 - G.v0);
    return { v: G.ch > G.plot + 1 ? [G.top + ((G.hi - G.v1) / Math.max(1e-9, room)) * (G.plot - vl), vl] : null,
             x: G.sideways ? [G.x0 + (G.a / Math.max(1e-9, G.n - (G.b - G.a))) * (wide - hl), hl] : null };
  }
  drawBars(s, G) {
    const B = this.bars(G);
    if (B.v) s.append(svg("rect", { class: "auto-bar", x: G.right + 3, y: G.top, width: 8, height: G.plot, rx: 4 }), svg("rect", { class: "auto-thumb", x: G.right + 3, y: B.v[0], width: 8, height: B.v[1], rx: 4 }));
    if (B.x) s.append(svg("rect", { class: "auto-bar", x: G.x0, y: G.H - 12, width: G.right - G.x0, height: 8, rx: 4 }), svg("rect", { class: "auto-thumb", x: B.x[0], y: G.H - 12, width: B.x[1], height: 8, rx: 4 }));
  }
  // The bar under the open curve: drag it for more room.
  grip(st, key) {
    const set = (v) => { this.height = Math.round(Math.min(SK_AUTO.maxHeight, Math.max(SK_AUTO.minHeight, v))); el.setAttribute("aria-valuenow", this.height); this.draw(st, st.pts); };
    const keep = () => skStore.set("synthkit:auto-height", this.height);
    const el = h("div", { class: "auto-grip", role: "separator", tabindex: 0, "aria-orientation": "horizontal", "aria-label": "Height of the curve", "aria-valuemin": SK_AUTO.minHeight, "aria-valuemax": SK_AUTO.maxHeight, "aria-valuenow": this.height, title: "Drag to resize; double-click for the usual size", "data-k": key });
    let from = null;
    el.addEventListener("pointerdown", (e) => { if (e.button) return; e.preventDefault(); el.setPointerCapture(e.pointerId); from = { y: e.pageY, h: this.height }; });
    el.addEventListener("pointermove", (e) => { if (from) set(from.h + e.pageY - from.y); });
    for (const t of ["pointerup", "pointercancel"]) el.addEventListener(t, () => { if (from) { from = null; keep(); } });
    el.addEventListener("dblclick", () => { set(SK_AUTO.height); keep(); });
    el.addEventListener("keydown", (e) => { const d = { ArrowDown: 20, ArrowUp: -20 }[e.key]; if (d) { e.preventDefault(); set(this.height + d); keep(); } });
    return el;
  }
  drawAll() { if (!this.root.hidden) for (const st of this.strips.values()) this.draw(st); }
  // The curve as a path, from `from` steps along.
  path(G, pts, from) {
    const l = G.l, glide = l.glide || 0, out = [];
    const go = (x, v) => out.push(`${out.length ? "L" : "M"}${G.px(Math.min(from + x, G.n)).toFixed(1)} ${G.py(v).toFixed(1)}`);
    go(0, skAutoEval(pts, 0, glide));
    pts.forEach((p, i) => {
      if (p[0] >= G.len) return;
      const b = pts[i + 1], held = i && pts[i - 1][2] === SK_AUTO.step, end = Math.min(G.len, b ? b[0] : G.len);
      if (held) go(p[0], pts[i - 1][1]);
      const bent = b && p[2] !== SK_AUTO.step && p[3], slide = held && glide;
      if (!slide) go(p[0], p[1]);
      if (bent || slide) { const w = bent ? end - p[0] : Math.min(glide, end - p[0]); const m = G.b - G.a < G.n ? 64 : 24; for (let k = 1; k <= m; k++) { const x = p[0] + (w * k) / m - 1e-5; go(x, skAutoEval(pts, x, glide)); } }
      if (b && b[0] > G.len) go(G.len, skAutoEval(pts, G.len, glide));
    });
    go(G.len, skAutoEval(pts, G.len - 1e-6, glide));
    return out.join("");
  }
  draw(st, pts = null) {
    const G = this.geo(st), l = st.l, drawn = pts || this.viewPoints(l), s = st.svg;
    st.pts = drawn;
    const show = drawn.length ? drawn : [[0, this.neutral(l), SK_AUTO.step, 0]];
    s.setAttribute("viewBox", `0 0 ${G.W} ${G.H}`); s.setAttribute("width", G.W); s.setAttribute("height", G.H);
    s.replaceChildren();
    // Everything drawn against the curve goes in here, cut off at the edges.
    const clip = `auto-clip-${l.id}`, cp = svg("clipPath", { id: clip }), body = svg("g", { "clip-path": `url(#${clip})` });
    cp.append(svg("rect", { x: G.x0 - 6, y: G.big ? G.top - 6 : 0, width: G.right - G.x0 + 10, height: G.big ? G.bottom - G.top + 12 : G.H }));
    s.append(cp, body);
    const line = (cls, x1, y1, x2, y2, to = body) => to.append(svg("line", { class: cls, x1, y1, x2, y2 }));
    const label = (v, y) => { const t = svg("text", { class: "arp-row-label", x: G.x0 - 8, y, "text-anchor": "end" }); t.textContent = this.text(l, v, true); s.append(t); };
    st.keyEls = new Map();
    if (G.big && this.isPitch(l)) {
      // A row for each pitch, shaded as the key it is, counted from the key
      // held, with that piano down the side.
      const half = this.span(l), row = G.h / (2 * half), rows = [];
      for (let i = Math.min(2 * half, Math.ceil(G.v1 * 2 * half + 0.5)); i >= Math.max(0, Math.floor(G.v0 * 2 * half - 0.5)); i--) {
        const y = G.py(i / (2 * half)) - row / 2, note = skRowKey(this.m, this.panel.refKey, i - half, l.snap === "scale");
        rows.push({ id: i - half, note, y, h: row });
        body.append(svg("rect", { class: skRowClass(this.m, note), x: G.x0, y, width: G.right - G.x0, height: row }));
        line("auto-row-line", G.x0, y, G.right, y);
      }
      const side = svg("clipPath", { id: clip + "-keys" }), keys = skSideKeys(this.m, rows, 5, G.x0 - 8, 0);
      side.append(svg("rect", { x: 0, y: G.top, width: G.x0, height: G.plot }));
      keys.g.setAttribute("clip-path", `url(#${clip}-keys)`);
      s.append(side, keys.g);
      st.keyEls = keys.els;
    } else if (G.big) {
      const parts = Math.max(2, Math.min(10, 2 * Math.floor((G.bottom - G.top) / 90)));
      for (let i = 0; i <= parts; i++) { const v = G.v0 + ((G.v1 - G.v0) * i) / parts; label(v, G.py(v) + 3.5); line("auto-row-line", G.x0, G.py(v), G.right, G.py(v)); }
    }
    const fine = this.tool === "steps" || !this.grid ? 1 : 1 / this.grid;
    if (G.big && fine > 1 && G.sw / fine >= 5) for (let i = Math.ceil(G.a * fine); i <= G.b * fine; i++) if (i % fine) line("auto-fine-line", G.px(i / fine), G.top, G.px(i / fine), G.bottom);
    for (let i = Math.ceil(G.a - 1e-6); i <= G.b + 1e-6; i++) line(i % 16 === 0 ? "grid-bar" : i % 4 === 0 ? "grid-beat" : "grid-sub", G.px(i), G.top, G.px(i), G.bottom);
    if (G.big) { this.drawRuler(s, G); this.drawBars(s, G); }
    if (this.centred(l)) line("auto-zero", G.x0, G.py(0.5), G.right, G.py(0.5));
    else if (G.big && l.target && !this.isWheel(l) && drawn.length) {
      const y = G.py(this.m.norm(l.target));
      line("auto-knob", G.x0, y, G.right, y);
      const t = svg("text", { class: "arp-row-label", x: G.x0 + 5, y: y + (y > G.H / 2 ? -4 : 11) }); t.textContent = "knob"; body.append(t);
    }
    const zero = G.py(this.centred(l) ? 0.5 : 0);
    for (let from = 0, k = 0; from < G.n; from += G.len, k++) {
      const d = this.path(G, show, from), x1 = G.px(Math.min(G.n, from + G.len));
      body.append(svg("path", { class: "auto-fill" + (k ? " is-repeat" : ""), d: `${d}L${x1.toFixed(1)} ${zero}L${G.px(from).toFixed(1)} ${zero}Z` }));
      body.append(svg("path", { class: "auto-line" + (k ? " is-repeat" : "") + (drawn.length ? "" : " is-empty"), d }));
      if (k) { line("auto-loop", G.px(from), G.big ? G.top : 0, G.px(from), G.big ? G.bottom : G.H); if (G.big && k === 1) { const t = svg("text", { class: "arp-row-label", x: G.px(from) + 5, y: G.top + 12 }); t.textContent = "repeats"; body.append(t); } }
    }
    if (!drawn.length && G.big) { const t = svg("text", { class: "arp-row-label", x: G.x0 + 8, y: G.bottom - 8 }); t.textContent = "Nothing drawn in this pattern"; s.append(t); }
    if (G.big && this.tool === "points") {
      const a = drawn[this.sel], b = drawn[this.sel + 1];
      if (a && b) {
        let d = "";
        for (let k = 0; k <= 24; k++) { const x = a[0] + ((b[0] - a[0]) * k) / 24 - (k === 24 ? 1e-5 : 0); d += `${k ? "L" : "M"}${G.px(x).toFixed(1)} ${G.py(skAutoEval(drawn, x, l.glide || 0)).toFixed(1)}`; }
        body.append(svg("path", { class: "auto-line is-sel", d }));
      }
      drawn.forEach((p, i) => { if (p[0] <= G.len) body.append(svg("circle", { class: "auto-point" + (p[2] === SK_AUTO.step ? " is-step" : "") + (i === this.sel ? " is-sel" : ""), cx: G.px(p[0]), cy: G.py(p[1]), r: 5 })); });
    }
    st.row = svg("g"); st.ghost = svg("g"); st.heads = svg("g"); st.tip = svg("g");
    const lines = body.querySelector("line, path");
    if (lines) lines.before(st.row); else body.append(st.row);
    body.append(st.heads);
    const over = `${clip}-over`, oc = svg("clipPath", { id: over });   // (over the ruler too)
    oc.append(svg("rect", { x: G.x0, y: 0, width: G.right - G.x0, height: G.H }));
    st.ghost.setAttribute("clip-path", `url(#${over})`);
    s.append(oc, st.ghost, st.tip);
    this.drawHeads(st);
    if (st.shape) {
      const p = drawn[this.sel], now = p && drawn[this.sel + 1] ? this.shapeOf(p) : null;
      for (const b of st.shape) { b.disabled = !now; b.setAttribute("aria-checked", String(b.dataset.shape === now)); }
    }
  }
  // Along the top: step numbers, and where the pattern's notes are.
  drawRuler(s, G) {
    const p = this.panel, g = svg("g", { class: "auto-ruler" }), steps = p.pattern.steps, every = [1, 2, 4, 8, 16].find((k) => k * G.sw >= 24) || 16;
    g.append(svg("rect", { class: "auto-ruler-back", x: G.x0, y: 1, width: G.right - G.x0, height: 20 }));
    for (let i = Math.ceil(G.a - 1e-6); i < Math.min(G.n, G.b); i++) if (i % every === 0) { const t = svg("text", { class: "arp-row-label", x: G.px(i) + 3, y: 11 }); t.textContent = i + 1; g.append(t); }
    for (let from = 0; from < G.n; from += steps) for (const n of p.playsNotes() ? p.notes : []) {
      const a = Math.max(G.x0, G.px(from + n.s) + 1), b = Math.min(G.end, G.px(from + Math.min(steps, n.s + n.l)) - 1);
      if (b > a) g.append(svg("rect", { class: "auto-ruler-note", x: a, y: 15, width: b - a, height: 4, rx: 2 }));
    }
    s.append(g);
  }
  // The blocks of time an edit works in, for the tool in hand (0: none).
  block(free) { return this.tool === "steps" ? 1 : free ? 0 : this.grid; }
  // The block x is in: [index, from, to].
  cell(G, x, g) { const i = Math.floor(Math.min(x, G.len - 1e-6) / g + 1e-9); return [i, i * g, Math.min(G.len, (i + 1) * g)]; }
  // For a pitch, what the pattern's note there becomes.
  becomes(l, x, v) {
    if (!this.isPitch(l) || !this.panel.isSeq()) return "";   // (which note an arpeggio plays there depends on the chord)
    const p = this.panel, at = x % p.pattern.steps, n = p.notes.find((q) => at >= q.s && at < q.s + q.l), y = this.fromV(l, v);
    if (!n) return "";
    const from = skRowKey(this.m, p.refKey, n.r, p.scaled()), to = l.snap === "scale" ? skRowKey(this.m, from, Math.round(y), true) : from + Math.round(y);
    return `, ${skNoteName(from)} ${Math.abs(y - Math.round(y)) > 0.05 ? "→ near" : "→"} ${skNoteName(to)}`;
  }
  // Shows what the pointer is on and what pressing there would do: the block
  // about to be drawn, from [a, b] at v; or a place for a point.
  drawTip(st, x, v, span, label) {
    st.tip.replaceChildren(); st.row.replaceChildren(); st.ghost.replaceChildren();
    if (x === null) return;
    const G = this.geo(st), l = st.l;
    if (this.isPitch(l)) {   // the pitch the pointer is on, or nearest
      const half = this.span(l), row = G.h / (2 * half);
      st.row.append(svg("rect", { class: "auto-row-now", x: G.x0, y: G.py(Math.round(v * 2 * half) / (2 * half)) - row / 2, width: G.right - G.x0, height: row }));
    }
    let where = skStepName(x);
    if (span) {
      const X = G.px(span[0]), w = G.px(span[1]) - X;
      st.ghost.append(svg("rect", { class: "auto-cell", x: X, y: G.top - 26, width: w, height: G.plot + 26 }));
      if (!this.drag) st.ghost.append(svg("line", { class: "auto-cell-line", x1: X, x2: X + w, y1: G.py(v), y2: G.py(v) }));
      where = span[1] - span[0] === 1 && Number.isInteger(span[0]) ? skStepName(span[0]) : `${skStepName(span[0])} to ${skStepName(span[1])}`;
    } else st.ghost.append(svg("line", { class: "auto-cell-edge", x1: G.px(x), x2: G.px(x), y1: G.top - 26, y2: G.bottom }));
    if (label === "add") st.ghost.append(svg("circle", { class: "auto-ghost-point", cx: G.px(x), cy: G.py(v), r: 5 }));
    skTipAt(st.tip, `${label === "bend" ? "Drag to bend. " : ""}Step ${where}: ${this.text(l, v)}${this.becomes(l, span ? span[0] : x, v)}`, G.px(x), G.py(v), G.x0, G.right, G.bottom);
  }
  playheads(data) {
    const n = this.m.mod.lanes || 0, lanes = [];
    if (data && !this.root.hidden) for (let i = 0; i < n && data[this.laneAt + i] >= 0; i++) lanes.push(data[this.laneAt + i]);
    if (!lanes.length && !this.lanes.length) return;
    this.lanes = lanes;
    for (const st of this.strips.values()) this.drawHeads(st);
  }
  drawHeads(st) {
    const G = this.geo(st), glide = st.l.glide || 0;
    st.heads.replaceChildren(...this.lanes.flatMap((at, i) => {
      const x = at % G.len, X = G.px(x), cls = i ? " is-older" : "";
      return [svg("line", { class: "auto-head" + cls, x1: X, x2: X, y1: G.big ? G.top : 0, y2: G.big ? G.bottom : G.H }), ...(st.pts.length ? [svg("circle", { class: "auto-dot" + cls, cx: X, cy: G.py(skAutoEval(st.pts, x, glide)), r: i ? 2.5 : 3.5 })] : [])];
    }));
    // While the sequence has a note down, the key the curve is on (or nearest).
    const lit = new Set();
    if (st.keyEls.size && this.lanes.length && this.panel.down && this.panel.down.length && st.pts.length && st.l.on !== false && !st.l.paused)
      lit.add(Math.round((skAutoEval(st.pts, this.lanes[0] % G.len, glide) - 0.5) * 2 * this.span(st.l)));
    skLightKeys(st.keyEls, lit);
  }

  // ---- editing ----------------------------------------------------------------------
  // The curve about to be edited; an empty one starts from where the knob is.
  editable(st) { const p = st.pts.map((q) => q.slice()); return p.length ? p : [[0, this.snapV(st.l, this.neutral(st.l)), SK_AUTO.step, 0]]; }
  commit(st, pts) {
    // Points keep their place in the list, so the selection holds.
    this.writePoints(st.l.id, pts.map((p) => [p[0], this.fromV(st.l, p[1]), p[2], p[3] || 0]));
  }
  hit(pts, G, p) {
    let best = -1, d = 12;
    pts.forEach((q, i) => { const e = Math.hypot(G.px(q[0]) - p.x, G.py(q[1]) - p.y); if (e < d) { d = e; best = i; } });
    return best;
  }
  shapeOf(p) { return p[2] === SK_AUTO.step ? "step" : p[2] === SK_AUTO.scurve ? "s" : Math.abs(p[3] || 0) < 0.02 ? "line" : p[3] > 0 ? "in" : "out"; }
  setShape(k) {
    const st = this.strips.get(this.open), pts = st && this.editable(st), p = pts && pts[this.sel];
    if (!p || !pts[this.sel + 1]) return;
    [p[2], p[3]] = { step: [1, 0], line: [0, 0], in: [0, SK_AUTO.ease], out: [0, -SK_AUTO.ease], s: [2, SK_AUTO.ease] }[k];
    this.commit(st, pts);
  }
  // Bends a line so that it passes through (x, v).
  bend(pts, i, x, v) {
    const a = pts[i], b = pts[i + 1];
    if (!b || a[2] === SK_AUTO.step || Math.abs(b[1] - a[1]) < 1e-6) return;
    const t = Math.min(0.96, Math.max(0.04, (x - a[0]) / (b[0] - a[0]))), f = Math.min(0.99, Math.max(0.01, (v - a[1]) / (b[1] - a[1])));
    if (a[2] !== SK_AUTO.scurve) { a[3] = Math.max(-1, Math.min(1, Math.log2(Math.log(f) / Math.log(t)) / 3)); return; }
    if (Math.abs(t - 0.5) < 0.08) return;   // an S always passes through its middle
    const u = t < 0.5 ? 2 * t : 2 * (1 - t), g = 2 * Math.min(0.49, t < 0.5 ? f : 1 - f);
    a[3] = Math.max(0.02, Math.min(1, Math.log2(Math.max(1, Math.log(g) / Math.log(u))) / 3));
  }
  // Draw and Steps. A stroke covers every block it touches, whole, and the rest
  // of the curve stays as it was before it. Held levels (Steps, and snapped
  // pitches) give each block one; otherwise the line inside is as drawn.
  startStroke(st, x, v, G, free) {
    const D = { st, kind: "stroke", base: this.editable(st), x, v, g: this.block(free), held: this.tool === "steps" || this.snaps(st.l), cells: new Map(), raw: [[x, v]] };
    this.stroke(D, x, v, G);
    return D;
  }
  stroke(D, x, v, G) {
    const l = D.st.l, step = SK_AUTO.step;
    let ins;
    if (D.held && D.g) {
      const from = this.cell(G, D.x, D.g)[0], to = this.cell(G, x, D.g)[0], dir = Math.sign(to - from);
      for (let i = from + dir; i !== to && dir; i += dir) D.cells.set(i, this.snapV(l, D.v + ((v - D.v) * (i - from)) / (to - from)));
      D.cells.set(to, v);
      const all = [...D.cells.keys()].sort((p, q) => p - q);
      D.span = [all[0] * D.g, Math.min(G.len, (all[all.length - 1] + 1) * D.g)];
      ins = all.map((i) => [i * D.g, D.cells.get(i), step, 0]);
    } else {
      const lo = Math.min(D.x, x), hi = Math.max(D.x, x);
      if (hi > lo) D.raw = [...D.raw.filter((p) => p[0] < lo || p[0] > hi || p[0] === D.x), [x, v]].sort((p, q) => p[0] - q[0]);
      else D.raw.find((p) => p[0] === x)[1] = v;
      const first = D.raw[0], last = D.raw[D.raw.length - 1];
      D.span = D.g ? [this.cell(G, first[0], D.g)[1], this.cell(G, last[0], D.g)[2]] : [first[0], last[0]];
      ins = [[D.span[0], first[1]], ...D.raw.filter((p) => p[0] > D.span[0] + 1e-4 && p[0] < D.span[1] - 1e-4), [D.span[1], last[1]]].map((p) => [p[0], p[1], D.held ? step : 0, 0]);
      if (D.held) ins.pop();
    }
    D.x = x; D.v = v;
    if (D.span[1] - D.span[0] < 0.02) { D.pts = D.base; return; }
    D.pts = skAutoSplice(D.base, D.span[0], D.span[1], ins, G.len);
    D.moved = true;
  }
  bind(st) {
    const el = st.area, l = st.l;
    const at = (e) => { const r = st.svg.getBoundingClientRect(), G = this.geo(st); return { x: ((e.clientX - r.left) * G.W) / (r.width || 1), y: ((e.clientY - r.top) * G.H) / (r.height || 1), G }; };
    const snapX = (x, e, G) => (e.shiftKey || !this.grid ? x : Math.min(G.len, Math.round(x / this.grid) * this.grid));
    // Over the piano, the ruler or a scroll bar, not the curve.
    const edge = (p, G) => (p.x > G.right + 1 ? "vbar" : G.sideways && p.y > G.bottom + 3 ? "xbar" : p.x < G.x0 - 6 ? "side" : p.y < G.top - 6 ? "top" : null);
    const pan = (p) => {
      const D = this.drag, g = D.G, B = this.bars(g);
      if (D.where === "side") this.setView(st, { v1: g.v1 + (p.y - D.p.y) / g.h });
      else if (D.where === "top") { const dx = (D.p.x - p.x) / g.sw; this.setView(st, { a: g.a + dx, b: g.b + dx }); }
      else if (D.where === "vbar" && B.v) this.setView(st, { v1: g.hi - ((p.y - D.off - g.top) / Math.max(1, g.plot - B.v[1])) * (g.hi - g.lo - (g.v1 - g.v0)) });
      else if (D.where === "xbar" && B.x) { const w = g.b - g.a, a = Math.min(g.n - w, Math.max(0, ((p.x - D.off - g.x0) / Math.max(1, g.right - g.x0 - B.x[1])) * (g.n - w))); this.setView(st, { a, b: a + w }); }
    };
    el.addEventListener("pointerdown", (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      if (this.open !== l.id) { this.open = l.id; this.sel = -1; this.build(); return; }
      el.focus({ preventScroll: true });
      el.setPointerCapture(e.pointerId);
      const p = at(e), G = p.G, x = G.x(p.x), v = this.snapV(l, G.v(p.y)), pts = this.editable(st);
      const where = edge(p, G);
      if (where) {
        const B = this.bars(G), bar = where === "vbar" ? B.v : where === "xbar" ? B.x : null, at0 = where === "vbar" ? p.y : p.x;
        // Beside the thumb, it jumps there first.
        this.drag = { st, kind: "pan", where, p, G, off: bar ? (at0 >= bar[0] && at0 <= bar[0] + bar[1] ? at0 - bar[0] : bar[1] / 2) : 0 };
        this.drawTip(st, null);
        pan(p);
        return;
      }
      if (this.tool !== "points") {
        this.drag = this.startStroke(st, x, v, G, e.shiftKey);
        this.draw(st, this.drag.pts);
        this.drawTip(st, x, v, this.drag.g ? this.drag.span : null);
        return;
      }
      const i = this.hit(pts, G, p), now = performance.now(), last = this.lastDown;
      // Double-clicks are found here: the browser's own event is lost when the
      // editor redraws between the clicks.
      const twice = last && now - last.t < 400 && Math.hypot(p.x - last.x, p.y - last.y) < 6;
      this.lastDown = twice ? null : { t: now, x: p.x, y: p.y };
      if (twice && i >= 0 && pts.length > 1) { pts.splice(i, 1); this.sel = -1; this.commit(st, pts); return; }
      if (twice && i < 0) {
        const nx = snapX(x, e, G), k = skAutoAt(pts, nx), from = pts[k];
        pts.splice(k + 1, 0, [nx, v, from ? from[2] : 0, from ? from[3] : 0]);
        this.sel = k + 1;
        this.drag = { st, kind: "point", pts, i: k + 1, moved: true };
        this.draw(st, pts);
        return;
      }
      this.sel = i;
      if (i >= 0) this.drag = { st, kind: "point", pts, i };
      else {
        const k = skAutoAt(pts, x);
        if (k >= 0 && pts[k + 1] && Math.abs(G.py(skAutoEval(pts, x, l.glide || 0)) - p.y) < 12) { this.sel = k; this.drag = { st, kind: "bend", pts, i: k, y0: p.y }; }
      }
      this.draw(st, st.pts);
    });
    el.addEventListener("pointermove", (e) => {
      if (this.open !== l.id) return;
      const p = at(e), G = p.G, D = this.drag && this.drag.st === st ? this.drag : null, v = this.snapV(l, G.v(p.y));
      let x = G.x(p.x), tip = v;
      if (D && D.kind === "pan") { pan(p); return; }
      const where = D ? null : edge(p, G);
      el.classList.toggle("can-pan", where === "side" || where === "top");
      el.classList.toggle("on-bar", where === "vbar" || where === "xbar");
      if (where) { this.drawTip(st, null); return; }
      if (!D) {
        if (this.tool !== "points") { const g = this.block(e.shiftKey); this.drawTip(st, x, v, g ? this.cell(G, x, g).slice(1) : null); return; }
        const i = this.hit(st.pts, G, p), k = skAutoAt(st.pts, x), on = skAutoEval(st.pts, x, l.glide || 0);
        if (i >= 0) this.drawTip(st, st.pts[i][0], st.pts[i][1]);
        else if (st.pts[k + 1] && k >= 0 && st.pts[k][2] !== SK_AUTO.step && Math.abs(G.py(on) - p.y) < 12) this.drawTip(st, x, on, null, "bend");
        else this.drawTip(st, snapX(x, e, G), v, null, "add");
        return;
      }
      if (D.kind === "stroke") this.stroke(D, x, v, G);
      else if (D.kind === "bend") { if (D.moved || Math.abs(p.y - D.y0) > 3) { D.moved = true; this.bend(D.pts, D.i, x, G.v(p.y)); } tip = skAutoEval(D.pts, x); }
      else {
        const q = D.pts[D.i], prev = D.pts[D.i - 1], next = D.pts[D.i + 1];
        x = Math.min(next ? next[0] : G.len, Math.max(prev ? prev[0] : 0, snapX(x, e, G)));
        if (q[0] !== x || q[1] !== v) { q[0] = x; q[1] = v; D.moved = true; }
      }
      if (D.moved) this.draw(st, D.pts);
      this.drawTip(st, x, tip, D.kind === "stroke" && D.g ? D.span : null);
    });
    const end = () => {
      const D = this.drag;
      if (!D || D.st !== st) return;
      this.drag = null;
      if (D.moved) this.commit(st, D.kind === "stroke" ? skAutoSimplify(D.pts, 1) : D.pts);
    };
    el.addEventListener("wheel", (e) => {
      if (this.open !== l.id || this.drag) return;
      const p = at(e), G = p.G, unit = e.deltaMode === 1 ? 16 : e.deltaMode === 2 ? 200 : 1, dy = e.deltaY * unit, dx = e.deltaX * unit;
      if (e.ctrlKey || e.metaKey || e.altKey) {
        e.preventDefault();
        const by = Math.exp(-Math.max(-60, Math.min(60, dy || dx)) * (Math.abs(dy) < 15 ? 0.012 : 0.004));
        this.zoom(st, e.altKey ? "x" : "v", by, e.altKey ? G.a + (p.x - G.x0) / G.sw : G.v(p.y));
        return;
      }
      if (performance.now() - this.pageWheel < 100) return;   // the page is being scrolled
      const along = (e.shiftKey ? dy || dx : dx) / G.sw, up = e.shiftKey ? 0 : -dy / G.h;
      // At its end, the page scrolls on.
      if (this.setView(st, { v1: G.v1 + up, a: G.a + along, b: G.b + along })) e.preventDefault();
    }, { passive: false });
    el.addEventListener("pointerup", end);
    el.addEventListener("pointercancel", end);
    el.addEventListener("pointerleave", () => { if (!this.drag && this.open === l.id) this.drawTip(st, null); });
    el.addEventListener("contextmenu", (e) => {
      if (this.open !== l.id) return;
      e.preventDefault();
      const p = at(e), i = this.hit(st.pts, p.G, p), items = [];
      if (i >= 0 && this.tool === "points") {
        this.sel = i;
        this.draw(st, st.pts);
        const now = this.shapeOf(st.pts[i]);
        if (st.pts[i + 1]) items.push(...[["step", "Step"], ["line", "Line"], ["in", "Ease in"], ["out", "Ease out"], ["s", "Ease in and out"]].map(([k, t]) => ({ label: t, checked: k === now, run: () => this.setShape(k) })), null);
        items.push({ label: "Delete point", disabled: st.pts.length < 2, run: () => { const pts = this.editable(st); pts.splice(i, 1); this.sel = -1; this.commit(st, pts); } });
      }
      items.push({ label: "Clear this curve", disabled: !st.pts.length, run: () => { this.sel = -1; this.write((bank) => { delete bank.patterns[this.panel.index()].auto[l.id]; }); } });
      this.app.menu(e.clientX, e.clientY, items);
    });
    el.addEventListener("keydown", (e) => {
      if (this.open !== l.id) return;
      const pts = this.editable(st), len = this.len(l), stop = () => { e.preventDefault(); e.stopPropagation(); };
      if (e.key === "," || e.key === ".") {
        stop();
        const n = (this.sel + (e.key === "." ? 1 : this.sel < 0 ? 0 : -1) + pts.length) % pts.length;
        if (this.tool !== "points") { this.tool = "points"; this.sel = n; this.build(); return; }
        this.sel = n;
        if (st.pts[n]) this.reveal(st, st.pts[n]);
        this.draw(st, st.pts); if (st.pts[n]) this.drawTip(st, st.pts[n][0], st.pts[n][1]);
        return;
      }
      const p = pts[this.sel];
      if (!p) return;
      if (e.key === "Delete" || e.key === "Backspace") { stop(); if (pts.length > 1) { pts.splice(this.sel, 1); this.sel = -1; this.commit(st, pts); } return; }
      const d = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, 1], ArrowDown: [0, -1] }[e.key];
      if (!d) return;
      stop();
      const prev = pts[this.sel - 1], next = pts[this.sel + 1], dv = this.snaps(l) ? 1 / (2 * this.span(l)) : e.shiftKey ? 0.002 : 0.02;
      p[0] = Math.min(next ? next[0] : len, Math.max(prev ? prev[0] : 0, p[0] + d[0] * (e.shiftKey ? 0.05 : this.grid || 0.05)));
      p[1] = this.snapV(l, p[1] + d[1] * dv);
      this.reveal(st, p);
      this.commit(st, pts);
    });
  }
}
