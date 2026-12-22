// Scales and tunings (API.md §4c, PAGE.md *Scales*): the Scale control (a
// name, a root, Lock keys), the picker that opens over the page, the editor
// behind Edit, Scala files, and what the on-screen keyboard shows of a scale.
//
// Everything works on "settings" as patches and multis store them:
// { root, scale: { name, group, kind, source, keys, period, notes: [[key, cents]…], original? } },
// or null for none (piano tuning, or in a multi the multi's scale).

const SK_SCALE_KEYS = ["C", "C♯", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"];
const SK_SCALE_LETTERS = "ABCD";
const SK_SCALE_STORE = "synthkit:scales";   // the player's own, shared by every synth
const skCopy = (v) => JSON.parse(JSON.stringify(v));
const skSigned = (v) => (v > 0 ? "+" : v < 0 ? "−" : "") + Math.abs(v);
const skScaleName = (s) => (s ? `${s.scale.name} on ${SK_SCALE_KEYS[s.root]}` : "");
// All twelve keys as a piano has them: nothing to root, lock or show.
const skIsPiano = (s) => !!s && s.scale.keys === 12 && s.scale.period === 1200 && s.scale.notes.length === 12 && s.scale.notes.every(([k, c]) => c === k * 100);

// A key in a scale: { root, member, dev } (dev: cents from the piano's pitch; piano layout only).
function skScaleKey(s, key) {
  const sc = s.scale, rel = key - 60 - s.root, p = Math.floor(rel / sc.keys), k = rel - p * sc.keys;
  const n = sc.notes.find((x) => x[0] === k);
  return { root: k === 0, member: !!n, dev: n && sc.keys === 12 ? p * sc.period + n[1] - rel * 100 : 0 };
}
// Near enough to piano tuning for Counter (Scale::nearPiano).
const skNearPiano = (s) => !s || (s.scale.keys === 12 && Math.abs(s.scale.period - 1200) <= 10 && s.scale.notes.every(([k, c]) => Math.abs(c - k * 100) <= 25));

// ---- Scala files (.scl) ------------------------------------------------------
// The format: lines starting with ! are comments; then a description, the
// number of notes, and one note a line: a ratio (3/2, or 2) or, with a point
// in it, cents. The first note, 1/1, isn't listed; the last is the repeat.

// Throws an Error with a message for the player.
function skParseScala(text, fileName = "") {
  const lines = String(text).replace(/^\uFEFF/, "").split(/\r\n|\r|\n/).filter((l) => !l.startsWith("!"));
  if (lines.length < 2) throw new Error("it isn't a Scala scale file");
  const count = /^\s*(\d+)/.exec(lines[1]);
  if (!count) throw new Error("it doesn't say how many notes it has");
  const n = Number(count[1]);
  if (n < 1 || n > 128) throw new Error(`it has ${n} notes; 1 to 128 fit`);
  const cents = [0];
  for (let i = 0; i < n; i++) {
    const w = /^\s*(\S+)/.exec(lines[2 + i] || "");
    if (!w) throw new Error(`it says ${n} notes but lists ${i}`);
    let c = NaN;
    if (/^[-+]?\d*\.\d*$/.test(w[1]) && /\d/.test(w[1])) c = Number(w[1]);
    else {
      const r = /^(\d+)(?:\/(\d+))?$/.exec(w[1]);
      if (r && Number(r[1]) > 0 && Number(r[2] || 1) > 0) c = 1200 * Math.log2(Number(r[1]) / Number(r[2] || 1));
    }
    if (!Number.isFinite(c)) throw new Error(`note ${i + 1} (“${w[1]}”) is neither a ratio nor cents`);
    cents.push(c);
  }
  const period = cents.pop();
  if (!(period >= 1 && period <= 12000)) throw new Error("its last note, where it repeats, has to be above the first");
  // A few files list notes out of order or past the repeat: bring them inside it, rising.
  const inside = [...new Set(cents.map((c) => Math.round((((c % period) + period) % period) * 1000) / 1000))].sort((a, b) => a - b);
  const name = String(fileName).replace(/\.scl$/i, "").trim() || lines[0].trim() || "Imported scale";
  return { name, group: "Yours", kind: "composed", source: lines[0].trim() || "A Scala file", ...skLayOut(inside, Math.round(period * 1000) / 1000) };
}

// Which key each note gets: up to twelve notes to an octave go on the piano
// keys nearest them (each its own, in order); otherwise every step has a key.
function skLayOut(cents, period) {
  const n = cents.length;
  if (n <= 12 && Math.abs(period - 1200) <= 60) {
    // cost[i][k]: the best way to put notes 0…i with note i on key k.
    const cost = [Array(12).fill(Infinity)], from = [Array(12).fill(-1)];
    cost[0][0] = 0;
    for (let i = 1; i < n; i++) {
      cost.push(Array(12).fill(Infinity)); from.push(Array(12).fill(-1));
      for (let k = i; k < 12; k++)
        for (let j = i - 1; j < k; j++) {
          const c = cost[i - 1][j] + (cents[i] - k * 100) ** 2 + (cents[i] > k * 100 ? 0.01 : 0);   // half way: the upper key, flattened, as E half-flat is an E
          if (c < cost[i][k]) { cost[i][k] = c; from[i][k] = j; }
        }
    }
    const keys = [];
    let k = cost[n - 1].indexOf(Math.min(...cost[n - 1]));
    for (let i = n - 1; i >= 0; i--) { keys.unshift(k); k = from[i][k]; }
    return { keys: 12, period, notes: cents.map((c, i) => [keys[i], c]) };
  }
  return { keys: n, period, notes: cents.map((c, i) => [i, c]) };
}

function skWriteScala(sc) {
  const c = (v) => v.toFixed(3);
  const plain = (s) => String(s || "").replace(/[\r\n]+/g, " ").trim();
  const name = plain(sc.name).replace(/[^\w\- ]+/g, "") || "scale";
  return { name: name + ".scl",
    text: [`! ${name}.scl`, "!", plain(sc.name) + (sc.source ? `. ${plain(sc.source)}` : ""), ` ${sc.notes.length}`, "!", ...sc.notes.slice(1).map((n) => " " + c(n[1])), " " + c(sc.period)].join("\r\n") + "\r\n" };
}

// ---- where a scale lives -------------------------------------------------------

// The selected voice's patch: four slots, one playing.
function skPatchScales(model) {
  const slot = () => Math.round(model.get("sk.scaleSlot"));
  const slots = () => { const a = ((model.custom("sk.scale") || {}).slots || []).slice(0, 4); while (a.length < 4) a.push(null); return a; };
  return {
    kind: "patch", model, slot, slots,
    current: () => slots()[slot()],
    set: (v) => { const a = slots(); a[slot()] = v; model.setCustom("sk.scale", { slots: a }); },
    setSlots: (a, at) => { model.history.batch("the scales", () => { model.setCustom("sk.scale", { slots: a }); if (at !== slot()) model.set("sk.scaleSlot", at, "ui"); }); },
    pickSlot: (i) => model.set("sk.scaleSlot", i, "ui"),
    lock: () => model.get("sk.scaleLock") >= 0.5,
    setLock: (on) => model.set("sk.scaleLock", on ? 1 : 0, "ui"),
    // The multi's scale, which an empty slot follows.
    inherited: () => skMultiScale(model),
    watch: (fn) => {
      const off = [model.onCustom("sk.scale", fn), model.onLayout(fn), model.onPart(fn)];
      for (const id of ["sk.scaleSlot", "sk.scaleLock", "sk.scaleDepth"]) off.push(model.on(id, fn));
      return () => { for (const f of off) if (typeof f === "function") f(); };
    },
  };
}
// The multi's own: one scale, in the layout.
function skMultiScale(model) { return model.multi ? ((model.layout().master || {}).scale || null) : null; }
function skMasterScales(model) {
  const write = (fn) => {
    const l = model.layout(), ms = { ...(l.master || {}) };
    fn(ms);
    for (const k of ["scale", "lock"]) if (!ms[k]) delete ms[k];
    if (Object.keys(ms).length) l.master = ms; else delete l.master;
    model.setLayout(l, { label: "the multi's scale" });
  };
  return {
    kind: "multi", model, slot: () => 0, slots: () => [skMultiScale(model)],
    current: () => skMultiScale(model),
    set: (v) => write((ms) => { ms.scale = v; if (!v) delete ms.lock; }),
    lock: () => !!(model.layout().master || {}).lock,
    setLock: (on) => write((ms) => { ms.lock = on; }),
    inherited: () => null,
    watch: (fn) => model.onLayout(fn),
  };
}
// What the selected voice's keys play in: its own scale, else the multi's (null: piano tuning).
function skScaleNow(model) {
  const own = model.param("sk.scaleSlot") ? skPatchScales(model).current() : null;
  return own || (model.info.synth.tuning === false ? null : skMultiScale(model));
}

// ---- the Scale control ------------------------------------------------------------

const SK_LOCK_INFO = {
  patch: "A key outside the scale plays the nearest note that's in it. Off, it plays its normal piano pitch.",
  multi: "Voices that follow this scale keep their keys in it. Off, a key outside it plays its normal piano pitch.",
};

class ScaleField {
  constructor(app, at) {
    this.app = app;
    this.at = at;
    this.slotsEl = h("span", { class: "scale-slots", role: "group", "aria-label": "Scale slot" });
    this.nameBtn = h("button", { type: "button", class: "btn scale-name", "aria-haspopup": "dialog", onclick: () => skScalePop(app).open(this, "pick") });
    this.root_ = h("select", { class: "voice-sel scale-root", "aria-label": "Root note", title: "The scale's root note",
      onchange: () => { const s = at.current(); if (s) at.set({ ...s, root: Number(this.root_.value) }); } },
      ...SK_SCALE_KEYS.map((n, i) => h("option", { value: i, text: n })));
    this.root_.addEventListener("keydown", (e) => e.stopPropagation());
    this.lock = h("input", { type: "checkbox", class: "scale-lock", onchange: () => at.setLock(this.lock.checked) });
    this.lockLabel = h("label", { class: "scale-lock-label", title: SK_LOCK_INFO[at.kind] }, this.lock, h("span", { text: "Lock keys" }));
    this.editBtn = h("button", { type: "button", class: "btn btn-quiet scale-edit", title: "Shade the notes, add another scale, export", onclick: () => skScalePop(app).open(this, "edit") }, "Edit");
    this.el = h("div", { class: "play-field scale-field", role: "group", "aria-label": at.kind === "multi" ? "The multi's scale" : "Scale" },
      h("span", { class: "play-label", text: "Scale" }), this.slotsEl, this.nameBtn, this.root_, this.lockLabel, this.editBtn);
    this.unwatch = at.watch(() => this.show());
    this.show();
  }
  show() {
    const at = this.at, s = at.current(), inh = at.inherited(), slots = at.slots(), n = at.slot();
    const used = slots.map((x, i) => (x || i === n ? i : -1)).filter((i) => i >= 0);
    this.slotsEl.hidden = used.length < 2;
    this.slotsEl.replaceChildren(...(used.length < 2 ? [] : used.map((i) => h("button", { type: "button", class: "scale-slot" + (i === n ? " is-on" : ""), "aria-pressed": String(i === n),
      title: slots[i] ? skScaleName(slots[i]) : "No scale", onclick: () => at.pickSlot(i) }, SK_SCALE_LETTERS[i]))));
    this.nameBtn.textContent = s ? s.scale.name + (s.scale.original ? " *" : "") : inh ? `Multi: ${skScaleName(inh)}` : at.kind === "multi" ? "None" : "Piano tuning";
    this.nameBtn.title = s ? `${s.scale.source || s.scale.name}${s.scale.original ? " (notes shaded)" : ""}. Click to choose another.` : inh ? "Follows the multi's scale. Click to give this voice one of its own." : "Click to choose a scale or tuning";
    const on = !!s && !skIsPiano(s);
    this.root_.hidden = this.lockLabel.hidden = !on;
    this.editBtn.hidden = !s;
    if (on) { this.root_.value = String(s.root); this.lock.checked = at.lock(); }
  }
  destroy() { this.unwatch(); const p = this.app.scalePop; if (p && p.field === this) p.close(); }
}

// ---- the picker and the editor -------------------------------------------------------

// One pop-over for the page. It floats over the page and leaves the keyboard
// in view, so a scale can be played while it's being chosen.
function skScalePop(app) { return app.scalePop || (app.scalePop = new ScalePop(app)); }

const SK_KIND_TEXT = {
  theory: "Theory: how it's written down, not how everyone plays it.",
  measured: "Measured from real instruments.",
  composed: "Composed: designed by its inventor.",
};

// What the pop-over and the panel share: the player's scales, and drawing the
// picker and the editor for `this.at` (a place a scale lives, above).
class ScaleViews {
  constructor(app) { this.app = app; this.busy = false; }
  mine() { const a = skStore.get(SK_SCALE_STORE, []); return Array.isArray(a) ? a.filter((s) => s && Array.isArray(s.notes)) : []; }
  library() { return [...(this.app.model.info.scales || []), ...this.mine().map((s) => ({ ...s, group: "Yours" }))]; }

  // Choosing: a click plays in that scale at once; Cancel puts the old one back.
  pickView() {
    const at = this.at, cur = at.current(), lib = this.library(), groups = ["All", ...new Set(lib.map((s) => s.group || "Other"))];
    if (!groups.includes(this.group)) this.group = "All";
    const list = h("div", { class: "scale-list", role: "listbox", "aria-label": "Scales" });
    const detail = h("div", { class: "scale-detail" });
    const inh = at.inherited();
    const none = at.kind === "multi" ? "None" : inh ? `Follow the multi: ${skScaleName(inh)}` : null;
    const fill = () => {
      const q = this.query.trim().toLowerCase();
      const rows = lib.filter((s) => (this.group === "All" || (s.group || "Other") === this.group) && `${s.name} ${s.group}`.toLowerCase().includes(q));
      const row = (on, name, note, pick) => h("button", { type: "button", class: "scale-row" + (on ? " is-on" : ""), role: "option", "aria-selected": String(on), onclick: pick },
        h("span", { class: "scale-row-name", text: name }), h("span", { class: "scale-row-note", text: note }));
      const els = [];
      // Piano tuning in a plain patch is no scale at all; in a multi it's a choice of its own.
      if (none && !q && this.group === "All") els.push(row(!cur, none, "", () => this.choose(null)));
      for (const s of rows) {
        const plain = s.name === "Piano tuning";
        if (plain && at.kind === "multi") continue;
        const on = cur ? cur.scale.name === s.name : plain && !inh;
        els.push(row(on, s.name, plain ? "" : `${s.notes.length} ${s.notes.length === 1 ? "note" : "notes"}`, () => this.choose(plain && !at.model.multi ? null : s)));
      }
      list.replaceChildren(...(els.length ? els : [h("p", { class: "scale-empty", text: "No scale matches that." })]));
    };
    fill();
    const s = cur && !skIsPiano(cur) ? cur : null;
    if (s) detail.append(h("p", { class: "scale-about" }, h("strong", { text: skScaleName(s) }), ` ${SK_KIND_TEXT[s.scale.kind] || ""} ${s.scale.source || ""}`,
      s.scale.keys === 12 ? "" : ` Every step has its own key: it repeats every ${s.scale.keys * Math.max(1, Math.round(s.scale.period < 600 ? 1200 / s.scale.period : 1))} keys.`), this.ruler(s.scale));
    else detail.append(h("p", { class: "scale-about", text: "Click a scale and play: the keyboard is in it straight away." }));
    const search = h("input", { type: "search", class: "scale-search", placeholder: "Search", "aria-label": "Search scales", value: this.query, oninput: () => { this.query = search.value; fill(); } });
    const cat = h("select", { class: "voice-sel scale-group", "aria-label": "Tradition", onchange: () => { this.group = cat.value; fill(); } }, ...groups.map((g) => h("option", { value: g, text: g })));
    cat.value = this.group;
    return [
      this.head("Choose a scale"),
      h("div", { class: "scale-find" }, search, cat, h("button", { type: "button", class: "btn scale-import", title: "Add a scale from a Scala (.scl) file", onclick: () => this.file.click() }, "Import…")),
      list, detail,
      h("div", { class: "scale-foot" }, h("span", { class: "pop-spacer" }),
        h("button", { type: "button", class: "btn scale-cancel", onclick: () => this.cancel() }, "Cancel"),
        h("button", { type: "button", class: "btn btn-primary scale-done", onclick: () => this.close() }, "Done")),
    ];
  }
  choose(scale) {
    const was = this.at.current() || this.back.slots[this.back.slot];
    const { root, ...rest } = scale ? { root: was ? was.root : 0, ...skCopy(scale) } : {};
    delete rest.original;
    this.at.set(scale ? { root, scale: rest } : null);
  }
  cancel() {
    const at = this.at, b = this.back;
    if (JSON.stringify([at.slots(), at.slot()]) !== JSON.stringify([b.slots, b.slot])) {
      if (at.setSlots) at.setSlots(b.slots, b.slot); else at.set(b.slots[0]);
    }
    this.close();
  }
  // The scale's notes against the piano's.
  ruler(sc) {
    const x = (c) => (c / sc.period * 100).toFixed(2) + "%";
    const el = h("div", { class: "scale-ruler", role: "img", "aria-label": `Notes at ${sc.notes.map((n) => Math.round(n[1])).join(", ")} and ${Math.round(sc.period)} cents` });
    for (let c = 0; c <= sc.period; c += 100) el.append(h("span", { class: "scale-tick is-piano", style: `left:${x(c)}` }));
    for (const c of [...sc.notes.map((n) => n[1]), sc.period]) el.append(h("span", { class: "scale-tick", style: `left:${x(c)}` }));
    if (sc.notes.length <= 8) for (const c of [...sc.notes.map((n) => n[1]), sc.period]) el.append(h("span", { class: "scale-tick-text", style: `left:${x(c)}`, text: String(Math.round(c)) }));
    return el;
  }

  // Editing: each note's shade, Depth, the slots, and keeping or exporting it.
  editView() {
    const at = this.at, m = at.model, s = at.current(), sc = s.scale, base = sc.original || sc.notes.map((n) => n[1]);
    const piano = sc.keys === 12;
    const nameOf = ([k], i) => (piano ? SK_SCALE_KEYS[(s.root + k) % 12] : i === 0 ? SK_SCALE_KEYS[s.root] : String(i));
    const strip = h("div", { class: "scale-notes" + (sc.notes.length > 12 ? " is-many" : "") });
    sc.notes.forEach((n, i) => {
      const cents = h("span", { class: "scale-note-cents" }), off = h("span", { class: "scale-note-off" });
      const text = (c) => {
        cents.textContent = String(Math.round(c));
        const d = Math.round(piano ? c - n[0] * 100 : c - base[i]);
        off.textContent = i === 0 ? "root" : d ? skSigned(d) : piano ? "piano" : "";
      };
      const r = h("input", { type: "range", min: -50, max: 50, step: 1, value: Math.round(n[1] - base[i]), "aria-label": `${nameOf(n, i)}, cents up or down`, disabled: i === 0 });
      // Heard while it moves; one undo step a drag. A note can't pass its neighbours.
      r.addEventListener("pointerdown", () => m.history.begin("scale"));
      r.addEventListener("input", () => {
        const now = skCopy(at.current()), ns = now.scale.notes;
        const lo = ns[i - 1][1] + 1, hi = (i + 1 < ns.length ? ns[i + 1][1] : now.scale.period) - 1;
        const c = Math.round(Math.max(lo, Math.min(hi, base[i] + Number(r.value))) * 1000) / 1000;
        ns[i][1] = c;
        now.scale.original = base;
        if (ns.every((x, j) => Math.abs(x[1] - base[j]) < 1e-6)) delete now.scale.original;
        this.busy = true;
        at.set(now);
        this.busy = false;
        text(c);
        reset.disabled = !now.scale.original;
      });
      r.addEventListener("change", () => { m.history.end("scale"); r.value = String(Math.round(at.current().scale.notes[i][1] - base[i])); });
      text(n[1]);
      strip.append(h("div", { class: "scale-note" + (i === 0 ? " is-root" : "") }, h("span", { class: "scale-note-name", text: nameOf(n, i) }), r, cents, off));
    });
    const reset = h("button", { type: "button", class: "btn scale-reset", disabled: !sc.original,
      onclick: () => { const now = skCopy(at.current()); now.scale.notes.forEach((x, i) => { x[1] = base[i]; }); delete now.scale.original; at.set(now); } }, "Reset notes");
    const out = [this.head ? this.head(skScaleName(s)) : h("p", { class: "scale-panel-name", text: skScaleName(s) }),
      h("p", { class: "scale-about", text: `${SK_KIND_TEXT[sc.kind] || ""} ${sc.source || ""}`.trim() }),
      h("div", { class: "scale-notes-box" }, strip)];
    const row = h("div", { class: "scale-tools" }, reset,
      h("button", { type: "button", class: "btn scale-save", title: "Keep it under your own name, to use in other sounds", onclick: () => this.save() }, "Save as…"),
      h("button", { type: "button", class: "btn scale-export", title: "Save it as a Scala (.scl) file", onclick: () => this.exportFile() }, "Export"));
    if (at.kind === "patch") {
      if (piano && !skIsPiano(s)) {
        const val = h("span", { class: "scale-depth-value" });
        const showD = () => { const v = Math.round(m.get("sk.scaleDepth")); val.textContent = v === 0 ? "piano tuning" : `${v}%`; };
        const d = h("input", { type: "range", class: "scale-depth", min: 0, max: 100, step: 1, value: m.get("sk.scaleDepth"), "aria-label": "Depth",
          onpointerdown: () => m.gesture("sk.scaleDepth", true), onchange: () => m.gesture("sk.scaleDepth", false),
          oninput: () => { this.busy = true; m.set("sk.scaleDepth", Number(d.value), "ui"); this.busy = false; showD(); } });
        showD();
        row.prepend(h("label", { class: "scale-depth-label", title: "From piano tuning (0%) to the full scale" }, "Depth", d, val));
      }
      const slots = at.slots(), n = at.slot(), free = slots.findIndex((x) => !x), used = slots.filter(Boolean).length;
      row.append(...[h("span", { class: "pop-spacer" }),
        used > 1 ? h("button", { type: "button", class: "btn btn-quiet scale-remove", onclick: () => {
          const a = at.slots().filter((x, i) => i !== at.slot() && x); while (a.length < 4) a.push(null);
          at.setSlots(a, 0);
        } }, "Remove this scale") : null,
        free >= 0 ? h("button", { type: "button", class: "btn scale-add", title: "A second scale to switch to while you play (or from the DAW)", onclick: () => {
          const was = at.slots(), a = skCopy(was), from = at.slot();   // (as they are now: a note may have been shaded since this was drawn)
          a[free] = skCopy(at.current());
          at.setSlots(a, free);
          this.pick({ slots: was, slot: from });
        } }, "Add another scale") : null].filter(Boolean));
    }
    out.push(row);
    return out;
  }

  async save() {
    const s = this.at.current(), mine = this.mine(), taken = (n) => this.library().some((x) => x.name === n);
    const name = await this.app.askName({ title: "Save scale as", initial: s.scale.name, taken: (n) => taken(n) });
    if (!name) return;
    const sc = { ...skCopy(s.scale), name, group: "Yours" };
    delete sc.original;
    skStore.set(SK_SCALE_STORE, [...mine, sc]);
    this.at.set({ root: s.root, scale: sc });
    this.app.toast(`Saved “${name}” in your scales`);
  }
  exportFile() {
    const f = skWriteScala(this.at.current().scale);
    const a = h("a", { href: URL.createObjectURL(new Blob([f.text], { type: "text/plain" })), download: f.name });
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  }
}

class ScalePop extends ScaleViews {
  constructor(app) {
    super(app);
    this.field = null;
    this.group = "All";
    this.query = "";
    this.file = h("input", { type: "file", accept: ".scl", hidden: true, onchange: () => this.importFile() });
    this.body = h("div", { class: "scale-pop-body" });
    this.root = h("div", { class: "scale-pop", role: "dialog", "aria-label": "Scale", hidden: true }, this.body, this.file);
    this.root.addEventListener("keydown", (e) => {
      if (e.key === "Escape") { e.preventDefault(); e.stopPropagation(); this.close(); }
      // Text and Space on a button stay here; other letters still play notes.
      else if (e.key === " " || /^(INPUT|SELECT)$/.test(e.target.tagName)) e.stopPropagation();
    });
    document.body.append(this.root);
    // A click elsewhere closes it; the keyboard is for trying the scale out.
    document.addEventListener("pointerdown", (e) => {
      if (this.root.hidden || this.root.contains(e.target) || e.target.closest(".keyboard, .scale-field, .sk-dialog-back, .info-pop, .toasts")) return;
      this.close();
    });
    window.addEventListener("resize", () => { if (!this.root.hidden) this.place(); });
  }
  // `back`: what Cancel goes back to, if not what's there now.
  open(field, view, back = null) {
    if (!this.root.hidden && this.field === field && this.view === view) { this.close(); return; }
    this.unwatch && this.unwatch();
    this.field = field;
    this.at = field.at;
    this.view = view;
    this.back = back || { slots: this.at.slots(), slot: this.at.slot() };
    this.query = "";
    this.root.hidden = false;
    this.draw();
    this.place();
    // Undo, another voice, a preset: show what's there now.
    this.unwatch = this.at.watch(() => { if (!this.busy && !this.root.hidden) this.draw(); });
    const f = this.root.querySelector(view === "pick" ? ".scale-row.is-on" : ".scale-pop-close");
    if (f) f.focus({ preventScroll: true });
  }
  pick(back) { this.open(this.field, "pick", back); }
  close() {
    if (this.root.hidden) return;
    this.root.hidden = true;
    if (this.unwatch) { this.unwatch(); this.unwatch = null; }
    const b = this.field && (this.view === "pick" ? this.field.nameBtn : this.field.editBtn);
    if (b && b.isConnected && this.root.contains(document.activeElement)) b.focus();
  }
  // Under the control, inside the window, and above the keyboard when there's room.
  place() {
    const r = this.field.el.getBoundingClientRect(), kb = document.querySelector(".keyboard"), m = 8;
    const k = kb && kb.offsetParent !== null ? kb.getBoundingClientRect().top : window.innerHeight;
    const bottom = (k > 440 ? k : window.innerHeight) - m;   // (on a phone, over it)
    const w = this.root.offsetWidth;
    this.root.style.left = Math.max(m, Math.min(window.innerWidth - w - m, r.left)).toFixed(0) + "px";
    let top = r.bottom + 6;
    if (bottom - top < 300) top = Math.max(m, bottom - 420);
    this.root.style.top = top.toFixed(0) + "px";
    this.root.style.maxHeight = Math.max(200, Math.min(560, bottom - top)).toFixed(0) + "px";
  }
  draw() {
    const keep = this.root.querySelector(".scale-list"), y = keep ? keep.scrollTop : null;
    if (this.view === "edit" && !this.at.current()) { this.close(); return; }
    this.body.replaceChildren(...(this.view === "pick" ? this.pickView() : this.editView()));
    const list = this.root.querySelector(".scale-list");
    if (list) {
      if (y !== null) list.scrollTop = y;
      else { const on = list.querySelector(".is-on"); if (on) list.scrollTop = on.offsetTop - list.clientHeight / 2; }
    }
  }
  head(title, ...extra) {
    return h("div", { class: "pop-head" }, h("h2", { class: "pop-title", text: title }), h("span", { class: "pop-spacer" }), ...extra,
      h("button", { type: "button", class: "btn btn-quiet btn-icon scale-pop-close", title: "Close", "aria-label": "Close", onclick: () => this.close() }, skIcon(SK_ICON.close)));
  }


  async importFile() {
    const f = this.file.files && this.file.files[0];
    this.file.value = "";
    if (!f) return;
    try {
      const sc = skParseScala(await f.text(), f.name);
      sc.name = skUniqueName(sc.name, (n) => this.library().some((x) => x.name === n));
      skStore.set(SK_SCALE_STORE, [...this.mine(), sc]);
      this.choose(sc);
      this.app.toast(`Imported “${sc.name}”`);
    } catch (err) { this.app.toast(`Couldn't read ${f.name}: ${err.message}.`, "warn"); }
  }
}

// The editor as a panel of the page, always open: synth.json's "scale": "full"
// (or {"kit": "scale"} in layout.json).
class ScalePanel extends ScaleViews {
  constructor(app, title) {
    super(app);
    this.at = skPatchScales(app.model);
    this.field = new ScaleField(app, this.at);
    this.field.editBtn.remove();
    this.body = h("div");
    this.root = h("section", { class: "panel is-wide scale-panel" }, h("h2", { class: "panel-title", text: title || "Scale" }), this.field.el, this.body);
    this.at.watch(() => { if (!this.busy) this.draw(); });
    this.draw();
  }
  pick(back) { skScalePop(this.app).open(this.field, "pick", back); }
  draw() { this.body.replaceChildren(...(this.at.current() ? this.editView() : [])); }
}
