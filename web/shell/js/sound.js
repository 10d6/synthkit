// The sound menu (API.md §5b, §9) for a synth with a multi: the right-hand
// side of the sound header (rack.js). It picks a whole sound, either one of
// the presets (a single voice) or a saved multi (listed under "Multis"), and
// saves what you have. The sound is in one of two modes: "single" (one voice,
// saved as a preset) or "multi" (saved as a multi). Picking a preset makes it
// single, picking a multi makes it multi, and Make Multi (in More) turns a
// single voice into a new, unsaved multi. Presets themselves stay in the
// preset bar (presets.js), which this menu uses for them.

const SK_MULTIS = "Multis";

class SoundBar {
  constructor(app) {
    this.app = app;
    this.model = app.model;
    this.presets = app.presets;
    this.key = (k) => `synthkit:${this.model.info.synth.id}:${k}`;
    this.factoryMultis = (this.model.info.multis || []).filter((m) => m.multi).map((m) => ({
      kind: "factory", type: "multi", name: m.multi.name || m.path.replace(/^multis\//, "").replace(/\.json$/, ""),
      multi: m.multi, file: m.path, category: SK_MULTIS,
    }));
    this.userMultis = skStore.get(this.key("multis"), {});
    skStore.on(this.key("multis"), () => { this.userMultis = skStore.get(this.key("multis"), {}); this.refresh(); });
    skStore.on(this.key("presets"), () => this.refresh());   // after the preset bar has read them (it subscribed first)
    // The multi showing, when the sound isn't one plain part (then it's the
    // part's preset), and the multi as it was loaded or saved, for "changed".
    this.multiCurrent = { kind: "session", name: "Untitled multi" };
    this.baseline = null;
    this.mode = "single";
    this.category = skStore.get(this.key("soundCategory"), null);
    this.listeners = new Set();
    this.modeListeners = new Set();
    this.build();

    const hist = this.model.history;
    if (hist) {
      const ui = hist.uiState, restore = hist.onRestore;
      hist.uiState = () => ({ ...(ui ? ui() : {}), sound: this.state() });
      hist.onRestore = (s) => { if (restore) restore(s); if (s && s.sound) this.restore(s.sound); this.refresh(); };
      hist.onChange(() => this.changed());
    }
    this.presets.listeners.add(() => this.changed());
    this.model.onLayout(() => this.changed());
    this.model.onPatch(() => this.changed());
    this.model.onAny(() => this.changed());
  }

  // ---- what the sound is -------------------------------------------------------------

  // One part across every key and velocity, not muted or soloed: the same as
  // playing its patch (whose level, pan and scale are its own), so it's a preset.
  plain(l = this.model.layout()) {
    if (l.parts.length !== 1 || l.zones.length !== 1) return false;
    const p = l.parts[0], z = l.zones[0];
    if (p.mute || p.solo) return false;
    const [kl, kh] = z.key || [0, 127], [vl, vh] = z.vel || [1, 127];
    return z.part === 0 && kl === 0 && kh === 127 && vl === 1 && vh === 127 &&
      Object.keys(z).every((k) => k === "part" || k === "key" || k === "vel");
  }
  // The multi without its name, to tell whether it changed.
  sig() { const m = this.model.multiSave(); delete m.name; delete m.ui; return JSON.stringify(m); }

  get isSingle() { return this.mode !== "multi"; }

  // What the bar shows: {type: "patch"|"multi", kind, name, file?}.
  shown() {
    if (this.isSingle) return { type: "patch", ...this.presets.current };
    return { type: "multi", ...this.multiCurrent };
  }
  get dirty() {
    if (this.isSingle) return !!this.model.dirtyParts[0];
    return this.multiCurrent.kind === "session" || this.sig() !== this.baseline;
  }

  // For the session, the plugin's state and undo.
  state() { return { current: { ...this.multiCurrent }, baseline: this.baseline, mode: this.mode }; }
  restore(s) {
    if (!s) return;
    if (s.current) this.multiCurrent = { ...s.current };
    if (s.baseline !== undefined) this.baseline = s.baseline;
    // Sessions from before the modes: a multi when it's more than one plain part.
    const mode = s.mode === "single" || s.mode === "multi" ? s.mode : this.plain() ? "single" : "multi";
    this.setMode(mode);
    if (this.multiCurrent.kind === "user" && !this.userMultis[this.multiCurrent.name]) this.multiCurrent = { kind: "session", name: this.multiCurrent.name };
  }

  // Single or multi. The rack (rack.js) and the More menu follow.
  setMode(mode) {
    if (mode === this.mode) return;
    this.mode = mode;
    for (const fn of this.modeListeners) { try { fn(mode); } catch (err) { console.error(err); } }
  }
  onMode(fn) { this.modeListeners.add(fn); return () => this.modeListeners.delete(fn); }

  // Make Multi: the single voice becomes voice 1 of a new multi, named in a
  // dialog (the voice's name to start). The multi isn't saved until Save, so
  // it shows as changed. One undo step.
  async makeMulti() {
    if (!this.isSingle) return false;
    const voice = this.model.nameOf(0) || this.presets.current.name || "Multi";
    const name = await this.app.askName({
      title: "Make Multi",
      label: "Multi name",
      initial: voice,
      taken: (n) => this.nameTaken(n),
      message: `“${voice}” becomes the first voice of a new multi. You can add voices, layers, splits and the Room next. It isn't saved until you press Save.`,
      ok: "Make Multi",
    });
    if (name === null) return false;
    const hist = this.model.history;
    // A step of its own: undo goes back to the single voice (the sound itself doesn't change).
    if (hist) { const ms = this.model.multiSave(); hist.record("multi", ms, ms, { label: "Make Multi" }); }
    this.multiCurrent = { kind: "session", name };
    this.baseline = null;
    this.setMode("multi");
    if (hist) hist.closeOpen();
    this.refresh();
    this.presets.saveSession();
    return true;
  }

  // The multi's name, from the pencil on the multi tab: a multi of yours is
  // renamed where it's kept; any other is just called that until it's saved.
  renameMulti(name) {
    name = String(name || "").trim();
    if (!name || this.isSingle || name === this.multiCurrent.name) return;
    if (this.multiCurrent.kind === "user") { this.renameTo(name); return; }
    this.multiCurrent = { kind: "session", name };
    this.refresh();
    this.presets.saveSession();
  }

  // ---- the list ------------------------------------------------------------------------

  // Presets (in the preset bar's order and categories), then the multis.
  entries() {
    const patches = this.presets.entries().map((e) => ({ ...e, type: "patch" }));
    const user = Object.keys(this.userMultis).sort((a, b) => a.localeCompare(b))
      .map((n) => ({ kind: "user", type: "multi", name: n, multi: this.userMultis[n], category: SK_MULTIS }));
    return [...patches, ...this.factoryMultis, ...user];
  }
  categories() {
    const cats = this.presets.hasCategories() ? this.presets.categories() : [""];
    return [...cats, SK_MULTIS];
  }
  catLabel(c) { return c === SK_MULTIS ? c : this.presets.hasCategories() ? this.presets.catLabel(c) : "Presets"; }
  visible() { const all = this.entries(); return this.category === null ? all : all.filter((e) => e.category === this.category); }
  value(e) {
    if (e.type === "patch") return "p:" + this.presets.value(e);
    return e.kind === "factory" ? "m:factory:" + e.file : "m:" + e.kind + ":" + e.name;
  }
  find(c) {
    if (!c) return null;
    if (c.type === "patch") { const e = this.presets.find(c); return e ? { ...e, type: "patch" } : null; }
    if (c.kind === "user") return this.entries().find((e) => e.type === "multi" && e.kind === "user" && e.name === c.name) || null;
    if (c.kind === "factory") return this.factoryMultis.find((e) => (c.file && e.file === c.file) || e.name === c.name) || null;
    return null;
  }

  // ---- building and showing --------------------------------------------------------------

  build() {
    this.filter = skFilterButton(this);
    this.select = h("select", { class: "preset-select sound-select", "aria-label": "Sound", onchange: () => this.pick(this.select.value) });
    this.dirtyDot = h("span", { class: "preset-dirty", title: "Changed since loaded", "aria-label": "Changed since loaded", hidden: true });
    this.tag = h("span", { class: "sound-tag", text: "multi", hidden: true });
    this.nameInput = h("input", { class: "preset-name", type: "text", "aria-label": "Name", hidden: true });
    this.nameInput.addEventListener("keydown", (e) => {
      e.stopPropagation();
      if (e.key === "Enter") this.finishNaming(true);
      if (e.key === "Escape") this.finishNaming(false);
    });
    this.nameInput.addEventListener("blur", () => { if (!this.nameInput.hidden) this.finishNaming(true); });
    this.fileInput = h("input", { type: "file", accept: ".json,application/json", hidden: true, onchange: () => this.importFile() });
    const btn = (label, title, fn, cls = "") => h("button", { type: "button", class: "btn " + cls, title, "aria-label": title, onclick: fn }, label);
    this.saveBtn = btn("Save", "Save sound", () => this.save());
    this.moreBtn = btn("More", "More sound actions", (e) => this.moreMenu(e), "btn-quiet");
    this.root = h("div", { class: "presets sound" },
      this.filter.root,
      h("div", { class: "preset-field" }, this.select, this.nameInput, this.dirtyDot),
      this.tag, this.saveBtn, this.moreBtn, this.fileInput);
    this.refresh();
  }

  changed() {
    cancelAnimationFrame(this.raf);
    this.raf = requestAnimationFrame(() => this.refresh());
  }

  refresh() {
    const used = new Set(this.entries().map((e) => e.category));
    const shown = this.categories().filter((c) => used.has(c));
    if (this.category !== null && !shown.includes(this.category)) this.category = null;
    this.filter.show();

    const cur = this.shown();
    const curEntry = cur.kind === "session" ? null : this.find(cur);
    this.select.textContent = "";
    const groups = new Map();
    const group = (label) => { if (!groups.has(label)) groups.set(label, h("optgroup", { label })); return groups.get(label); };
    const visible = this.visible();
    if (this.category !== null) this.select.append(skFilteredNote(this));
    if (!curEntry) group("Now").append(h("option", { value: "session:", text: cur.name + " (unsaved)" }));
    else if (!visible.some((e) => this.value(e) === this.value(curEntry))) group("Now").append(h("option", { value: this.value(curEntry), text: `${curEntry.name} (${this.catLabel(curEntry.category)})` }));
    for (const e of visible) group(this.catLabel(e.category) + (e.kind === "user" ? " · yours" : "")).append(h("option", { value: this.value(e), text: e.name }));
    for (const g of groups.values()) this.select.append(g);
    this.select.value = curEntry ? this.value(curEntry) : "session:";
    this.dirtyDot.hidden = !this.dirty;
    this.tag.hidden = cur.type !== "multi";

    this.root.classList.toggle("is-multi", cur.type === "multi");
    const state = { ...cur, dirty: this.dirty, mode: this.mode };
    for (const fn of this.listeners) { try { fn(state); } catch (err) { console.error(err); } }
  }

  pickCategory(v) {
    this.category = v === "*" ? null : v.slice(2);
    skStore.set(this.key("soundCategory"), this.category);
    this.refresh();
  }

  // ---- loading -------------------------------------------------------------------------

  // (Picking, stepping, Init and Import ask about unsaved changes first: app.confirmLeave.)
  async pick(v) {
    const e = this.entries().find((x) => this.value(x) === v);
    if (!e) return;
    if (!(await this.app.confirmLeave())) { this.refresh(); return; }
    this.load(e);
  }
  async step(d) {
    if (!(await this.app.confirmLeave())) return;
    const list = this.visible();
    if (!list.length) return;
    const cur = this.find(this.shown());
    let i = cur ? list.findIndex((e) => this.value(e) === this.value(cur)) : -1;
    i = i < 0 ? (d > 0 ? 0 : list.length - 1) : (i + d + list.length) % list.length;
    this.load(list[i]);
  }

  // A preset as a whole sound: one part, every key.
  single(patch) {
    return { format: "sk.multi", version: 1, synth: this.model.info.synth.id, name: patch.name || "", parts: [{ patch }] };
  }

  load(e) {
    const multi = e.type === "multi" ? e.multi : this.single(e.patch);
    const res = this.model.loadMulti(multi);
    if (!res.ok) { this.app.toast(`Couldn't load "${e.name}": ${res.error}`, "error"); return false; }
    for (const w of res.warnings || []) this.app.toast(`${e.name}: ${w}`, "warn");
    this.presets.multiLoaded();
    this.setMode(e.type === "multi" ? "multi" : "single");
    if (e.type === "patch") {
      this.presets.current = this.presets.ref(e);
      this.presets.currents = {};
      this.multiCurrent = { kind: "session", name: `${e.name} multi` };
    } else {
      this.multiCurrent = e.kind === "factory" ? { kind: "factory", name: e.name, file: e.file } : { kind: e.kind, name: e.name };
    }
    this.baseline = this.sig();
    this.app.soundLoaded();
    this.presets.refresh();
    this.refresh();
    this.presets.saveSession();
    if (this.app.applyPatchTempo) this.app.applyPatchTempo();
    return true;
  }

  async init() {
    if (!(await this.app.confirmLeave())) return;
    const init = this.presets.initFor(null);
    this.load(init ? { ...init, type: "patch" } : { type: "patch", kind: "factory", name: "Init", patch: { synth: this.model.info.synth.id, name: "Init", params: {} } });
  }

  // ---- saving ----------------------------------------------------------------------------

  save() {
    const cur = this.shown();
    if (cur.kind === "user") return cur.type === "patch" ? this.presets.store(cur.name) : this.storeMulti(cur.name);
    this.startNaming("save", cur.kind === "factory" ? cur.name + " copy" : cur.name);
  }
  // A multi of that name already (yours or a factory one).
  nameTaken(name) { return !!this.userMultis[name] || this.factoryMultis.some((m) => m.name === name); }
  storeMulti(name) {
    this.userMultis[name] = this.model.multiSave(name);
    if (!skStore.set(this.key("multis"), this.userMultis)) { this.app.toast("This browser isn't letting the page store multis. Use Export to keep a file instead.", "error"); return; }
    this.multiCurrent = { kind: "user", name };
    this.baseline = this.sig();
    if (this.app.rack) this.app.rack.keepAll();   // every voice is saved with it now
    this.refresh();
    this.presets.refresh();
    this.presets.saveSession();
    this.app.toast(`Saved "${name}"`);
  }
  // A name for what's showing: a preset when it's one plain part, else a multi.
  storeAs(name) {
    if (this.isSingle) { this.presets.store(name); this.refresh(); }
    else this.storeMulti(name);
  }

  startNaming(mode, initial) {
    this.naming = mode;
    this.select.hidden = true;
    this.nameInput.hidden = false;
    this.nameInput.value = initial;
    this.nameInput.setAttribute("aria-label", this.isSingle ? "Preset name" : "Multi name");
    this.nameInput.focus();
    this.nameInput.select();
  }
  finishNaming(commit) {
    const name = this.nameInput.value.trim();
    const mode = this.naming;
    this.naming = null;
    this.nameInput.hidden = true;
    this.select.hidden = false;
    if (!commit || !name) return;
    if (mode === "rename") this.renameTo(name);
    else this.storeAs(name);
  }

  renameTo(name) {
    const cur = this.shown();
    if (cur.kind !== "user") return false;
    if (cur.type === "patch") { const ok = this.presets.renameTo(name); this.refresh(); return ok; }
    const m = this.userMultis[cur.name];
    delete this.userMultis[cur.name];
    this.userMultis[name] = { ...m, name };
    skStore.set(this.key("multis"), this.userMultis);
    this.multiCurrent = { kind: "user", name };
    this.refresh();
    this.presets.saveSession();
    return true;
  }
  remove() {
    const cur = this.shown();
    if (cur.kind !== "user") return;
    if (cur.type === "patch") { this.presets.remove(); this.refresh(); return; }
    delete this.userMultis[cur.name];
    skStore.set(this.key("multis"), this.userMultis);
    this.multiCurrent = { kind: "session", name: cur.name };
    this.refresh();
    this.app.toast(`Deleted "${cur.name}". The sound stays loaded until you pick another.`);
  }

  // ---- files -----------------------------------------------------------------------------

  exportFile() {
    if (this.isSingle) return this.presets.exportFile();
    const name = this.shown().name || "multi";
    const json = JSON.stringify(this.model.multiSave(name), null, 2);
    if (skHost) { this.app.audio.send({ t: "export", kind: "multi", name, json }); return; }
    const blob = new Blob([json + "\n"], { type: "application/json" });
    const a = h("a", { href: URL.createObjectURL(blob), download: `${name.replace(/[^\w\- ]+/g, "")}.multi.json` });
    document.body.append(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  }
  async startImport() {
    if (!(await this.app.confirmLeave())) return;
    if (skHost) this.app.audio.send({ t: "import", kind: "sound" });   // the plugin shows a file dialog
    else this.fileInput.click();
  }
  async importFile() {
    const f = this.fileInput.files[0];
    this.fileInput.value = "";
    if (!f) return;
    this.importText(await f.text(), f.name);
  }
  // A preset or a multi file: loaded as the sound and kept as one of yours.
  importText(text, fileName) {
    let j;
    try { j = JSON.parse(text); } catch { this.app.toast(`${fileName} isn't valid JSON.`, "error"); return; }
    const isMulti = j && j.format === "sk.multi";
    const base = String((j && j.name) || fileName.replace(/(\.multi)?\.json$/i, "")).trim() || "Imported";
    const taken = isMulti ? this.userMultis : this.presets.user;
    let name = base;
    for (let k = 2; taken[name]; k++) name = `${base} ${k}`;
    const res = this.model.loadMulti(isMulti ? j : this.single(j));
    if (!res.ok) { this.app.toast(`Couldn't import ${fileName}: ${res.error}`, "error"); return; }
    for (const w of res.warnings || []) this.app.toast(`${fileName}: ${w}`, "warn");
    this.presets.multiLoaded();
    this.setMode(isMulti ? "multi" : "single");
    this.app.soundLoaded();
    if (isMulti) this.storeMulti(name);
    else { this.presets.store(name); this.multiCurrent = { kind: "session", name: `${name} multi` }; this.baseline = this.sig(); this.refresh(); }
  }

  moreMenu(e) {
    const r = e.currentTarget.getBoundingClientRect();
    const cur = this.shown();
    const user = cur.kind === "user";
    const patch = cur.type === "patch";
    this.app.menu(r.left, r.bottom + 4, [
      ...(this.isSingle ? [{ label: "Make Multi…", accent: true, run: () => this.makeMulti() }, null] : []),
      { label: "Save as new…", run: () => this.startNaming("save", cur.name + (user ? " 2" : "")) },
      { label: "Rename…", run: () => this.startNaming("rename", cur.name), disabled: !user },
      { label: "Delete", run: () => this.remove(), disabled: !user },
      { label: "Category…", run: () => this.presets.categoryMenu(r.left, r.bottom + 4), disabled: !patch },
      null,
      { label: "Export to file", run: () => this.exportFile() },
      { label: "Import from file…", run: () => this.startImport() },
      null,
      { label: "Start from Init", run: () => this.init() },
    ]);
  }
}
