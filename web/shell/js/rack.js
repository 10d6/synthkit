// The rack (API.md §9): the sound, under a tab that joins the sound's page
// below it. (The sound menu, Save, More and undo are in the page's header,
// app.js.)
//
// A single voice (SoundBar.mode "single", and every synth without multis):
// no tab: the page's first row has the voice's name (with a pencil to rename
// it), a meter, mute, volume, pan, tune, transpose and scale, and the synth's
// panels are under it.
//
// A multi: the tab has the multi's name, a meter, its master volume, pan and
// tune, and buttons for Layers and splits (multi.js) and FX (the Room,
// bus.js), which open as popovers under the tab and can be pinned open. The
// page has a tab per voice down the left (name, mute, solo, volume, pan,
// tune, send, meter) with Add voice under them; the selected voice's page is
// its strip (preset picker, transpose, scale, Duplicate, own effects, ×) and the panels,
// which edit the selected part (model.selectPart).

// The strip's settings: the patch's own parameters (API.md §3), so a voice
// keeps them when it's saved, loaded or added from a preset.
const SK_STRIP = { volume: "master", pan: "sk.pan", transpose: "sk.transpose", scale: "sk.scale", key: "sk.scaleKey", interval: "sk.interval", counter: "sk.counter", tune: "sk.a4" };
// What a voice in a multi keeps when its picker swaps it for another preset
// (API.md §5b): its place in the mix and its part in the music. `master` is
// kept apart (skKeepOnSwap): as the voice's change from its preset's level.
const SK_KEEP_ON_SWAP = ["sk.pan", "sk.a4", "sk.transpose", "sk.scale", "sk.scaleKey", "sk.interval", "sk.counter",
  "sk.echo", "sk.echoRepeats", "sk.echoDecay", "sk.echoDry", "sk.echoClimb"];

