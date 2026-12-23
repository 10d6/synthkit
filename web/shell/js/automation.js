// The sequencer's automation (API.md §4b, PAGE.md §10): curves under the piano
// roll that move a control, or act as a mod source, as each key's pattern
// plays. What each of the four moves is saved once per sound, under
// "sk.seq".auto; its curves with each pattern, under patterns[i].auto[id]:
// points [x, y, line, bend], x in steps, y in the control's own units.

const SK_AUTO = { max: 4, maxPoints: 256, maxLen: 64, line: 0, step: 1, scurve: 2, ease: 0.45 };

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
    this.lanes = [];      // where each playing key is, in steps, newest first
    const m = this.m;
    this.laneAt = m.mod.sources.length + m.params.length + (m.mod.shapes || 0) * 2;

    const seg = h("div", { class: "seg seg-small", role: "radiogroup", "aria-label": "Drawing tool" });
    this.toolBtns = [["draw", "Draw"], ["points", "Points"], ["steps", "Steps"]].map(([k, t]) =>
      h("button", { type: "button", class: "seg-btn", role: "radio", text: t, "data-tool": k, onclick: () => { this.tool = k; this.sel = -1; this.build(); } }));
    seg.append(...this.toolBtns);
    this.toolSeg = seg;
    this.hint = h("span", { class: "shape-hint" });
    this.addBtn = h("button", { type: "button", class: "btn btn-small auto-add", onclick: () => this.addMenu() }, "Add automation");
    this.list = h("div", { class: "auto-list" });
    this.root = h("div", { class: "auto" }, h("div", { class: "shape-bar" }, h("span", { class: "auto-title", text: "Automation" }), seg, this.hint, this.addBtn), this.list);

    m.onCustom("sk.seq", () => { if (!this.writing) this.build(); });
    m.on("arp.pattern", () => { this.sel = -1; this.build(); });
    m.on("arp.on", () => this.build());
    m.onMod(() => this.sync());
    m.onAny((i, v, source) => {
      if (i < 0) return;
      if (source === "ui") this.pauseFor(i);
      if (this.layers().some((l) => l.target === m.params[i].id)) this.drawAll();
    });
    if (m.param("sk.scaleSlot")) skPatchScales(m).watch(() => this.drawAll()); else m.onLayout(() => this.drawAll());
    if (m.sourceIndex.has("arp.phrase"))
      app.modMeters.onSource("arp.phrase", () => this.playheads(app.modMeters.latest));
    // A plugin's engine outlives its window: a curve paused in an earlier one
    // would stay so, with nothing here to show it. Send each part's once.
    if (app.host) {
      const sent = new Set();
      this.greet = () => {
        if (!m.sink || sent.has(m.part)) return;
        sent.add(m.part);
        if (this.layers().length) m.sink.custom("sk.seq", JSON.stringify(this.bank()));
      };
      m.onPart(this.greet);
      setTimeout(this.greet);
    }
    this.build();
  }

  // ---- data ---------------------------------------------------------------------
  bank() { return this.m.custom("sk.seq") || {}; }
  layers(bank = this.bank()) { return Array.isArray(bank.auto) ? bank.auto : []; }
  layer(id) { return this.layers().find((l) => l.id === id); }
  points(id, bank = this.bank()) {
    const p = (bank.patterns || [])[this.panel.index()];
    return ((p && p.auto && p.auto[id]) || []).map((q) => [q[0], q[1], q[2] || 0, q[3] || 0]);
  }
  // Changes the bank through fn, as one undo step. quiet: what the page does by
  // itself (a pause), neither undone nor a change to the sound.
  write(fn, quiet) {
    const bank = this.bank();
    fn(bank);
    if (bank.auto && !bank.auto.length) delete bank.auto;
    this.writing = true;
    try { this.m.setCustom("sk.seq", bank, { quiet }); } finally { this.writing = false; }
    this.build();
  }
  writePoints(id, pts) {
    this.write((bank) => { const p = bank.patterns[this.panel.index()]; p.auto = { ...p.auto, [id]: pts.slice(0, SK_AUTO.maxPoints).map((q) => q.map((v) => Math.round(v * 1e5) / 1e5)) }; });
  }
  change(id, patch) { this.write((bank) => Object.assign(bank.auto.find((l) => l.id === id), patch)); }

  // The vertical axis: 0…1 up the editor to and from saved values.
  scaleSize() { const s = skScaleNow(this.m); return s ? s.scale.notes.length : 12; }
  isPitch(l) { return l.target === "sk.pitch"; }
  isAdd(l) { return l.mode === "add"; }
  span(l) { return l.snap === "scale" ? this.scaleSize() : 12; }   // pitch: this far up and down
  toV(l, y) { return !l.target ? y : this.isPitch(l) ? 0.5 + y / (2 * this.span(l)) : this.isAdd(l) ? 0.5 + y / 2 : this.m.toNorm(l.target, y); }
  fromV(l, v) { return !l.target ? v : this.isPitch(l) ? (v - 0.5) * 2 * this.span(l) : this.isAdd(l) ? (v - 0.5) * 2 : this.m.fromNorm(l.target, v); }
  snapV(l, v) {
    v = Math.min(1, Math.max(0, v));
    if (!this.snaps(l)) return v;
    const n = 2 * this.span(l);
    return Math.round(v * n) / n;
  }
  snaps(l) { return this.isPitch(l) && l.snap !== "off"; }
  centred(l) { return !!l.target && (this.isPitch(l) || this.isAdd(l)); }
  text(l, v) {
    if (this.isPitch(l)) {
      const y = Math.round(this.fromV(l, v) * 10) / 10, n = (y > 0 ? "+" : y < 0 ? "−" : "") + Math.abs(y);
      return l.snap === "scale" ? `${n} ${Math.abs(y) === 1 ? "step" : "steps"}` : `${n} st`;
    }
    if (l.target && !this.isAdd(l)) return this.m.format(l.target, this.fromV(l, v));
    const p = Math.round((l.target ? v * 2 - 1 : v) * 100);
    return (l.target && p > 0 ? "+" : p < 0 ? "−" : "") + Math.abs(p) + "%";
  }
  // Points with y up the editor.
  viewPoints(l) { return this.points(l.id).map((p) => [p[0], this.toV(l, p[1]), p[2], p[3]]); }
  // Where a curve starts from before anything is drawn: the knob, or no change.
  neutral(l) { return !l.target ? 0 : this.centred(l) ? 0.5 : this.m.norm(l.target); }
  len(l) { return l.length || this.panel.pattern.steps; }

  name(id) { const p = id && this.m.param(id); return id ? (p ? p.name : id) : "Mod source"; }
  // Controls the engine lets a curve move (automation.cpp, autoTargetAllowed).
  targets() {
    const ok = (id) => !id.startsWith("arp.") || id === "arp.keyLevel" || id === "arp.seqLevel";
    const groups = skDestinationGroups(this.m).map((g) => ({ label: g.label, items: g.items.filter((it) => ok(it.id)) })).filter((g) => g.items.length);
    return [{ label: "Many controls", items: [{ id: "mod", name: "Mod source", hint: "routed in Modulation" }] }, ...groups];
  }

  // ---- what each one does -----------------------------------------------------------
  addMenu() {
    skPicker.open(this.app, this.addBtn, { title: "Automate", groups: this.targets(), value: "", onPick: (t) => this.add(t === "mod" ? "" : t) });
  }
  settingsFor(target, bank, id) {
    if (!target) return { follow: "tail" };
    // A second curve on the same control adds to the first.
    const taken = this.layers(bank).some((l) => l.id !== id && l.target === target && l.mode !== "add");
    return { target, mode: taken ? "add" : "set", ...(target === "sk.pitch" ? { snap: "semitones", follow: "held" } : { follow: "tail" }) };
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
    this.m.history ? this.m.history.batch("removing automation", () => this.removeNow(id)) : this.removeNow(id);
  }
  removeNow(id) {
    const routes = this.m.routes(), left = routes.filter((r) => r.src !== `arp.auto${id}` && r.via !== `arp.auto${id}`);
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
    if (this.isPitch(l)) { this.change(id, { mode }); return; }
    const knob = this.m.norm(l.target);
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
    this.root.hidden = !this.panel.isSeq();
    if (this.root.hidden) { this.lanes = []; this.badges(); return; }
    if (this.drag) { this.drag = null; }
    const focus = document.activeElement && this.root.contains(document.activeElement) ? document.activeElement.dataset.k : null;
    const layers = this.layers();
    if (this.open && !layers.some((l) => l.id === this.open)) this.open = 0;
    this.strips.clear();
    this.list.replaceChildren(...layers.map((l) => this.strip(l)));
    this.toolSeg.hidden = this.hint.hidden = !layers.length;
    this.toolBtns.forEach((b) => b.setAttribute("aria-checked", String(b.dataset.tool === this.tool)));
    this.hint.textContent = { draw: "Drag across a curve to draw it.", points: "Drag a point to move it, or a line to bend it. Double-click adds or removes a point.", steps: "Drag across to give each step one level." }[this.tool];
    this.addBtn.disabled = layers.length >= SK_AUTO.max;
    this.sync();
    this.drawAll();
    this.badges();
    if (focus) { const el = this.root.querySelector(`[data-k="${focus}"]`); if (el) el.focus({ preventScroll: true }); }
  }
  strip(l) {
    const id = l.id, open = this.open === id, k = (n) => `${id}-${n}`, on = l.on !== false;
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
    head.append(note, h("span", { class: "auto-gap" }),
      btn("on", on ? "On" : "Off", () => this.change(id, { on: !on }), { "aria-pressed": String(on), "aria-label": `Automation ${id}` }),
      btn("remove", "×", () => this.remove(id), { "aria-label": `Remove automation ${id}`, title: "Remove" }));
    const root = h("div", { class: `auto-strip auto-c${id}` + (on && !l.paused ? "" : " is-idle") }, head);
    const st = { l, root, note, shape: null };

    if (open) {
      const row = h("div", { class: "auto-row" });
      if (l.target) row.append(seg("mode", "Set or add", l.mode || "set", [["set", "Set", "The curve is the value; the knob waits underneath"], ["add", "Add", "The curve moves the control up or down from its knob"]], (v) => this.setMode(id, v)));
      if (this.isPitch(l)) row.append(field("Snap", "", select("snap", "Snap", l.snap || "semitones", [["semitones", "Semitones"], ["scale", "Scale steps"], ["off", "Off"]], (v) => this.setSnap(id, v))));
      const glides = [0, 0.125, 0.25, 0.5, 1], g = l.glide || 0;
      row.append(field("Glide", "How long each jump takes, easing in and out. The curve you drew doesn't change.",
        select("glide", "Glide", String(g), [...new Set([...glides, g])].sort((a, b) => a - b).map((v) => [String(v), { 0: "Off", 0.125: "⅛ step", 0.25: "¼ step", 0.5: "½ step", 1: "1 step" }[v] || `${v} steps`]), (v) => this.change(id, { glide: Number(v) }))));
      row.append(field("Length", "A loop of its own length runs against the pattern's.", btn("len-", "−", () => this.setLength(id, -1), { "aria-label": "Shorter loop" }),
        h("span", { class: "auto-len", text: l.length ? `${l.length} steps` : "Pattern" }), btn("len+", "+", () => this.setLength(id, 1), { "aria-label": "Longer loop" })));
      row.append(field("Notes follow", "Whether a note that has ended, but is still ringing, keeps moving with the curve.",
        select("follow", "Notes follow", l.follow || "tail", [["tail", "To the end of the tail"], ["held", "Until they're let go"], ["start", "Only where they start"]], (v) => this.change(id, { follow: v }))));
      const keys = h("input", { type: "checkbox", "data-k": k("keys"), checked: !!l.keys, onchange: () => this.change(id, { keys: keys.checked }) });
      row.append(h("label", { class: "auto-field" }, keys, h("span", { class: "arp-label", text: "The held key too" })));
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
    st.root = root;
    this.strips.set(id, st);
    this.bind(st);
    return root;
  }
  // Notes beside a strip's name that follow other panels.
  sync() {
    const routes = this.strips.size ? this.m.routes() : [];
    for (const { l, note } of this.strips.values()) {
      if (l.target) {
        const p = this.m.param(l.target);
        note.textContent = !p ? "This synth has no such control" : l.paused ? "Paused: you turned its knob" : "";
        continue;
      }
      const mine = routes.filter((r) => r.src === `arp.auto${l.id}`);
      note.textContent = mine.length ? "Moves " + mine.map((r) => `${this.name(r.dst)} ${r.amt > 0 ? "+" : r.amt < 0 ? "−" : ""}${Math.round(Math.abs(r.amt) * 100)}%`).join(", ") : "Moves nothing yet: add a route";
    }
  }
  // Which curve moves a control, on the control itself.
  badges() {
    const by = new Map();
    if (this.panel.isSeq()) for (const l of this.layers()) if (l.target && l.on !== false && !l.paused && this.points(l.id).length) by.set(l.target, l);
    for (const c of this.app.controls) {
      const l = by.get(c.p.id);
      c.root.classList.toggle("is-automated", !!l);
      if (l) { c.root.dataset.auto = l.id; c.root.classList.toggle("is-auto-set", l.mode !== "add"); }
      else { delete c.root.dataset.auto; c.root.classList.remove("is-auto-set"); }
    }
  }

  // ---- drawing --------------------------------------------------------------------
  geo(st) {
    const l = st.l, big = this.open === l.id, L = this.panel.layout(), W = this.panel.W, H = big ? 150 : 38, pad = big ? 9 : 5;
    const len = this.len(l), n = Math.max(len, this.panel.pattern.steps), x0 = L.labelW, sw = (W - x0 - 4) / n;
    return { l, big, W, H, pad, len, n, x0, sw, right: x0 + n * sw, px: (x) => x0 + x * sw, py: (v) => pad + (1 - v) * (H - 2 * pad),
      x: (px) => Math.min(len, Math.max(0, (px - x0) / sw)), v: (py) => Math.min(1, Math.max(0, 1 - (py - pad) / (H - 2 * pad))) };
  }
  drawAll() { if (!this.root.hidden) for (const st of this.strips.values()) this.draw(st); }
  // The curve as a path, from `from` steps along.
  path(G, pts, from) {
    const l = G.l, glide = l.glide || 0, out = [];
    const go = (x, v) => out.push(`${out.length ? "L" : "M"}${Math.min(G.px(from + x), G.right).toFixed(1)} ${G.py(v).toFixed(1)}`);
    go(0, skAutoEval(pts, 0, glide));
    pts.forEach((p, i) => {
      if (p[0] >= G.len) return;
      const b = pts[i + 1], held = i && pts[i - 1][2] === SK_AUTO.step, end = Math.min(G.len, b ? b[0] : G.len);
      if (held) go(p[0], pts[i - 1][1]);
      const bent = b && p[2] !== SK_AUTO.step && p[3], slide = held && glide;
      if (!slide) go(p[0], p[1]);
      if (bent || slide) { const w = bent ? end - p[0] : Math.min(glide, end - p[0]); for (let k = 1; k <= 24; k++) { const x = p[0] + (w * k) / 24 - 1e-5; go(x, skAutoEval(pts, x, glide)); } }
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
    const line = (cls, x1, y1, x2, y2) => s.append(svg("line", { class: cls, x1, y1, x2, y2 }));
    const label = (v, y) => { const t = svg("text", { class: "arp-row-label", x: G.x0 - 8, y, "text-anchor": "end" }); t.textContent = this.text(l, v); s.append(t); };
    if (G.big && this.snaps(l)) for (let i = 0, n = 2 * this.span(l); i <= n; i++) line("auto-row-line", G.x0, G.py(i / n), G.right, G.py(i / n));
    for (let i = 0; i <= G.n; i++) line(i % 16 === 0 ? "grid-bar" : i % 4 === 0 ? "grid-beat" : "grid-sub", G.px(i), G.pad, G.px(i), G.H - G.pad);
    if (G.big) { label(1, G.py(1) + 7); label(0.5, G.py(0.5) + 3); label(0, G.py(0)); }
    if (this.centred(l)) line("auto-zero", G.x0, G.py(0.5), G.right, G.py(0.5));
    else if (G.big && l.target && drawn.length) {
      const y = G.py(this.m.norm(l.target));
      line("auto-knob", G.x0, y, G.right, y);
      const t = svg("text", { class: "arp-row-label", x: G.x0 + 5, y: y + (y > G.H / 2 ? -4 : 11) }); t.textContent = "knob"; s.append(t);
    }
    const zero = G.py(this.centred(l) ? 0.5 : 0);
    for (let from = 0, k = 0; from < G.n; from += G.len, k++) {
      const d = this.path(G, show, from), x1 = Math.min(G.right, G.px(from + G.len));
      s.append(svg("path", { class: "auto-fill" + (k ? " is-repeat" : ""), d: `${d}L${x1.toFixed(1)} ${zero}L${G.px(from).toFixed(1)} ${zero}Z` }));
      s.append(svg("path", { class: "auto-line" + (k ? " is-repeat" : "") + (drawn.length ? "" : " is-empty"), d }));
      if (k) { line("auto-loop", G.px(from), 0, G.px(from), G.H); if (G.big && k === 1) { const t = svg("text", { class: "arp-row-label", x: G.px(from) + 5, y: 14 }); t.textContent = "repeats"; s.append(t); } }
    }
    if (!drawn.length && G.big) { const t = svg("text", { class: "arp-row-label", x: G.x0 + 8, y: G.H - 14 }); t.textContent = "Nothing drawn in this pattern"; s.append(t); }
    if (G.big && this.tool === "points") {
      const a = drawn[this.sel], b = drawn[this.sel + 1];
      if (a && b) {
        let d = "";
        for (let k = 0; k <= 24; k++) { const x = a[0] + ((b[0] - a[0]) * k) / 24 - (k === 24 ? 1e-5 : 0); d += `${k ? "L" : "M"}${G.px(x).toFixed(1)} ${G.py(skAutoEval(drawn, x, l.glide || 0)).toFixed(1)}`; }
        s.append(svg("path", { class: "auto-line is-sel", d }));
      }
      drawn.forEach((p, i) => { if (p[0] <= G.len) s.append(svg("circle", { class: "auto-point" + (p[2] === SK_AUTO.step ? " is-step" : "") + (i === this.sel ? " is-sel" : ""), cx: G.px(p[0]), cy: G.py(p[1]), r: 4.5 })); });
    }
    st.heads = svg("g"); st.tip = svg("g");
    s.append(st.heads, st.tip);
    this.drawHeads(st);
    if (st.shape) {
      const p = drawn[this.sel], now = p && drawn[this.sel + 1] ? this.shapeOf(p) : null;
      for (const b of st.shape) { b.disabled = !now; b.setAttribute("aria-checked", String(b.dataset.shape === now)); }
    }
  }
  drawTip(st, x, v) {
    st.tip.replaceChildren();
    if (x === null) return;
    const G = this.geo(st), text = `Step ${Math.floor(Math.min(x, G.len - 0.01)) + 1}: ${this.text(st.l, v)}`, w = text.length * 6 + 12;
    const tx = Math.min(G.W - w - 4, Math.max(G.x0, G.px(x) + 12)), ty = Math.min(G.H - 20, Math.max(2, G.py(v) - 26));
    const t = svg("text", { class: "auto-tip-text", x: tx + 6, y: ty + 12.5 }); t.textContent = text;
    st.tip.append(svg("rect", { class: "auto-tip", x: tx, y: ty, width: w, height: 18, rx: 4 }), t);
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
      return [svg("line", { class: "auto-head" + cls, x1: X, x2: X, y1: 0, y2: G.H }), ...(st.pts.length ? [svg("circle", { class: "auto-dot" + cls, cx: X, cy: G.py(skAutoEval(st.pts, x, glide)), r: i ? 2.5 : 3.5 })] : [])];
    }));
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
  // Draw and Steps: from the last point of the stroke to this one.
  stroke(st, D, x, v, G) {
    const step = SK_AUTO.step, snaps = this.snaps(st.l);
    if (this.tool === "steps") {
      const last = Math.ceil(G.len) - 1, a = Math.min(last, Math.floor(Math.min(D.x, x))), b = Math.min(last, Math.floor(Math.max(D.x, x)));
      for (let s = a; s <= b; s++) D.pts = skAutoSplice(D.pts, s, Math.min(G.len, s + 1), [[s, v, step, 0]], G.len);
    } else {
      // Snapped pitches are drawn as held levels, a quarter step at the finest.
      const q = (n) => (snaps ? Math.round(n * 4) / 4 : n), a = q(Math.min(D.x, x)), b = q(Math.max(D.x, x));
      if (b - a <= 0.02) return;
      const [va, vb] = x > D.x ? [D.v, v] : [v, D.v];
      D.pts = skAutoSplice(D.pts, a, b, snaps ? [[a, v, step, 0]] : [[a, va, 0, 0], [b, vb, 0, 0]], G.len);
    }
    D.x = x; D.v = v; D.moved = true;
  }
  bind(st) {
    const el = st.area, l = st.l;
    const at = (e) => { const r = st.svg.getBoundingClientRect(), G = this.geo(st); return { x: ((e.clientX - r.left) * G.W) / (r.width || 1), y: ((e.clientY - r.top) * G.H) / (r.height || 1), G }; };
    const snapX = (x, e) => (e.shiftKey ? x : Math.round(x * 4) / 4);
    el.addEventListener("pointerdown", (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      if (this.open !== l.id) { this.open = l.id; this.sel = -1; this.build(); return; }
      el.focus({ preventScroll: true });
      el.setPointerCapture(e.pointerId);
      const p = at(e), G = p.G, x = G.x(p.x), v = this.snapV(l, G.v(p.y)), pts = this.editable(st);
      if (this.tool !== "points") {
        this.drag = { st, kind: "stroke", pts, x, v };
        if (this.tool === "steps") { this.stroke(st, this.drag, x, v, G); this.draw(st, this.drag.pts); }
        return;
      }
      const i = this.hit(pts, G, p), now = performance.now(), last = this.lastDown;
      // Double-clicks are found here: the browser's own event is lost when the
      // editor redraws between the clicks.
      const twice = last && now - last.t < 400 && Math.hypot(p.x - last.x, p.y - last.y) < 6;
      this.lastDown = twice ? null : { t: now, x: p.x, y: p.y };
      if (twice && i >= 0 && pts.length > 1) { pts.splice(i, 1); this.sel = -1; this.commit(st, pts); return; }
      if (twice && i < 0) {
        const nx = snapX(x, e), k = skAutoAt(pts, nx), from = pts[k];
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
      if (!D) { this.drawTip(st, p.x < G.x0 ? null : x, v); return; }
      if (D.kind === "stroke") this.stroke(st, D, x, v, G);
      else if (D.kind === "bend") { if (D.moved || Math.abs(p.y - D.y0) > 3) { D.moved = true; this.bend(D.pts, D.i, x, G.v(p.y)); } tip = skAutoEval(D.pts, x); }
      else {
        const q = D.pts[D.i], prev = D.pts[D.i - 1], next = D.pts[D.i + 1];
        x = Math.min(next ? next[0] : G.len, Math.max(prev ? prev[0] : 0, snapX(x, e)));
        if (q[0] !== x || q[1] !== v) { q[0] = x; q[1] = v; D.moved = true; }
      }
      if (D.moved) this.draw(st, D.pts);
      this.drawTip(st, x, tip);
    });
    const end = () => {
      const D = this.drag;
      if (!D || D.st !== st) return;
      this.drag = null;
      if (D.moved) this.commit(st, D.kind === "stroke" ? skAutoSimplify(D.pts, 1) : D.pts);
    };
    el.addEventListener("pointerup", end);
    el.addEventListener("pointercancel", end);
    el.addEventListener("pointerleave", () => { if (!this.drag) this.drawTip(st, null); });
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
      p[0] = Math.min(next ? next[0] : len, Math.max(prev ? prev[0] : 0, p[0] + d[0] * (e.shiftKey ? 0.05 : 0.25)));
      p[1] = this.snapV(l, p[1] + d[1] * dv);
      this.commit(st, pts);
    });
  }
}