// `patch` (a copy of the preset going in) with voice `old`'s settings kept
// (SK_KEEP_ON_SWAP). Patches leave out values at their defaults, so a setting
// the old voice leaves out is left out of the new one too. The volume keeps
// the voice's change from the level of the preset it came from (`oldPreset`,
// null if unknown: then the volume itself is kept), so a quiet preset going
// in stays as much quieter as it was made, within `master`'s range.
function skKeepOnSwap(patch, old, oldPreset, masterInfo) {
  const from = (old && old.params) || {};
  const to = (patch.params = { ...(patch.params || {}) });
  for (const id of SK_KEEP_ON_SWAP) {
    if (id in from) to[id] = from[id]; else delete to[id];
  }
  const def = masterInfo ? masterInfo.def : 0;
  const lo = masterInfo ? masterInfo.min : -60, hi = masterInfo ? masterInfo.max : 6;
  const lvl = (p) => { const v = p && p.params ? Number(p.params.master) : NaN; return Number.isFinite(v) ? v : def; };
  let v = lvl(old);
  if (oldPreset && v > lo) v = Math.min(hi, Math.max(lo, lvl(patch) + (v - lvl(oldPreset))));
  if (Math.abs(v - def) < 1e-9) delete to.master; else to.master = v;
  return patch;
}
// Whether two patches differ in what a swap keeps (with `master`); a value
// left out is the parameter's default (`params`: the model's parameter list).
function skStripDiffers(a, b, params) {
  const pa = (a && a.params) || {}, pb = (b && b.params) || {};
  for (const id of ["master", ...SK_KEEP_ON_SWAP]) {
    const info = params.find((q) => q.id === id);
    if (!info) continue;
    const va = Number(id in pa ? pa[id] : info.def), vb = Number(id in pb ? pb[id] : info.def);
    if (Math.abs(va - vb) > 1e-6 * Math.max(1, Math.abs(va), Math.abs(vb))) return true;
  }
  return false;
}
// The patch without what a swap keeps (with `master`).
function skSoundOf(patch) {
  const params = { ...((patch && patch.params) || {}) };
  for (const id of ["master", ...SK_KEEP_ON_SWAP]) delete params[id];
  return { ...patch, params };
}
const SK_MAX_ZONES = 64;   // kMaxZones (API.md §5b)
const SK_KEY_NAMES = ["C", "C♯", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"];

// The multi's key (API.md §5b), from its layout: { scale (index, 0 none), key }.
function skMultiKey(model) {
  const m = model.layout().master || {}, names = model.info.scales || [];
  const scale = typeof m.scale === "string" ? Math.max(0, names.indexOf(m.scale)) : 0;
  return { scale, key: scale ? ((Math.round(m.key || 0) % 12) + 12) % 12 : 0 };
}
const skKeyName = (model, k) => (k.scale ? `${SK_KEY_NAMES[k.key]} ${(model.info.scales || [])[k.scale] || ""}` : "");

// An interval in steps of a scale (`notes`, semitones above its key; none or
// twelve is Chromatic, where a step is a semitone), named as a musician would:
// "3rd above", "5th below", "maj 3rd above", "2 steps above".
function skIntervalName(steps, notes) {
  if (!steps) return "unison";
  const dir = steps > 0 ? " above" : " below", n = Math.abs(steps);
  const octs = (o) => (o === 1 ? "octave" : `${o} octaves`);
  if (!notes || notes.length === 12 || !notes.length) {
    const st = ["", "min 2nd", "maj 2nd", "min 3rd", "maj 3rd", "4th", "tritone", "5th", "min 6th", "maj 6th", "min 7th", "maj 7th"];
    const o = Math.floor(n / 12), rem = n % 12;
    return (rem ? st[rem] + (o ? ` + ${octs(o)}` : "") : octs(o)) + dir;
  }
  if (notes.length === 7) {
    if (n % 7 === 0) return octs(n / 7) + dir;
    const d = n + 1, sfx = d % 10 === 2 && d !== 12 ? "nd" : d % 10 === 3 && d !== 13 ? "rd" : "th";
    return d + sfx + dir;
  }
  if (n % notes.length === 0) return octs(n / notes.length) + dir;
  return `${n} ${n === 1 ? "step" : "steps"}${dir}`;
}

// The multi's master (API.md §5b): level, balance and tuning, kept in the layout.
const SK_MASTER_OFF = -60;   // the level knob's bottom is off
function skMasterModel(model) {
  const specs = [
    { id: "level", name: "Volume", type: "float", min: SK_MASTER_OFF, max: 12, def: 0,
      format: (v) => (v <= SK_MASTER_OFF ? "Off" : `${v > 0 ? "+" : v < 0 ? "\u2212" : ""}${Math.abs(v).toFixed(1)} dB`), info: "The whole multi's level." },
    { id: "pan", name: "Pan", type: "float", min: -1, max: 1, def: 0,
      format: (v) => { const n = Math.round(v * 100); return n === 0 ? "C" : `${n < 0 ? "L" : "R"}${Math.abs(n)}`; }, info: "The whole multi's balance." },
    { id: "tune", name: "Tune", type: "float", min: -100, max: 100, def: 0,
      format: (v) => { const c = Math.round(v); return `${c > 0 ? "+" : c < 0 ? "\u2212" : ""}${Math.abs(c)} ct`; }, info: "Tunes every voice, on top of its own Tune, in cents." },
  ];
  const read = (l) => {
    const m = (l && l.master) || {};
    const lv = typeof m.level === "number" ? m.level : 0;
    return { level: Math.max(SK_MASTER_OFF, lv), pan: m.pan || 0, tune: m.tune || 0 };
  };
  const write = (l, id, v) => {
    const m = { ...(l.master || {}) };
    if (id === "level") m.level = v <= SK_MASTER_OFF ? -120 : v;
    else m[id] = v;
    for (const k of Object.keys(m)) if (!m[k]) delete m[k];
    if (Object.keys(m).length) l.master = m; else delete l.master;
  };
  return skLayoutModel(model, specs, read, write);
}

// A small level meter (API.md §9): a bar that rises with the level and a light
// that turns red when the sound clips, held for a moment so it can be seen.
function skMeter(label) {
  const fill = h("span", { class: "meter-fill" });
  const clipEl = h("span", { class: "meter-clip" });
  const root = h("span", { class: "meter", role: "img", "aria-label": label + ": silent" }, clipEl, h("span", { class: "meter-bar" }, fill));
  let clipUntil = 0, state = "";
  return {
    root,
    set(peak, clip) {
      const db = peak > 0 ? 20 * Math.log10(peak) : -100;
      const n = Math.max(0, Math.min(1, (db + 48) / 48));
      fill.style.height = (n * 100).toFixed(1) + "%";
      const now = performance.now();
      if (clip || peak >= 1) clipUntil = now + 1500;
      const clipping = now < clipUntil;
      root.classList.toggle("is-clip", clipping);
      root.classList.toggle("is-on", n > 0);
      const s = clipping ? "clipping" : n > 0 ? "playing" : "silent";
      if (s !== state) { state = s; root.setAttribute("aria-label", `${label}: ${s}`); root.title = s[0].toUpperCase() + s.slice(1); }
    },
  };
}

// A name with a pencil: click the pencil (or the name, with the keyboard) to
// rename in place; Enter or ✓ keeps it, Escape or ✗ doesn't.
function skNameEdit({ get, set, label, cls = "" }) {
  const nameEl = h("span", { class: "name-text" });
  const input = h("input", { type: "text", class: "name-input", "aria-label": label, hidden: true });
  const btn = (d, title, fn, extra = "") => h("button", { type: "button", class: "btn btn-quiet btn-icon name-btn " + extra, title, "aria-label": title, onclick: fn }, skIcon(d, { size: 13 }));
  const edit = btn(SK_ICON.pencil, label, () => start(), "name-edit");
  const ok = btn(SK_ICON.ok, "Keep this name", () => finish(true), "name-ok");
  const cancel = btn(SK_ICON.close, "Cancel renaming", () => finish(false), "name-cancel");
  ok.hidden = cancel.hidden = true;
  for (const b of [ok, cancel]) b.addEventListener("pointerdown", (e) => e.preventDefault());
  input.addEventListener("keydown", (e) => {
    e.stopPropagation();
    if (e.key === "Enter") finish(true);
    if (e.key === "Escape") finish(false);
  });
  input.addEventListener("blur", () => { if (!input.hidden) finish(true); });
  const root = h("span", { class: "name-edit-box " + cls }, nameEl, input, edit, ok, cancel);
  function start() {
    input.value = get();
    nameEl.hidden = edit.hidden = true;
    input.hidden = ok.hidden = cancel.hidden = false;
    input.focus();
    input.select();
  }
  function finish(commit) {
    if (input.hidden) return;
    const name = input.value.trim();
    input.hidden = ok.hidden = cancel.hidden = true;
    nameEl.hidden = edit.hidden = false;
    if (commit && name && name !== get()) set(name);
    show();
    edit.focus();
  }
  function show() { const n = get(); nameEl.textContent = n; nameEl.title = n; }
  show();
  return { root, show, start, nameEl };
}

// One part's parameters as a model, for the kit's controls (controls.js): a
// voice strip edits its own part whether or not that part is selected. Pan
// reads L/C/R and Tune (A4 in Hz) reads in cents from 440.
function skPartModel(model, part) {
  const cents = (hz) => 1200 * Math.log2(hz / 440);
  const pm = Object.create(model);
  Object.assign(pm, {
    get: (id) => model.getIn(part, id),
    set: (id, v, source) => model.setIn(part, id, v, source),
    norm: (id) => model.toNorm(id, model.getIn(part, id)),
    setNorm: (id, n, source) => model.setIn(part, id, model.fromNorm(id, Math.min(1, Math.max(0, n))), source),
    reset: (id) => model.setIn(part, id, model.param(id).def, "ui"),
    on: (id, fn) => model.onIn(part, id, fn),
    gesture: (id, on) => model.gestureIn(part, id, on),
    format: (id, v) => {
      const p = model.param(id);
      if (v === undefined) v = model.getIn(part, id);
      if (p && p.id === SK_STRIP.tune) { const c = Math.round(cents(v)); return `${c > 0 ? "+" : c < 0 ? "−" : ""}${Math.abs(c)} ct`; }
      if (p && p.id === SK_STRIP.pan) { const n = Math.round(v * 100); return n === 0 ? "C" : `${n < 0 ? "L" : "R"}${Math.abs(n)}`; }
      return model.format(id, v);
    },
    parse: (id, text) => {
      const p = model.param(id);
      const t = String(text).trim().replace("−", "-");
      if (p && p.id === SK_STRIP.tune) { const c = parseFloat(t); return Number.isFinite(c) ? 440 * Math.pow(2, c / 1200) : null; }
      if (p && p.id === SK_STRIP.pan) {
        const u = t.toUpperCase();
        if (u === "C" || u === "0") return 0;
        const n = parseFloat(u.replace(/^[LR]/, ""));
        if (!Number.isFinite(n)) return null;
        return Math.max(-1, Math.min(1, (u.startsWith("L") ? -n : n) / 100));
      }
      return model.parse(id, text);
    },
  });
  return pm;
}

// A knob for the tabs and strips: smaller, and Tune's arc starts from 440 Hz.
class StripKnob extends Knob {
  build() {
    super.build();
    if (this.opts.origin !== undefined) this.origin = this.model.toNorm(this.p.index, this.opts.origin);
  }
}

// Fills a <select> with the presets, grouped by category (yours marked);
// option values are indexes into `entries`.
function skFillPresetSelect(select, pr, entries, first) {
  select.textContent = "";
  if (first) select.append(first);
  const groups = new Map();
  const group = (label) => { if (!groups.has(label)) groups.set(label, h("optgroup", { label })); return groups.get(label); };
  entries.forEach((e, i) => {
    const cat = pr.hasCategories() ? pr.catLabel(e.category) : "Presets";
    group(cat + (e.kind === "user" ? " · yours" : "")).append(h("option", { value: String(i), text: e.name }));
  });
  for (const g of groups.values()) select.append(g);
}

class Rack {
  // panels: the synth's panels (Panels.build), shown on the sound's page; none
  // for a synth's own page, whose controls follow sk.part instead.
  constructor(app, panels = null) {
    this.app = app;
    this.model = app.model;
    this.panels = panels;
    this.multi = this.model.multi;
    this.sound = app.sound;          // the SoundBar (multi synths)
    this.lastAdded = -1;             // the voice Add voice added last (-1: none since the sound loaded)
    this.tabs = [];
    this.unsubs = [];
    this.floating = null;            // the popover open under the multi tab: "layers" | "fx" | null
    // Voices as they're kept somewhere (a patch's JSON): loaded or saved with
    // the multi, loaded from a preset, or saved as a new voice. Replacing a
    // voice that's one of these loses nothing, so it doesn't ask.
    this.kept = new Set();
    if (this.multi) {
      this.layers = new LayersPanel(app, { popover: true });
      this.room = new RoomPanel(app, { popover: true });
      this.eq = new MultiEqPanel(app);
      this.addVoice = new AddVoice(this);
      // Linked controls (links.js): the bar under the multi's tab.
      this.linkBar = app.links ? new LinkBar(this) : null;
      this.pops = {
        layers: this.popover("layers", "Layers and splits", this.layers.root,
          "Which keys and velocities play which voice. Overlapping zones layer; side by side they split the keyboard. Set up… arranges every voice at once."),
        fx: this.popover("fx", "FX", this.fxBody(),
          "The multi's own effects: the Room every voice plays into, and an EQ on everything you hear. Bypass FX takes both out while you listen."),
      };
    }

    // The sound's tab.
    this.tabSlot = h("div", { class: "sound-tab" });
    this.head = h("div", { class: "sound-head" }, this.tabSlot);
    this.dock = h("div", { class: "sound-dock" });
    this.popSlot = h("div", { class: "sound-pop-slot" });
    this.nav = h("nav", { class: "voice-tabs", "aria-label": "Voices" });
    this.navList = h("div", { class: "voice-tab-list", role: "tablist", "aria-orientation": "vertical" });
    this.nav.append(this.navList, this.addVoice ? this.addVoice.root : null);
    this.page = h("div", { class: "voice-page", role: "tabpanel" });
    this.row = h("div", { class: "multi-row" }, this.nav, this.page);
    this.body = h("div", { class: "sound-body" });
    this.root = h("div", { class: "rack" }, this.head, this.body);

    if (this.sound) this.sound.onMode(() => this.build());
    this.model.onLayout(() => this.layoutChanged());
    this.model.onPart(() => { if (!this.busy) this.showPart(); });
    this.model.onName((p) => { const t = this.tabs[p]; if (t) t.showName(); if (this.singleTab) this.singleTab.showName(); if (this.strip) this.strip.showPick(); });
    app.presets.listeners.add(() => { if (this.strip) this.strip.showPick(); });
    skStore.on(`synthkit:${this.model.info.synth.id}:presets`, () => { if (this.strip) this.strip.showPick(); });
    // Floating popovers close on a click elsewhere (not on their buttons), and on Escape.
    document.addEventListener("pointerdown", (e) => {
      if (!this.floating) return;
      const pop = this.pops[this.floating];
      if (pop.root.contains(e.target) || e.target.closest(".pop-toggle") || e.target.closest(".menu, .sk-dialog-back, .info-pop")) return;
      this.setFloating(null);
    }, true);
    document.addEventListener("keydown", (e) => { if (e.key === "Escape" && this.floating) this.setFloating(null); });
    this.build();
  }

  get parts() { return this.multi ? this.model.layout().parts.length : 1; }
  isMulti() { return !!(this.sound && !this.sound.isSingle); }

  // ---- building ----------------------------------------------------------------------

  build() {
    if (this.app.links) this.app.links.queue();   // the covers on linked controls: only in a multi
    for (const u of this.unsubs) u();
    this.unsubs = [];
    for (const t of this.tabs) t.destroy();
    this.tabs = [];
    if (this.singleTab) { this.singleTab.destroy(); this.singleTab = null; }
    if (this.multiTab) { this.multiTab.destroy(); this.multiTab = null; }
    if (this.strip) { this.strip.destroy(); this.strip = null; }
    this.tabSlot.textContent = "";
    this.body.textContent = "";
    const multi = this.isMulti();
    this.wasMulti = multi;
    this.root.classList.toggle("is-multi", multi);
    this.root.classList.toggle("is-single", !multi);
    if (!multi) {
      this.floating = null;
      if (this.multi && this.model.part !== 0) { this.busy = true; this.model.selectPart(0); this.busy = false; }
      // A single voice has no tab: its controls are the page's first row,
      // as wide as the panels under them.
      this.singleTab = new SingleTab(this);
      this.body.append(h("div", { class: "single-head" }, this.singleTab.root));
      if (this.panels) this.body.append(this.panels);
      return;
    }
    this.multiTab = new MultiTab(this);
    this.tabSlot.append(this.multiTab.root);
    this.navList.textContent = "";
    for (let p = 0; p < this.parts; p++) {
      const t = new VoiceTab(this, p);
      this.tabs.push(t);
      this.navList.append(t.root);
    }
    if (this.linkBar) this.body.append(this.linkBar.root);
    this.body.append(this.dock, this.popSlot, this.row);
    this.addVoice.refresh();
    this.showPops();
    this.showPart();
  }

  layoutChanged() {
    if (this.busy) return;   // adding or removing a voice: it builds when it's done
    if (this.isMulti() !== this.wasMulti || (this.isMulti() && this.tabs.length !== this.parts)) { this.build(); return; }
    for (const t of this.tabs) t.showFlags();
    if (this.multiTab) this.multiTab.show();
    if (this.singleTab) this.singleTab.showFlags();
    this.showPops();
  }

  // A whole new sound (the sound menu, an import, the session): the defaults.
  soundLoaded() {
    this.lastAdded = -1;
    this.keepClean();
    if (this.layers) this.layers.sel = -1;   // its default again (layers.defaultZone)
    this.floating = null;
    this.build();
  }

  // The selected voice: its tab lit, its strip and the panels on its page.
  showPart() {
    if (!this.isMulti()) return;
    const p = Math.min(this.model.part, this.parts - 1);
    this.tabs.forEach((t, i) => t.setSelected(i === p));
    if (!this.strip || this.strip.part !== p) {
      if (this.strip) this.strip.destroy();
      this.strip = new VoiceStrip(this, p);
      this.page.textContent = "";
      this.page.append(this.strip.root);
      if (this.panels) this.page.append(this.panels);
    }
    this.page.style.setProperty("--part", skPartColor(p));
    this.page.setAttribute("aria-label", `Voice ${p + 1}: ${this.model.nameOf(p) || "Init"}`);
  }

  // Selects voice p (its page shows).
  select(p) {
    if (p < 0 || p >= this.parts) return;
    if (p !== this.model.part) this.model.selectPart(p);
    else this.showPart();
  }

  // ---- popovers (Layers and splits, FX) ------------------------------------------------

  popover(id, title, content, info) {
    const pinBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon pop-pin", onclick: () => this.setPinned(id, !this.pinned(id)) }, skIcon(SK_ICON.pin));
    const closeBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon pop-close", title: "Close", "aria-label": `Close ${title}`, onclick: () => this.closePop(id) }, skIcon(SK_ICON.close));
    const head = h("div", { class: "pop-head" },
      h("h2", { class: "pop-title" }, h("span", { text: title }), skInfoButton(info, title)),
      h("span", { class: "pop-spacer" }), pinBtn, closeBtn);
    const root = h("section", { class: "sound-pop pop-" + id, "aria-label": title }, head, content);
    return { root, pinBtn };
  }
  // The FX popover: the Room, then the EQ (on the whole multi, after the Room).
  fxBody() {
    const sub = (title, info, content, cls, extra) => h("section", { class: "fx-sub " + cls, "aria-label": title },
      h("h3", { class: "fx-sub-title" }, h("span", { text: title }), skInfoButton(info, title), extra || null), content);
    return h("div", { class: "fx-body" },
      sub("Room", "A room every voice plays into, instead of a reverb per voice: one space, one cost. Each voice's Send (on its tab) sets how much goes in; a voice set to Own effects skips the room.", this.room.root, "fx-room"),
      sub("EQ", "Shapes everything the multi plays, every voice and the Room together, before its Volume. Drag a point on the curve (across is frequency, up and down is gain), scroll on it for its width (Q) or a cut's slope, and double-click it to put it back.", this.eq.root, "fx-eq-sub", this.eq.on.root));
  }
  pinned(id) { const ui = this.model.layout().ui || {}; return !!ui[id === "layers" ? "layersPinned" : "fxPinned"]; }
  // Pinned or not is saved with the multi (its "ui"; not an undo step, and not a change to the sound).
  setPinned(id, on) {
    const l = this.model.layout();
    l.ui = { ...(l.ui || {}), [id === "layers" ? "layersPinned" : "fxPinned"]: !!on };
    if (!on) this.floating = id;           // unpinned: it stays open, floating, until a click elsewhere
    else if (this.floating === id) this.floating = null;
    this.model.setLayout(l, { record: false });
    this.showPops();
  }
  setFloating(id) { this.floating = id; this.showPops(); }
  // The Layers / FX buttons: open it floating, or close it (pinned or not).
  togglePop(id) {
    if (this.pinned(id)) { this.setPinned(id, false); this.floating = null; this.showPops(); return; }
    this.setFloating(this.floating === id ? null : id);
  }
  closePop(id) {
    if (this.pinned(id)) { this.setPinned(id, false); }
    this.floating = null;
    this.showPops();
  }
  showPops() {
    if (!this.pops || !this.isMulti()) return;
    for (const id of ["layers", "fx"]) {
      const pop = this.pops[id], pin = this.pinned(id);
      const open = pin || this.floating === id;
      if (pin && this.floating === id) this.floating = null;
      pop.root.classList.toggle("is-pinned", pin);
      pop.root.hidden = !open;
      const t = pin ? `Unpin ${id === "fx" ? "FX" : "Layers and splits"} (closes when you click elsewhere)` : "Pin open";
      pop.pinBtn.title = t;
      pop.pinBtn.setAttribute("aria-label", t);
      pop.pinBtn.setAttribute("aria-pressed", String(pin));
      pop.pinBtn.classList.toggle("is-on", pin);
      const where = pin ? this.dock : this.popSlot;
      if (pop.root.parentNode !== where) where.append(pop.root);
      if (this.multiTab) this.multiTab.showPop(id, open);
    }
    this.dock.hidden = !this.dock.querySelector(".sound-pop:not([hidden])");
  }

  // ---- meters ----------------------------------------------------------------------------

  meter(mtr) {
    const clip = !!mtr.clip || mtr.limiterDb > 0.5;
    if (this.singleTab) this.singleTab.meter.set(mtr.peak, clip);
    if (this.multiTab) this.multiTab.meter.set(mtr.peak, clip);
    const parts = mtr.parts || [];
    this.tabs.forEach((t, p) => t.meter.set(parts[p] || 0, false));
  }

  // ---- which voices are kept as they are ---------------------------------------------

  // A voice's sound, leaving out what a swap keeps (SK_KEEP_ON_SWAP, the
  // volume): changes to those aren't lost by replacing it, so no need to ask.
  sigOf(p, ms = this.model.multiSave()) { const pt = (ms.parts || [])[p]; return pt && pt.patch ? JSON.stringify(skSoundOf(pt.patch)) : ""; }
  keep(p) { const s = this.sigOf(p); if (s) this.kept.add(s); }
  // Every voice as it is now (the multi, or the one preset, was just saved).
  keepAll() { const ms = this.model.multiSave(); (ms.parts || []).forEach((_, p) => this.kept.add(this.sigOf(p, ms))); }
  // The voices not changed since the sound loaded (a session can bring back
  // one with unsaved changes: that one isn't kept).
  keepClean() {
    if (!this.multi) return;
    const ms = this.model.multiSave();
    (ms.parts || []).forEach((_, p) => { if (!this.model.dirtyParts[p]) this.kept.add(this.sigOf(p, ms)); });
  }
  isKept(p) { return this.kept.has(this.sigOf(p)); }

  // Before voice p is replaced: if it has changes kept nowhere, ask first:
  // Save as new voice, Don't save or Cancel. True to go ahead.
  async confirmReplace(p) {
    if (this.isKept(p) || !skPrefs.get().warnUnsaved) return true;
    const again = h("input", { type: "checkbox", class: "sk-dont-ask" });
    const choice = await skDialog({
      title: "Unsaved voice",
      message: `“${this.model.nameOf(p) || "This voice"}” has changes that aren't saved in this multi or as a preset. Save it as a new voice before replacing it?`,
      body: h("label", { class: "sk-check sk-check-small" }, again, h("span", { text: "Don't ask again" })),
      className: "sk-dialog-unsaved",
      buttons: [
        { label: "Cancel", value: "cancel" },
        { label: "Don't save", value: "discard" },
        { label: "Save as new voice", value: "save", primary: true },
      ],
    });
    if (choice === "cancel") return false;
    if (again.checked) skPrefs.set({ warnUnsaved: false });
    if (choice === "save") return await this.saveCopy(p);
    return true;
  }

  // The picker under a voice's name: voice p plays preset `entry` instead.
  // Its zones, mute, solo and send stay, and so do its volume, pan, tune,
  // transpose, scale and key, interval, counter and echo (skKeepOnSwap); the
  // rest of the sound is the preset's. One undo step; the open voice stays
  // open. The voice shows as changed if what it kept differs from the preset.
  async pickVoice(p, entry) {
    const m = this.model, n = this.parts;
    if (!this.multi || p < 0 || p >= n || !entry) return false;
    if (!(await this.confirmReplace(p))) return false;
    const fresh = JSON.parse(JSON.stringify(entry.patch || { synth: m.info.synth.id, name: entry.name, params: {} }));
    const pr = this.app.presets;
    const currents = { ...pr.currents, [pr.shownPart]: pr.current };
    const dirty = m.dirtyParts.slice(0, n);
    const was = m.part, edited = m.lastEdited;
    const ms = m.multiSave();
    const oldPreset = pr.find(currents[p]);
    const masterInfo = m.params.find((q) => q.id === "master");
    const patch = skKeepOnSwap(JSON.parse(JSON.stringify(fresh)), ms.parts[p] && ms.parts[p].patch,
      oldPreset && oldPreset.patch, masterInfo);
    const kept = skStripDiffers(patch, fresh, m.params);
    ms.parts[p] = { ...ms.parts[p], patch };
    this.busy = true;
    const res = m.loadMulti(ms, { label: `replacing voice ${p + 1} with “${entry.name}”` });
    this.busy = false;
    if (!res.ok) { this.app.toast(`Couldn't load "${entry.name}": ${res.error}`, "error"); return false; }
    for (const w of res.warnings || []) this.app.toast(`${entry.name}: ${w}`, "warn");
    dirty[p] = kept;
    m.dirtyParts = dirty;
    m.lastEdited = edited === p ? -1 : edited;
    this.keep(p);
    pr.currents = { ...currents, [p]: pr.ref(entry) };
    this.busy = true;
    if (m.part !== was) m.selectPart(was, { quiet: true });
    this.busy = false;
    pr.shownPart = m.part;
    pr.current = pr.currents[m.part] || pr.currentFor(m.savePatch());
    pr.refresh();
    pr.saveSession();
    if (this.app.sound) this.app.sound.refresh();
    return true;
  }

  // ---- adding and removing voices ----------------------------------------------------------

  // Adds a voice playing `patch` (from preset entry `entry`), layered over its
  // keys (its default zone: the preset's "zone", the synth's "defaultZone", or
  // the whole keyboard), as voice 1: the newest voice is at the top, and the others
  // move down a place (in a plugin, host automation stays with the place, as
  // when a voice is removed). The new voice is selected. One undo step.
  addPatch(patch, entry) {
    const m = this.model, n = this.parts;
    if (!this.multi || n >= m.maxParts) return false;
    const pr = this.app.presets;
    const currents = { ...pr.currents, [pr.shownPart]: pr.current };
    const dirty = m.dirtyParts.slice(0, n);
    const edited = m.lastEdited;
    const ms = m.multiSave();
    ms.parts.unshift({ patch });
    ms.zones = [skDefaultZone(m.info, patch, 0), ...(ms.zones || []).map((z) => ({ ...z, part: z.part + 1 }))];
    this.busy = true;
    const res = m.loadMulti(ms, { label: `adding “${patch.name || "a voice"}”` });
    this.busy = false;
    if (!res.ok) { this.app.toast(`Couldn't add the voice: ${res.error}`, "error"); return false; }
    for (const w of res.warnings || []) this.app.toast(w, "warn");
    m.dirtyParts = [false, ...dirty];
    m.lastEdited = edited >= 0 ? edited + 1 : -1;
    this.lastAdded = 0;
    this.keep(0);
    const shifted = { 0: entry ? pr.ref(entry) : pr.currentFor(patch) };
    for (let p = 0; p < n; p++) if (currents[p]) shifted[p + 1] = currents[p];
    pr.currents = shifted;
    this.busy = true;
    m.selectPart(0, { quiet: true });
    this.busy = false;
    pr.shownPart = m.part;
    pr.current = pr.currents[m.part] || pr.currentFor(m.savePatch());
    if (this.layers) { this.layers.sel = -1; this.layers.renderZones(); }
    this.build();
    pr.refresh();
    pr.saveSession();
    if (this.app.sound) this.app.sound.refresh();
    this.app.toast(`Added “${patch.name || "voice"}” at the top`);
    return true;
  }

  // Duplicate (the voice strip): voice p, as it is now, again as voice p+1,
  // selected. The copy has the patch with any unsaved edits, the voice's send,
  // own FX, mute and Linked opt-outs (not solo), a copy of each of its zones,
  // and its name, preset and changed mark. The voices after it move down a
  // place (in a plugin, host automation stays with the place). One undo step.
  duplicatePart(p) {
    const m = this.model, n = this.parts;
    if (!this.multi || p < 0 || p >= n || n >= m.maxParts) return false;
    const ms = m.multiSave();
    const zones = ms.zones || [];
    const own = zones.filter((z) => z.part === p);
    if (zones.length + own.length > SK_MAX_ZONES) {
      this.app.toast(`There's no room for a copy of its ${own.length} zones (${SK_MAX_ZONES} is the most a multi can have).`, "error");
      return false;
    }
    const name = m.nameOf(p) || `voice ${p + 1}`;
    const copy = JSON.parse(JSON.stringify(ms.parts[p]));
    delete copy.solo;
    ms.parts.splice(p + 1, 0, copy);
    const up = (k) => (k > p ? k + 1 : k);
    ms.zones = zones.flatMap((z) => (z.part === p ? [z, { ...z, part: p + 1 }] : [{ ...z, part: up(z.part) }]));
    const pr = this.app.presets;
    const currents = { ...pr.currents, [pr.shownPart]: pr.current };
    const dirty = m.dirtyParts.slice(0, n);
    const edited = m.lastEdited;
    this.busy = true;
    const res = m.loadMulti(ms, { label: `duplicating “${name}”` });
    this.busy = false;
    if (!res.ok) { this.app.toast(`Couldn't duplicate the voice: ${res.error}`, "error"); return false; }
    for (const w of res.warnings || []) this.app.toast(w, "warn");
    dirty.splice(p + 1, 0, !!dirty[p]);
    m.dirtyParts = dirty;
    m.lastEdited = edited >= 0 ? up(edited) : -1;
    this.lastAdded = p + 1;
    const shifted = {};
    for (let k = 0; k < n; k++) if (currents[k]) shifted[up(k)] = currents[k];
    if (currents[p]) shifted[p + 1] = { ...currents[p] };
    pr.currents = shifted;
    this.busy = true;
    m.selectPart(p + 1, { quiet: true });
    this.busy = false;
    pr.shownPart = m.part;
    pr.current = pr.currents[m.part] || pr.currentFor(m.savePatch());
    if (this.layers) { this.layers.sel = -1; this.layers.renderZones(); }
    this.build();
    pr.refresh();
    pr.saveSession();
    if (this.app.sound) this.app.sound.refresh();
    this.app.toast(`Duplicated “${name}” as voice ${p + 2}`);
    return true;
  }

  // Removes voice i; the ones after it move down a place (in a plugin, host
  // automation stays with the place, not the sound). One undo step.
  removePart(i) {
    const m = this.model, n = this.parts, was = m.part;
    if (i < 0 || i >= n || n <= 1) return;
    const name = m.nameOf(i);
    const ms = m.multiSave();
    ms.parts.splice(i, 1);
    ms.zones = (ms.zones || []).filter((z) => z.part !== i).map((z) => (z.part > i ? { ...z, part: z.part - 1 } : z));
    const pr = this.app.presets;
    const currents = { ...pr.currents, [pr.shownPart]: pr.current };
    const dirty = m.dirtyParts.slice(0, n);
    const edited = m.lastEdited, added = this.lastAdded;
    const shift = (k) => (k === i ? -1 : k > i ? k - 1 : k);
    this.busy = true;
    const res = m.loadMulti(ms, { label: `removing “${name || "voice " + (i + 1)}”` });
    this.busy = false;
    if (!res.ok) { this.app.toast(`Couldn't remove the voice: ${res.error}`, "error"); return; }
    // Each voice keeps its preset name and "changed" mark.
    dirty.splice(i, 1);
    m.dirtyParts = dirty;
    m.lastEdited = shift(edited);
    this.lastAdded = shift(added);
    if (this.layers) { this.layers.sel = -1; this.layers.renderZones(); }
    const shifted = {};
    for (let p = 0; p < n; p++) if (p !== i && currents[p]) shifted[p > i ? p - 1 : p] = currents[p];
    pr.currents = shifted;
    const keep = was > i ? was - 1 : Math.min(was, n - 2);
    this.busy = true;
    m.selectPart(keep, { quiet: true });
    this.busy = false;
    pr.shownPart = m.part;
    pr.current = shifted[m.part] || pr.currentFor(m.savePatch());
    pr.refresh();
    pr.saveSession();
    this.build();
  }

  // Own effects (API.md §5b): voice p skips the shared room.
  setOwnFx(p) {
    const l = this.model.layout();
    if (!l.parts[p]) return;
    if (l.parts[p].fx === "own") delete l.parts[p].fx; else l.parts[p].fx = "own";
    this.model.setLayout(l);
  }

  setFlag(p, flag) {
    const l = this.model.layout();
    if (!l.parts[p]) return;
    l.parts[p][flag] = !l.parts[p][flag];
    if (!l.parts[p][flag]) delete l.parts[p][flag];
    this.model.setLayout(l);
  }

  // Save as new voice: a copy of voice p's patch, as it is now, becomes one of
  // your presets under a name not taken yet (a taken one gets a number). The
  // voice stays the multi's own: it isn't linked to the copy and keeps its name.
  async saveCopy(p) {
    const m = this.model, pr = this.app.presets;
    const patch = (m.multiSave().parts[p] || {}).patch;
    if (!patch) return;
    const cats = pr.categories().filter((c) => c !== "");
    const cat = h("select", { class: "sk-field", "aria-label": "Category" },
      h("option", { value: "", text: "None" }), ...cats.map((c) => h("option", { value: c, text: c })));
    cat.value = cats.includes(patch.category) ? patch.category : "";
    const name = await this.app.askName({
      title: "Save as new voice",
      label: "Name",
      initial: m.nameOf(p) || "Voice",
      taken: (n) => pr.nameTaken(n),
      extra: h("label", { class: "sk-field-row" }, h("span", { text: "Category" }), cat),
      ok: "Save copy",
    });
    if (name === null) return false;
    const copy = { ...JSON.parse(JSON.stringify(patch)), name };
    if (cat.value) copy.category = cat.value; else delete copy.category;
    if (!pr.storeCopy(copy)) return false;
    this.keep(p);   // its changes are kept now (as the copy)
    if (this.addVoice) this.addVoice.refresh();
    if (this.strip) this.strip.showPick();
    if (this.app.sound) this.app.sound.refresh();
    this.app.toast(`Saved a copy as “${name}” in your presets`);
    return true;
  }

  // A voice renamed from its strip: its patch's name. It's no longer the
  // preset it was loaded from, so the preset bar shows it as unsaved.
  rename(p, name) {
    const m = this.model, pr = this.app.presets;
    m.setNameIn(p, name);
    if (p === pr.shownPart) pr.current = { kind: "session", name };
    else pr.currents = { ...pr.currents, [p]: { kind: "session", name } };
    pr.refresh();
    pr.saveSession();
    if (this.app.sound) this.app.sound.refresh();
  }
}

// Controls for one part that don't select it: no MIDI learn or Modulate…
// menu (those act on the selected part's panels), and no greying out.
function skPartApp(app, part) {
  const pm = skPartModel(app.model, part);
  const papp = Object.create(app);
  papp.model = pm;
  papp.enable = null;
  papp.links = null;
  papp.paramMenu = () => {};
  return { papp, pm };
}

// Transpose (a number with − and +), Scale with its key, and Interval (steps
// along the voice's scale, else the multi's key) for one part. `inMulti`: the
// voice is in a multi, whose key a Chromatic voice follows.
function skPlayFields(rack, part, unsubs, inMulti = false) {
  const m = rack.model, { pm } = skPartApp(rack.app, part);
  const tp = m.param(SK_STRIP.transpose), sp = m.param(SK_STRIP.scale), kp = m.param(SK_STRIP.key), ip = m.param(SK_STRIP.interval);
  const out = { root: h("div", { class: "play-fields" }) };
  if (tp) {
    const input = h("input", { type: "number", class: "voice-num", min: tp.min, max: tp.max, step: 1, "aria-label": `Transpose, semitones`, title: "Transpose, in semitones" });
    input.addEventListener("keydown", (e) => e.stopPropagation());
    const setT = (v) => { pm.set(tp.index, Math.max(tp.min, Math.min(tp.max, Math.round(v))), "ui"); show(); };
    input.addEventListener("change", () => setT(Number(input.value) || 0));
    const step = (d, text, label) => h("button", { type: "button", class: "btn btn-quiet step-btn", "aria-label": label, title: label, onclick: () => setT(pm.get(SK_STRIP.transpose) + d) }, text);
    const show = () => { if (document.activeElement !== input) input.value = Math.round(pm.get(SK_STRIP.transpose)); };
    unsubs.push(m.onIn(part, tp.index, show));
    show();
    out.transpose = input;
    out.root.append(h("div", { class: "play-field", role: "group", "aria-label": "Transpose" }, h("span", { class: "play-label", text: "Transpose" }),
      h("span", { class: "stepper" }, step(-1, "−", "Transpose down a semitone"), input, step(1, "+", "Transpose up a semitone"))));
  }
  if (sp) {
    const scale = h("select", { class: "voice-sel voice-scale", "aria-label": "Scale", title: "Keep the keys in a scale: a key outside it plays the nearest scale note",
      onchange: () => pm.set(sp.index, Number(scale.value), "ui") }, ...(sp.choices || []).map((c, i) => h("option", { value: sp.min + i, text: c })));
    const key = kp ? h("select", { class: "voice-sel voice-key", "aria-label": "Key of the scale", title: "The scale's key",
      onchange: () => pm.set(kp.index, Number(key.value), "ui") }, ...(kp.choices || []).map((c, i) => h("option", { value: kp.min + i, text: c.replace("#", "♯").replace(/^([A-G])b$/, "$1♭") }))) : null;
    const show = () => {
      const v = Math.round(pm.get(SK_STRIP.scale));
      scale.value = String(v);
      // In a multi with a key, Chromatic means following it.
      const mk = inMulti ? skMultiKey(m) : { scale: 0 };
      scale.options[0].text = mk.scale ? `Multi · ${skKeyName(m, mk)}` : (sp.choices || [])[0] || "Chromatic";
      scale.title = v === 0 && mk.scale
        ? `Follows the multi's key, ${skKeyName(m, mk)}, for its Interval; the keys you play aren't changed. Pick a scale to give this voice its own (that also keeps its keys in it).`
        : "Keep the keys in a scale: a key outside it plays the nearest scale note";
      // Following the multi's key, whose note is in the scale's name: no key of its own to pick.
      if (key) { key.value = String(Math.round(pm.get(SK_STRIP.key))); key.disabled = v === 0; key.hidden = v === 0 && !!mk.scale; key.title = v === 0 ? "Chromatic needs no key" : "The scale's key"; }
    };
    unsubs.push(m.onIn(part, sp.index, show));
    if (kp) unsubs.push(m.onIn(part, kp.index, show));
    if (inMulti) unsubs.push(m.onLayout(show));
    show();
    out.scale = scale;
    out.key = key;
    out.root.append(h("div", { class: "play-field", role: "group", "aria-label": "Scale" }, h("span", { class: "play-label", text: "Scale" }), key, scale));
  }
  if (ip) {
    // The key the steps are counted in: the voice's own scale, else the multi's.
    const inKey = () => {
      const own = sp ? Math.round(pm.get(SK_STRIP.scale)) : 0;
      if (own) return { scale: own, key: kp ? Math.round(pm.get(SK_STRIP.key)) : 0 };
      return inMulti ? skMultiKey(m) : { scale: 0, key: 0 };
    };
    const input = h("input", { type: "number", class: "voice-num", min: ip.min, max: ip.max, step: 1, "aria-label": "Interval, in steps" });
    input.addEventListener("keydown", (e) => e.stopPropagation());
    const name = h("span", { class: "interval-name", "aria-live": "polite" });
    const setI = (v) => { pm.set(ip.index, Math.max(ip.min, Math.min(ip.max, Math.round(v))), "ui"); show(); };
    input.addEventListener("change", () => setI(Number(input.value) || 0));
    const step = (d, text, label) => h("button", { type: "button", class: "btn btn-quiet step-btn", "aria-label": label, title: label, onclick: () => setI(pm.get(SK_STRIP.interval) + d) }, text);
    const field = h("div", { class: "play-field", role: "group", "aria-label": "Interval" }, h("span", { class: "play-label", text: "Interval" }),
      h("span", { class: "stepper" }, step(-1, "−", "Interval down a step"), input, step(1, "+", "Interval up a step")), name);
    const show = () => {
      const v = Math.round(pm.get(SK_STRIP.interval)), k = inKey();
      if (document.activeElement !== input) input.value = v;
      const notes = (m.info.scaleNotes || [])[k.scale];
      name.textContent = skIntervalName(v, k.scale ? notes : null);
      field.title = k.scale
        ? `Moves every note ${Math.abs(v) || "no"} step${Math.abs(v) === 1 ? "" : "s"} along ${skKeyName(m, k)}, so a 3rd is major or minor as the key has it there. A key outside the scale moves as far as the scale note nearest it.`
        : inMulti ? "In semitones: give the multi a key (on its tab), or this voice a scale, to count in steps of a scale." : "In semitones: give the voice a scale to count in its steps.";
    };
    unsubs.push(m.onIn(part, ip.index, show));
    if (sp) unsubs.push(m.onIn(part, sp.index, show));
    if (kp) unsubs.push(m.onIn(part, kp.index, show));
    if (inMulti) unsubs.push(m.onLayout(show));
    show();
    out.interval = input;
    out.root.append(field);
    out.intervalField = field;
  }
  // Counter (sk.counter): a second line against the keys, in place of the Interval.
  const cp = m.param(SK_STRIP.counter);
  if (cp) {
    const sel = h("select", { class: "voice-sel voice-counter", "aria-label": "Counter-voice: off, above or below the keys, or a melody over them",
      title: "Counter: plays a second line against your keys instead of the keys. Below plays as a bass that brings phrases home to the key's root; Above plays as a voice over the tune, mostly in 3rds and 6ths; Melody plays a tune over keys you play as a bass (set Transpose to +12 to put it where a melody sits). It counts in the voice's scale, else the multi's key, and replaces the Interval. Layer it over another voice to hear both lines.",
      onchange: () => pm.set(cp.index, Number(sel.value), "ui") }, ...(cp.choices || []).map((c, i) => h("option", { value: cp.min + i, text: c })));
    sel.addEventListener("keydown", (e) => e.stopPropagation());
    const show = () => {
      const v = Math.round(pm.get(SK_STRIP.counter));
      sel.value = String(v);
      if (out.intervalField) out.intervalField.classList.toggle("is-overridden", v > 0);
    };
    unsubs.push(m.onIn(part, cp.index, show));
    show();
    out.counter = sel;
    out.root.append(h("div", { class: "play-field", role: "group", "aria-label": "Counter" }, h("span", { class: "play-label", text: "Counter" }), sel));
  }
  const echo = skEchoField(rack, part, pm, unsubs);
  if (echo) { out.echo = echo; out.root.append(echo); }
  return out;
}

// Echo (sk.echo…, API.md §4): the voice plays your keys again, later, synced
// to the tempo. The rest shows once it's on: how many times, each how much
// quieter, whether the key also plays at once (Dry), and Climb.
function skEchoField(rack, part, pm, unsubs) {
  const m = rack.model, P = (id) => m.param(id);
  const tp = P("sk.echo"), rp = P("sk.echoRepeats"), dp = P("sk.echoDecay"), dry = P("sk.echoDry"), cl = P("sk.echoClimb");
  if (!tp) return null;
  const stop = (el) => { el.addEventListener("keydown", (e) => e.stopPropagation()); return el; };
  const time = stop(h("select", { class: "voice-sel voice-echo", "aria-label": "Echo time", title: "Echo: this voice plays your keys again this long after, in time with the tempo. Without Dry, only the echoes play: layer it over another voice to echo it.",
    onchange: () => pm.set(tp.index, Number(time.value), "ui") }, ...(tp.choices || []).map((c, i) => h("option", { value: tp.min + i, text: c }))));
  const reps = rp ? stop(h("select", { class: "voice-sel voice-echo-reps", "aria-label": "Echo repeats", title: "How many times it echoes",
    onchange: () => pm.set(rp.index, Number(reps.value), "ui") }, ...Array.from({ length: rp.max - rp.min + 1 }, (_, i) => h("option", { value: rp.min + i, text: `×${rp.min + i}` })))) : null;
  const decay = dp ? stop(h("input", { type: "number", class: "voice-num voice-echo-decay", min: dp.min, max: dp.max, step: 1, "aria-label": "Echo decay, dB per repeat",
    title: "Each repeat this much quieter than the one before (dB)" })) : null;
  if (decay) decay.addEventListener("change", () => pm.set(dp.index, Math.max(dp.min, Math.min(dp.max, Number(decay.value) || 0)), "ui"));
  const flag = (prm, text, title) => (prm ? skFlagBtn(text, title, () => pm.set(prm.index, pm.get(prm.id) >= 0.5 ? 0 : 1, "ui"), "voice-echo-flag") : null);
  const dryBtn = flag(dry, "Dry", "Dry: also play the key at once, then the echoes");
  const climbBtn = flag(cl, "Climb", "Climb: each repeat another Interval further (with Interval 2: up in thirds)");
  const more = h("span", { class: "echo-more" }, reps, decay, decay ? h("span", { class: "play-unit", text: "dB" }) : null, dryBtn, climbBtn);
  const show = () => {
    const t = Math.round(pm.get(tp.id));
    time.value = String(t);
    more.hidden = t === 0;
    if (reps) reps.value = String(Math.round(pm.get(rp.id)));
    if (decay && document.activeElement !== decay) decay.value = Math.round(pm.get(dp.id));
    if (dryBtn) skShowFlag(dryBtn, pm.get(dry.id) >= 0.5);
    if (climbBtn) skShowFlag(climbBtn, pm.get(cl.id) >= 0.5);
  };
  for (const prm of [tp, rp, dp, dry, cl]) if (prm) unsubs.push(m.onIn(part, prm.index, show));
  show();
  return h("div", { class: "play-field play-echo", role: "group", "aria-label": "Echo" }, h("span", { class: "play-label", text: "Echo" }), time, more);
}

// A knob on one part's parameter (volume, pan, tune).
function skPartKnob(rack, papp, part, key, label, unsubs, extra = {}) {
  const prm = rack.model.param(SK_STRIP[key]);
  if (!prm) return null;
  const k = new StripKnob(papp, prm, { label, size: "small", ...extra });
  unsubs.push(k.unsub);
  return k.root;
}

const skFlagBtn = (text, title, onclick, cls = "") => h("button", { type: "button", class: "voice-flag " + cls, title, "aria-label": title, "aria-pressed": "false", onclick }, text);
const skShowFlag = (b, on) => { b.classList.toggle("is-on", on); b.setAttribute("aria-pressed", String(on)); };

// The single voice's row, at the top of its page: its name, meter, mute, volume, pan, tune, transpose and scale.
class SingleTab {
  constructor(rack) {
    this.rack = rack;
    const m = rack.model, unsubs = (this.unsubs = []);
    const { papp } = skPartApp(rack.app, 0);
    this.name = skNameEdit({ get: () => m.nameOf(0) || "Init", set: (n) => rack.rename(0, n), label: "Rename this voice", cls: "voice-name" });
    this.meter = skMeter("Level");
    this.muteBtn = m.multi ? skFlagBtn("M", "Mute", () => rack.setFlag(0, "mute"), "voice-mute") : null;
    this.play = skPlayFields(rack, 0, unsubs);
    this.root = h("div", { class: "tab-ctls single-tab" },
      h("div", { class: "tab-id" }, h("span", { class: "tab-kicker", text: "Voice" }), this.name.root),
      this.meter.root,
      this.muteBtn,
      h("div", { class: "tab-knobs" },
        skPartKnob(rack, papp, 0, "volume", "Volume", unsubs),
        skPartKnob(rack, papp, 0, "pan", "Pan", unsubs),
        skPartKnob(rack, papp, 0, "tune", "Tune", unsubs, { origin: 440, info: "Fine tuning, in cents (A4 = 440 Hz at 0)." })),
      this.play.root.children.length ? h("span", { class: "tab-sep", "aria-hidden": "true" }) : null,
      this.play.root.children.length ? this.play.root : null);
    this.showFlags();
  }
  showName() { this.name.show(); }
  showFlags() {
    if (!this.muteBtn) return;
    const pt = (this.rack.model.layout().parts || [])[0] || {};
    skShowFlag(this.muteBtn, !!pt.mute);
  }
  destroy() { for (const u of this.unsubs) u(); this.unsubs = []; }
}

// The multi's tab: its name, meter, master volume, pan and tune, and the
// buttons that open Layers and splits and FX.
class MultiTab {
  constructor(rack) {
    this.rack = rack;
    const app = rack.app, sound = rack.sound;
    this.lm = skMasterModel(rack.model);
    const la = skLayoutApp(app, this.lm);
    const knob = (id, label) => new StripKnob(la, this.lm.param(id), { label, size: "small" }).root;
    this.name = skNameEdit({ get: () => sound.shown().name || "Untitled multi", set: (n) => sound.renameMulti(n), label: "Rename this multi", cls: "multi-name" });
    this.kicker = h("span", { class: "tab-kicker" });
    this.meter = skMeter("Output level");
    const popBtn = (id, label, d) => h("button", { type: "button", class: "pop-toggle pop-toggle-" + id, "aria-expanded": "false", "aria-controls": "", title: label,
      onclick: () => rack.togglePop(id) }, skIcon(d, { size: 18 }), h("span", { text: id === "fx" ? "FX" : "Layers" }));
    this.btns = { layers: popBtn("layers", "Layers and splits", SK_ICON.layers), fx: popBtn("fx", "FX: the Room and EQ", SK_ICON.fx) };
    // The multi's key only matters to a voice's Interval: none without one.
    this.key = rack.model.param(SK_STRIP.interval) ? this.keyField(rack.model) : null;
    // Link (API.md §5b, links.js): one knob for a control in every voice.
    const links = app.links;
    this.linkBtn = links ? h("button", { type: "button", class: "pop-toggle pop-toggle-link", "aria-pressed": "false",
      onclick: () => links.setOn(!links.isOn()) }, skIcon(SK_ICON.link, { size: 18 }), h("span", { text: "Link" })) : null;
    if (links) this.unsubLink = rack.model.onLayout(() => this.show());
    this.root = h("div", { class: "tab-ctls multi-tab" },
      h("div", { class: "tab-id" }, this.kicker, this.name.root),
      this.meter.root,
      h("div", { class: "tab-knobs" }, knob("level", "Volume"), knob("pan", "Pan"), knob("tune", "Tune")),
      this.key ? this.key.root : null,
      h("span", { class: "tab-sep", "aria-hidden": "true" }),
      this.btns.layers, this.btns.fx, this.linkBtn);
    this.unsub = sound ? (() => { const fn = () => this.show(); sound.listeners.add(fn); return () => sound.listeners.delete(fn); })() : () => {};
    this.show();
  }
  // The multi's key: the one a voice's Interval counts in, unless the voice
  // has a scale of its own. It doesn't change the keys you play.
  keyField(model) {
    const names = model.info.scales || ["Chromatic"];
    const write = (scale, key) => {
      const l = model.layout(), ms = { ...(l.master || {}) };
      if (scale > 0) { ms.scale = names[scale]; ms.key = key; } else { delete ms.scale; delete ms.key; }
      if (Object.keys(ms).length) l.master = ms; else delete l.master;
      model.setLayout(l);
    };
    const root = h("select", { class: "voice-sel multi-key-root", "aria-label": "The multi's key note",
      onchange: () => write(skMultiKey(model).scale, Number(root.value)) }, ...SK_KEY_NAMES.map((n, i) => h("option", { value: i, text: n })));
    const scale = h("select", { class: "voice-sel multi-key-scale", "aria-label": "The multi's scale",
      onchange: () => write(Number(scale.value), Number(root.value)) }, ...names.map((n, i) => h("option", { value: i, text: i === 0 ? "No key" : n })));
    const show = () => {
      const k = skMultiKey(model);
      scale.value = String(k.scale);
      root.value = String(k.key);
      root.disabled = k.scale === 0;
    };
    const unsub = model.onLayout(show);
    show();
    return {
      root: h("div", { class: "play-field multi-key", role: "group", "aria-label": "Key",
        title: "The multi's key. A voice's Interval counts steps in it (a 3rd above is major or minor as the key has it), unless the voice has a scale of its own. The keys you play aren't changed." },
        h("span", { class: "play-label", text: "Key" }), root, scale),
      unsub,
    };
  }
  show() {
    const n = this.rack.parts;
    this.kicker.textContent = `Multi · ${n} ${n === 1 ? "voice" : "voices"}`;
    this.name.show();
    const l = this.rack.model.layout(), b = skBus(l), eqOn = !!(l.eq && l.eq.on);
    this.btns.fx.classList.toggle("is-active", !!b.on || eqOn);
    const on = [b.on ? `Room: ${b.space}` : "", eqOn ? "EQ" : ""].filter(Boolean);
    this.btns.fx.title = `FX: the Room and EQ (${on.length ? on.join(", ") : "off"})`;
    if (this.linkBtn) {
      const lo = this.rack.app.links.isOn();
      this.linkBtn.classList.toggle("is-on", lo);
      this.linkBtn.setAttribute("aria-pressed", String(lo));
      this.linkBtn.title = lo ? "Link is on: the Linked bar sets its controls in every voice that follows them. Click to turn it off (every voice keeps its values)."
        : "Link: one knob for a control in every voice (LFO depth, say). Turning it on starts from this voice's values.";
    }
  }
  showPop(id, open) {
    const b = this.btns[id];
    b.classList.toggle("is-open", open);
    b.setAttribute("aria-expanded", String(open));
  }
  destroy() { this.unsub(); if (this.key) this.key.unsub(); if (this.unsubLink) this.unsubLink(); if (this.lm.destroy) this.lm.destroy(); }
}

// A voice's tab in a multi: its name (select it), mute, solo, volume, pan,
// tune, send and meter. The selected voice's tab joins its page.
class VoiceTab {
  constructor(rack, part) {
    this.rack = rack;
    this.part = part;
    const m = rack.model, p = part, unsubs = (this.unsubs = []);
    const { papp } = skPartApp(rack.app, p);
    this.sendModel = skSendModel(m, p);
    unsubs.push(() => this.sendModel.destroy());
    const sendKnob = new StripKnob(skLayoutApp(rack.app, this.sendModel), this.sendModel.param("send"), { label: "Send", size: "small" });
    unsubs.push(sendKnob.unsub);
    this.sendEl = sendKnob.root;
    this.selBtn = h("button", { type: "button", class: "voice-tab-name", role: "tab", "aria-selected": "false", onclick: () => rack.select(p) });
    this.name = skNameEdit({ get: () => m.nameOf(p) || "Init", set: (n) => rack.rename(p, n), label: `Rename voice ${p + 1}`, cls: "voice-name" });
    this.name.root.prepend(this.selBtn);
    this.selBtn.append(this.name.nameEl);
    this.muteBtn = skFlagBtn("M", `Mute voice ${p + 1}`, () => rack.setFlag(p, "mute"), "voice-mute");
    this.soloBtn = skFlagBtn("S", `Solo voice ${p + 1}`, () => rack.setFlag(p, "solo"), "voice-solo");
    this.meter = skMeter(`Voice ${p + 1} level`);
    this.root = h("div", { class: "voice-tab", style: `--part:${skPartColor(p)}` },
      h("div", { class: "voice-tab-main" },
        h("div", { class: "voice-tab-top" }, this.name.root, h("span", { class: "voice-flags" }, this.muteBtn, this.soloBtn)),
        h("div", { class: "voice-tab-knobs" },
          skPartKnob(rack, papp, p, "volume", "Volume", unsubs),
          skPartKnob(rack, papp, p, "pan", "Pan", unsubs),
          skPartKnob(rack, papp, p, "tune", "Tune", unsubs, { origin: 440, info: "Fine tuning, in cents (A4 = 440 Hz at 0)." }),
          this.sendEl)),
      this.meter.root);
    // A click on the tab's background selects the voice too.
    this.root.addEventListener("click", (e) => { if (!e.target.closest("button, input, select, .ctl")) rack.select(p); });
    this.showFlags();
  }
  showName() { this.name.show(); }
  showFlags() {
    const l = this.rack.model.layout(), pt = (l.parts || [])[this.part] || {};
    skShowFlag(this.muteBtn, !!pt.mute);
    skShowFlag(this.soloBtn, !!pt.solo);
    this.root.classList.toggle("is-muted", !!pt.mute);
    const own = pt.fx === "own", busOn = !!(l.bus && l.bus.on);
    this.sendEl.classList.toggle("is-idle", !busOn || own);   // the send does nothing: room off, or this voice's own effects
    this.sendEl.title = own ? "This voice plays through its own effects" : !busOn ? "The Room (FX) is off" : "";
  }
  setSelected(on) {
    this.root.classList.toggle("is-selected", on);
    this.selBtn.setAttribute("aria-selected", String(on));
    this.selBtn.tabIndex = on ? 0 : -1;
  }
  destroy() { for (const u of this.unsubs) u(); this.unsubs = []; }
}

// The selected voice's strip, at the top of its page: another preset for it
// (‹ the list ›), Save as new voice, transpose and scale, Duplicate, own effects, and ×.
class VoiceStrip {
  constructor(rack, part) {
    this.rack = rack;
    this.app = rack.app;
    this.model = rack.model;
    this.part = part;
    const p = part, unsubs = (this.unsubs = []);
    this.pickSel = h("select", { class: "voice-pick-select", "aria-label": `Preset for voice ${p + 1}`, title: "Play another preset in this voice",
      onchange: () => this.pick(Number(this.pickSel.value)) });
    this.pickSel.addEventListener("keydown", (e) => e.stopPropagation());
    const arrow = (text, d, label) => h("button", { type: "button", class: "btn btn-quiet btn-icon voice-pick-step", title: label, "aria-label": `${label} for voice ${p + 1}`, onclick: () => this.step(d) }, text);
    this.saveCopyBtn = h("button", { type: "button", class: "btn btn-quiet voice-save-copy", title: "Save a copy of this voice as a new preset",
      "aria-label": `Save voice ${p + 1} as a new voice preset`, onclick: () => rack.saveCopy(p) }, "Save as new voice…");
    this.play = skPlayFields(rack, p, unsubs, true);
    this.dupBtn = h("button", { type: "button", class: "btn btn-quiet voice-duplicate", "aria-label": `Duplicate voice ${p + 1}`,
      onclick: () => rack.duplicatePart(p) }, skIcon(SK_ICON.copy), h("span", { text: "Duplicate" }));
    this.ownBtn = skFlagBtn("Own FX", `Voice ${p + 1} plays through its own effects, not the shared Room`, () => rack.setOwnFx(p), "voice-own");
    this.removeBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon voice-remove", title: `Remove voice ${p + 1}`, "aria-label": `Remove voice ${p + 1}`,
      onclick: () => rack.removePart(p) }, skIcon(SK_ICON.close));
    this.root = h("div", { class: "voice-strip" },
      h("div", { class: "voice-pick" }, arrow("‹", -1, "Previous preset"), this.pickSel, arrow("›", 1, "Next preset"), this.saveCopyBtn),
      h("span", { class: "strip-spacer" }),
      this.dupBtn, this.ownBtn, this.removeBtn,
      // How the voice plays the keys, on a row of its own.
      this.play.root);
    unsubs.push(this.model.onLayout(() => this.showFlags()));
    this.showPick();
    this.showFlags();
  }
  showFlags() {
    const l = this.model.layout(), pt = (l.parts || [])[this.part] || {};
    skShowFlag(this.ownBtn, pt.fx === "own");
    this.removeBtn.disabled = (l.parts || []).length <= 1;
    const full = (l.parts || []).length >= this.model.maxParts;
    this.dupBtn.disabled = full;
    this.dupBtn.title = full ? `${this.model.maxParts} voices is the most a sound can have.`
      : "Add a copy of this voice, as it is now, below it: the same sound, settings and zones, layered over the same keys (together they're about 6 dB louder)";
  }
  // The list, showing the preset of the voice's name (else the name alone).
  showPick() {
    const pr = this.app.presets;
    this.entries = pr.entries();
    const name = this.model.nameOf(this.part);
    const at = this.entries.findIndex((e) => e.name === name && e.kind === "user");
    this.at = at >= 0 ? at : this.entries.findIndex((e) => e.name === name);
    skFillPresetSelect(this.pickSel, pr, this.entries, this.at < 0 ? h("option", { value: "-1", text: name || "Voice" }) : null);
    this.pickSel.value = String(this.at);
  }
  async pick(i) {
    const e = this.entries[i];
    if (e) await this.rack.pickVoice(this.part, e);
    if (this.rack.strip === this) this.showPick();   // (cancelled: back to what it was)
  }
  step(d) {
    const n = this.entries.length;
    if (!n) return;
    const i = this.at < 0 ? (d > 0 ? 0 : n - 1) : (this.at + d + n) % n;
    this.pick(i);
  }
  destroy() { for (const u of this.unsubs) u(); this.unsubs = []; }
}

// Add voice, under the voice tabs: pick a preset and it plays as another
// voice, layered over the keyboard (Layers and splits arranges it from there).
class AddVoice {
  constructor(rack) {
    this.rack = rack;
    this.app = rack.app;
    this.model = rack.model;
    this.select = h("select", { class: "preset-select add-voice-select", "aria-label": "Add a voice: pick a preset", onchange: () => this.pick() });
    this.note = h("span", { class: "add-voice-note" });
    this.root = h("section", { class: "add-voice", "aria-label": "Add voice" },
      h("h2", { class: "add-voice-title" }, h("span", { text: "Add voice" }),
        skInfoButton("Pick a preset to play it as another voice, at the top of the voices, layered over the keyboard. Layers and splits (on the multi's tab) decides which keys play which.", "Add voice")),
      this.select, this.note);
    this.app.presets.listeners.add(() => this.refresh());
    skStore.on(`synthkit:${this.model.info.synth.id}:presets`, () => this.refresh());
    this.refresh();
  }

  refresh() {
    const pr = this.app.presets;
    const n = this.rack.parts || 1, full = n >= this.model.maxParts;
    this.entries = pr.entries();
    skFillPresetSelect(this.select, pr, this.entries, h("option", { value: "", text: full ? "No room for more voices" : "+ Choose a preset…" }));
    this.select.value = "";
    this.select.disabled = full;
    this.note.textContent = full ? `${this.model.maxParts} voices is the most a sound can have.` : `${n} of ${this.model.maxParts} voices`;
  }

  pick() {
    const e = this.entries[Number(this.select.value)];
    this.select.value = "";
    if (!e) return;
    const patch = JSON.parse(JSON.stringify(e.patch || { synth: this.model.info.synth.id, name: e.name, params: {} }));
    this.rack.addPatch(patch, e);
  }
}
