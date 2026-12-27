// Layers and splits (API.md §5b): the accordion at the top of the rack
// (rack.js) for a sound of more than one voice. It holds the zone editor: a
// map of keys (across) and velocity (up) with a rectangle per zone, coloured
// by voice, and the selected zone's numbers. Whether it's open is saved with
// the multi (the layout's "ui": {"layersOpen"}); open by default.

const SK_PART_HUES = [212, 28, 150, 330, 52, 265, 185, 0];
const skPartColor = (p, a = 1) => `hsl(${SK_PART_HUES[p % SK_PART_HUES.length]} 62% 56% / ${a})`;
const skKeyLabel = (n) => skNoteName(n);

// Which of the keys held in a zone it plays (its "notes", API.md §5b).
const SK_ZONE_NOTES = [["all", "All"], ["highest", "Highest"], ["lowest", "Lowest"], ["rest", "Rest"]];
const skZoneNotes = (z) => z.notes || "all";
const skZoneOuter = (z) => z.notes === "highest" || z.notes === "lowest";

// The synth's keyswitch range (API.md §4: {lo, hi, names}), or null. Those keys
// skip zones: they reach every voice listening on their channel.
function skKeyswitches(info) { const k = info.synth.keyswitches; return k && k.lo >= 0 ? k : null; }
// The zone a voice playing `patch` gets when it's added or laid out as a layer
// (API.md §5b): its preset's "zone", else synth.json's "defaultZone", else every key.
function skDefaultZone(info, patch, part) {
  const z = (patch && patch.zone) || info.synth.defaultZone || {};
  const out = { part, key: [0, 127], vel: [1, 127] };
  for (const k of ["key", "vel", "keyFade", "velFade"]) if (Array.isArray(z[k]) && z[k].length === 2) out[k] = [z[k][0], z[k][1]];
  return out;
}

class LayersPanel {
  // popover: shown in the multi tab's popover (rack.js), always open, without its own title.
  constructor(app, { popover = false } = {}) {
    this.app = app;
    this.popover = popover;
    this.model = app.model;
    this.sel = -1;                                   // the zone selected in the editor
    this.l = this.model.layout();
    this.build();
    this.model.onLayout((l) => { this.l = l; this.render(); });
    this.model.onName(() => this.renderZones());
    this.render();
  }

  get parts() { return this.l.parts.length; }

  // The zone selected when none is: the first zone of the voice last edited,
  // else of the voice last added, else of the last voice; else the last zone.
  defaultZone() {
    const zs = this.l.zones;
    if (!zs.length) return -1;
    const rack = this.app.rack;
    const want = [this.model.lastEdited, rack ? rack.lastAdded : -1, this.parts - 1];
    for (const p of want) {
      if (p < 0) continue;
      const i = zs.findIndex((z) => z.part === p);
      if (i >= 0) return i;
    }
    return zs.length - 1;
  }
  get open() { if (this.popover) return true; const ui = this.l.ui || {}; return ui.layersOpen !== false; }

  build() {
    this.zones = this.buildZones();
    this.body = h("div", { class: "panel-body layers-body", id: "sk-layers-body" }, this.zones);
    this.toggle = h("button", { type: "button", class: "panel-toggle", "aria-controls": this.body.id, onclick: () => this.setOpen(!this.open) },
      SK_CHEVRON(), h("span", { text: "Layers and splits" }));
    const title = h("h2", { class: "panel-title" }, this.toggle,
      skInfoButton("Which keys and velocities play which voice. Overlapping zones layer; side by side they split the keyboard. Set up… arranges every voice at once.", "Layers and splits"));
    title.addEventListener("click", (e) => { if (!e.target.closest(".panel-toggle, .info-btn")) this.setOpen(!this.open); });
    this.root = h("section", { class: "panel is-wide is-collapsible layers", id: "sk-multi", "aria-label": "Layers and splits: voices and zones" }, title, this.body);
  }

  // Open or closed, saved in the multi (not an undo step, and not a change to the sound).
  setOpen(open) {
    const l = this.model.layout();
    l.ui = { ...(l.ui || {}), layersOpen: !!open };
    this.model.setLayout(l, { record: false });
  }

  buildZones() {
    this.map = h("div", { class: "zmap", role: "group", "aria-label": "Zones: keys across, velocity up" });
    this.rects = h("div", { class: "zrects" });
    const ticks = h("div", { class: "zticks", "aria-hidden": "true" });
    for (let n = 0; n < 128; n += 12) ticks.append(h("span", { style: `left:${(n / 128) * 100}%`, text: skKeyLabel(n) }));
    // The keyswitches' keys: no zone decides who hears them (API.md §4).
    const ks = skKeyswitches(this.model.info);
    const band = ks ? h("div", { class: "zks", "aria-hidden": "true", title: `Keyswitches (${skKeyLabel(ks.lo)}–${skKeyLabel(ks.hi)}): every voice hears them, whatever its zones`,
      style: `left:${(ks.lo / 128) * 100}%;width:${((ks.hi - ks.lo + 1) / 128) * 100}%` }, h("span", { text: "keyswitches" })) : null;
    this.map.append(ticks, ...(band ? [band] : []), this.rects);
    this.map.addEventListener("pointerdown", (e) => this.mapDown(e));
    this.map.addEventListener("pointermove", (e) => this.mapMove(e));
    this.map.addEventListener("pointerup", (e) => this.mapUp(e));
    this.map.addEventListener("pointercancel", (e) => this.mapUp(e));

    this.list = h("div", { class: "zlist", role: "listbox", "aria-label": "Zones" });
    this.addZoneBtn = h("button", { type: "button", class: "btn", onclick: () => this.addZone() }, "Add zone");
    this.dupBtn = h("button", { type: "button", class: "btn btn-quiet", onclick: () => this.duplicateZone() }, "Duplicate");
    this.delBtn = h("button", { type: "button", class: "btn btn-quiet", onclick: () => this.deleteZone() }, "Delete");
    this.quickBtn = h("button", { type: "button", class: "btn btn-quiet", "aria-haspopup": "menu", onclick: () => this.quickMenu() }, "Set up… ▾");

    // The selected zone's numbers.
    this.f = {};
    const num = (id, label, min, max, get, set, note) => {
      const input = h("input", { type: "number", min, max, step: 1, class: "zf-num", "aria-label": label });
      input.addEventListener("keydown", (e) => e.stopPropagation());
      input.addEventListener("change", () => {
        const v = Math.max(min, Math.min(max, Math.round(Number(input.value) || 0)));
        this.editZone((z) => set(z, v));
      });
      const out = note ? h("span", { class: "zf-note" }) : null;
      const wrap = h("label", { class: "zf" }, h("span", { text: label }), input, out);
      this.f[id] = { input, out, get, note, wrap };
      return wrap;
    };
    const choice = (id, label, options, get, set) => {
      const sel = h("select", { class: "zf-sel", "aria-label": label, onchange: () => this.editZone((z) => set(z, sel.value)) });
      this.f[id] = { select: sel, options, get };
      return h("label", { class: "zf" }, h("span", { text: label }), sel);
    };
    const keyName = (v) => skKeyLabel(v);
    this.form = h("div", { class: "zform" },
      choice("part", "Voice", () => Array.from({ length: this.parts }, (_, i) => [String(i), this.voiceLabel(i)]), (z) => String(z.part), (z, v) => { z.part = Number(v); }),
      num("keyLo", "Lowest key", 0, 127, (z) => z.key[0], (z, v) => { z.key[0] = v; if (z.key[1] < v) z.key[1] = v; }, keyName),
      num("keyHi", "Highest key", 0, 127, (z) => z.key[1], (z, v) => { z.key[1] = v; if (z.key[0] > v) z.key[0] = v; }, keyName),
      num("velLo", "Softest", 1, 127, (z) => z.vel[0], (z, v) => { z.vel[0] = v; if (z.vel[1] < v) z.vel[1] = v; }),
      num("velHi", "Hardest", 1, 127, (z) => z.vel[1], (z, v) => { z.vel[1] = v; if (z.vel[0] > v) z.vel[0] = v; }),
      num("kfi", "Key fade in", 0, 127, (z) => (z.keyFade || [0, 0])[0], (z, v) => { z.keyFade = [v, (z.keyFade || [0, 0])[1]]; }),
      num("kfo", "Key fade out", 0, 127, (z) => (z.keyFade || [0, 0])[1], (z, v) => { z.keyFade = [(z.keyFade || [0, 0])[0], v]; }),
      num("vfi", "Velocity fade in", 0, 127, (z) => (z.velFade || [0, 0])[0], (z, v) => { z.velFade = [v, (z.velFade || [0, 0])[1]]; }),
      num("vfo", "Velocity fade out", 0, 127, (z) => (z.velFade || [0, 0])[1], (z, v) => { z.velFade = [(z.velFade || [0, 0])[0], v]; }),
      choice("curve", "Fade curve", () => [["power", "Equal power"], ["linear", "Linear"]], (z) => z.curve === "linear" ? "linear" : "power", (z, v) => { z.curve = v === "linear" ? "linear" : undefined; }),
      choice("channel", "MIDI channel", () => [["any", "Any"], ...Array.from({ length: 16 }, (_, i) => [String(i), `${i + 1}`])], (z) => (typeof z.channel === "number" ? String(z.channel) : "any"), (z, v) => { z.channel = v === "any" ? undefined : Number(v); }),
      // A voice's own Transpose (its strip) is the one to use; a zone's shows
      // only when it has one (older multis), so it can be seen and cleared.
      num("transpose", "Zone transpose", -48, 48, (z) => z.transpose || 0, (z, v) => { z.transpose = v || undefined; }),
      num("gain", "Gain (dB)", -60, 12, (z) => z.gain || 0, (z, v) => { z.gain = v || undefined; }));

    // Which of the keys held in it the zone plays.
    const seg = (label, options, get, set) => {
      const btns = options.map(([v, t]) => h("button", { type: "button", class: "seg-btn", role: "radio", "data-value": v, text: t, onclick: () => this.editZone((z) => set(z, v)) }));
      const box = h("div", { class: "seg", role: "radiogroup", "aria-label": label }, ...btns);
      box.addEventListener("keydown", (e) => {
        const d = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[e.key];
        if (!d) return;
        e.preventDefault();
        const b = btns[(btns.indexOf(document.activeElement) + d + btns.length) % btns.length];
        b.click();
        b.focus();
      });
      const wrap = h("div", { class: "zf" }, h("span", { text: label }), box);
      return { wrap, show: (z) => btns.forEach((b) => { const on = b.dataset.value === get(z); b.setAttribute("aria-checked", String(on)); b.tabIndex = on ? 0 : -1; }) };
    };
    this.notes = seg("Notes", SK_ZONE_NOTES, skZoneNotes, (z, v) => { z.notes = v === "all" ? undefined : v; });
    this.held = seg("Held notes", [["follow", "Follow"], ["stay", "Stay"]], (z) => (z.held === "stay" ? "stay" : "follow"), (z, v) => { z.held = v === "stay" ? "stay" : undefined; });
    this.wait = h("select", { class: "zf-sel", "aria-label": "Chord wait", title: "How long Highest, Lowest and Rest zones wait for the rest of a chord. One setting for the whole sound.",
      onchange: () => this.edit((l) => { l.chordWait = Number(this.wait.value) || undefined; }) });
    this.waitWrap = h("label", { class: "zf" }, h("span", { text: "Chord wait" }), this.wait);
    this.whoText = h("p", { class: "zwho-text" });
    this.who = h("div", { class: "zwho" }, this.notes.wrap, this.held.wrap, this.waitWrap, this.whoText);

    return h("div", { class: "zones" },
      h("div", { class: "zones-bar" }, this.addZoneBtn, this.dupBtn, this.delBtn, this.quickBtn,
        h("span", { class: "zones-hint", text: "Drag a zone to move it, its edges to resize. Arrow keys nudge the selected one." })),
      this.map, this.list, this.who, this.form);
  }

  // ---- showing the state -------------------------------------------------------------

  render() {
    const open = this.open;
    this.body.hidden = !open;
    this.root.classList.toggle("is-collapsed", !open);
    this.toggle.setAttribute("aria-expanded", String(open));
    this.renderZones();
  }

  renderZones() {
    const zs = this.l.zones;
    if (this.sel < 0 || this.sel >= zs.length) this.sel = this.defaultZone();
    this.rects.textContent = "";
    this.list.textContent = "";
    const tagged = {};   // labels in one place, one under the other
    zs.forEach((z, i) => {
      const [kl, kh] = z.key || [0, 127], [vl, vh] = z.vel || [1, 127];
      const kfi = (z.keyFade || [0, 0])[0], kfo = (z.keyFade || [0, 0])[1], vfi = (z.velFade || [0, 0])[0], vfo = (z.velFade || [0, 0])[1];
      const wk = kh - kl + 1, wv = vh - vl + 1;
      const rect = h("div", { class: "zrect" + (skZoneNotes(z) === "all" ? "" : " is-" + z.notes) + (i === this.sel ? " is-selected" : ""), tabindex: 0, role: "option", "aria-selected": String(i === this.sel), "data-zone": i,
        "aria-label": this.zoneText(z, i), style: `--part:${skPartColor(z.part)};left:${(kl / 128) * 100}%;width:${(wk / 128) * 100}%;top:${((127 - vh) / 127) * 100}%;height:${(wv / 127) * 100}%` });
      const fade = (cls, frac) => { if (frac > 0) rect.append(h("i", { class: "zfade " + cls, style: `--f:${Math.min(1, frac) * 100}%` })); };
      fade("zf-l", kfi / wk); fade("zf-r", kfo / wk); fade("zf-b", vfi / wv); fade("zf-t", vfo / wv);
      if (skZoneNotes(z) === "all") rect.append(h("span", { class: "zrect-tag", text: this.voiceLabel(z.part) }));
      else {
        // Up in its corner for the highest note, down for the lowest, between for the rest.
        const at = `${z.notes}:${kl}`, row = (tagged[at] = (tagged[at] || 0) + 1) - 1;
        const y = z.notes === "highest" ? ((127 - vh) / 127) * 100 : z.notes === "lowest" ? ((128 - vl) / 127) * 100 : ((127 - (vl + vh) / 2) / 127) * 100;
        const dy = z.notes === "highest" ? 4 + row * 20 : z.notes === "lowest" ? -23 - row * 20 : -9 + row * 20;
        this.rects.append(h("div", { class: "ztag", "aria-hidden": "true", "data-zone": i, style: `--part:${skPartColor(z.part)};left:calc(${(kl / 128) * 100}% + 5px);top:calc(${y}% + ${dy}px)`,
          text: `${this.voiceLabel(z.part)} · ${SK_ZONE_NOTES.find(([v]) => v === z.notes)[1]}` }));
      }
      rect.addEventListener("keydown", (e) => this.zoneKey(e, i));
      rect.addEventListener("focus", () => { if (this.sel !== i) { this.sel = i; this.syncSelection(); } });
      this.rects.append(rect);
      this.list.append(h("button", { type: "button", class: "zchip" + (i === this.sel ? " is-selected" : ""), role: "option", "aria-selected": String(i === this.sel), style: `--part:${skPartColor(z.part)}`,
        onclick: () => { this.sel = i; this.syncSelection(); } }, h("span", { class: "zswatch" }), this.zoneText(z, i)));
    });
    if (!zs.length) this.list.append(h("span", { class: "zempty", text: "No zones: no key plays any voice. Add one, or use Set up…" }));
    this.syncForm();
  }

  // A voice by its number and its patch's name: "1. Bass".
  voiceLabel(p) { return `${p + 1}. ${this.model.nameOf(p) || "Init"}`; }

  zoneText(z, i) {
    const [kl, kh] = z.key || [0, 127], [vl, vh] = z.vel || [1, 127];
    const bits = [this.voiceLabel(z.part), `${skKeyLabel(kl)}–${skKeyLabel(kh)}`];
    if (skZoneNotes(z) !== "all") bits.splice(1, 0, z.notes === "rest" ? "the rest" : `${z.notes} note`);
    if (vl > 1 || vh < 127) bits.push(`vel ${vl}–${vh}`);
    if (typeof z.channel === "number") bits.push(`ch ${z.channel + 1}`);
    if (z.transpose) bits.push(`${z.transpose > 0 ? "+" : ""}${z.transpose} st`);
    return bits.join(" · ");
  }

  // What the zone plays, in words.
  explain(z) {
    const v = this.model.nameOf(z.part) || "Init", [kl, kh] = z.key || [0, 127];
    const range = kl > 0 || kh < 127 ? ` between ${skKeyLabel(kl)} and ${skKeyLabel(kh)}` : "";
    if (skZoneNotes(z) === "all") return `${v} plays every key in this zone.`;
    if (z.notes === "rest") return `${v} plays the held keys that no Highest or Lowest zone is playing.`;
    return `${v} plays only the ${z.notes} key you hold${range}. ` + (z.held === "stay"
      ? "A note stays with it until you let that key go; only a new key can take over."
      : `Let it go and ${v} moves to the next ${z.notes} key still held.`);
  }

  // Which zone is selected changed (not the layout).
  syncSelection() {
    if (this.sel < 0) this.sel = this.defaultZone();   // there's always a zone selected, when there are zones
    this.rects.querySelectorAll(".zrect").forEach((r, i) => { r.classList.toggle("is-selected", i === this.sel); r.setAttribute("aria-selected", String(i === this.sel)); });
    this.list.querySelectorAll(".zchip").forEach((c, i) => { c.classList.toggle("is-selected", i === this.sel); c.setAttribute("aria-selected", String(i === this.sel)); });
    this.syncForm();
  }

  syncForm() {
    const z = this.l.zones[this.sel];
    this.form.hidden = this.who.hidden = !z;
    this.dupBtn.disabled = this.delBtn.disabled = !z;
    this.addZoneBtn.disabled = this.l.zones.length >= 64;
    if (!z) return;
    for (const f of Object.values(this.f)) {
      if (f.input) {
        if (document.activeElement !== f.input) f.input.value = f.get(z);
        if (f.out) f.out.textContent = f.note(f.get(z));
      } else {
        const want = f.options().map(([v, t]) => v + "\u0000" + t).join("\u0001");
        if (f.built !== want) {
          f.select.textContent = "";
          for (const [v, t] of f.options()) f.select.append(h("option", { value: v, text: t }));
          f.built = want;
        }
        f.select.value = f.get(z);
      }
    }
    this.notes.show(z);
    this.held.show(z);
    this.held.wrap.hidden = !skZoneOuter(z);
    this.whoText.textContent = this.explain(z);
    this.waitWrap.hidden = !this.l.zones.some((q) => skZoneNotes(q) !== "all");
    const wait = this.l.chordWait || 0;
    this.wait.textContent = "";
    for (const ms of [...new Set([0, 5, 10, 20, 30, 50, wait])].sort((a, b) => a - b)) this.wait.append(h("option", { value: ms, text: ms ? `${ms} ms` : "Off" }));
    this.wait.value = String(wait);
    const t = this.f.transpose;
    t.wrap.hidden = !z.transpose && document.activeElement !== t.input;
  }

  // ---- editing the layout --------------------------------------------------------------

  // fn changes a copy of the layout; quiet: don't toast (a slider drag).
  edit(fn, quiet) {
    const l = this.model.layout();
    fn(l);
    const warnings = this.model.setLayout(l);
    if (!quiet) for (const w of warnings) this.app.toast(w, "warn");
  }
  editZone(fn) {
    const i = this.sel;
    this.edit((l) => { if (l.zones[i]) { fn(l.zones[i]); this.cleanZone(l.zones[i]); } });
  }
  cleanZone(z) {
    for (const k of ["keyFade", "velFade"]) if (z[k] && !z[k][0] && !z[k][1]) delete z[k];
    if (!skZoneOuter(z)) delete z.held;
    for (const k of ["curve", "channel", "transpose", "gain", "notes", "held"]) if (z[k] === undefined) delete z[k];
  }
  newZone(part, extra = {}) { return { part, key: [0, 127], vel: [1, 127], ...extra }; }

  addZone() {
    const part = this.model.part;
    this.edit((l) => { l.zones.push(this.newZone(Math.min(part, l.parts.length - 1))); });
    this.sel = this.l.zones.length - 1;
    this.syncSelection();
  }
  duplicateZone() {
    const z = this.l.zones[this.sel];
    if (!z) return;
    this.edit((l) => { l.zones.push(JSON.parse(JSON.stringify(z))); });
    this.sel = this.l.zones.length - 1;
    this.syncSelection();
  }
  deleteZone() {
    const i = this.sel;
    if (!this.l.zones[i]) return;
    this.edit((l) => { l.zones.splice(i, 1); });
  }

  // Ready-made arrangements, each one step to undo.
  quickMenu() {
    const n = this.parts;
    const r = this.quickBtn.getBoundingClientRect();
    const set = (build, label) => ({ label, run: () => { this.sel = -1; this.edit((l) => { l.zones = build(l); }); } });
    const ks = skKeyswitches(this.model.info);
    const split = () => {
      // Equal slices of the keyboard, cut at Cs; never inside the keyswitches
      // (they reach every voice anyway): a cut there moves just above them.
      const cut = (c) => (ks && c > ks.lo && c <= ks.hi ? ks.hi + 1 : c);
      const cuts = Array.from({ length: n + 1 }, (_, i) => (i === 0 ? 0 : i === n ? 128 : cut(Math.round((i * 128) / n / 12) * 12)));
      return this.l.parts.map((_, p) => this.newZone(p, { key: [cuts[p], cuts[p + 1] - 1] }));
    };
    // Layers: each voice over the keys its preset covers (its default zone).
    const patches = this.model.multiSave().parts || [];
    const layers = () => this.l.parts.map((_, p) => skDefaultZone(this.model.info, (patches[p] || {}).patch, p));
    const channels = () => this.l.parts.map((_, p) => this.newZone(p, { channel: p }));
    const velocity = () => {
      const w = Math.floor(127 / n), fade = Math.min(12, Math.floor(w / 2));
      return this.l.parts.map((_, p) => this.newZone(p, {
        vel: [Math.max(1, p * w - (p ? fade : 0) + 1), p === n - 1 ? 127 : (p + 1) * w],
        velFade: [p ? fade : 0, p === n - 1 ? 0 : fade],
      }));
    };
    // By note: voice 1 has the lowest note and the last voice the highest, as a
    // split goes from low to high, met at middle C so that one note on its own
    // goes to one of them.
    const low = () => this.newZone(0, { key: [0, 59], notes: "lowest" }), high = () => this.newZone(n - 1, { key: [60, 127], notes: "highest" });
    const between = (extra) => Array.from({ length: n - 2 }, (_, i) => this.newZone(i + 1, extra));
    const byNote = n > 2 ? [
      set(() => [low(), ...between({ notes: "rest" }), high()], "By note: bass, pad and lead (lowest, the rest, highest)"),
      set(() => [low(), ...between({}), high()], "By note: doubled bass and lead (the pad plays every note)"),
    ] : n === 2 ? [
      set(() => [low(), this.newZone(1, { notes: "rest" })], "By note: bass and chords (lowest, the rest)"),
      set(() => [this.newZone(0, { notes: "rest" }), high()], "By note: chords and lead (the rest, highest)"),
      set(() => [this.newZone(0), high()], "By note: doubled lead (voice 1 plays every note)"),
    ] : [];
    this.app.menu(r.left, r.bottom + 4, [
      set(layers, "Layer: every voice over its keys"),
      set(split, "Split: a slice of the keyboard each"),
      set(velocity, "Velocity layers: soft to hard, crossfaded"),
      set(channels, "One MIDI channel per voice"),
      ...(byNote.length ? [null, ...byNote] : []),
    ]);
  }

  // ---- the map: dragging zones ------------------------------------------------------------

  geometry() {
    const r = this.rects.getBoundingClientRect();
    return { r, kw: r.width / 128, vh: r.height / 127 };
  }
  keyAt(e, g) { return Math.max(0, Math.min(127, Math.floor((e.clientX - g.r.left) / g.kw))); }
  velAt(e, g) { return Math.max(1, Math.min(127, 127 - Math.floor((e.clientY - g.r.top) / g.vh))); }

  // What part of a zone's rectangle the pointer is on.
  hit(e, rectEl) {
    const b = rectEl.getBoundingClientRect(), edge = 7;
    const l = e.clientX - b.left < edge, r = b.right - e.clientX < edge, t = e.clientY - b.top < edge, bt = b.bottom - e.clientY < edge;
    return { l, r, t, b: bt, move: !(l || r || t || bt) };
  }
  cursorFor(hh) {
    if (!hh) return "";
    if ((hh.l || hh.r) && (hh.t || hh.b)) return (hh.l && hh.t) || (hh.r && hh.b) ? "nwse-resize" : "nesw-resize";
    if (hh.l || hh.r) return "ew-resize";
    if (hh.t || hh.b) return "ns-resize";
    return "grab";
  }

  mapDown(e) {
    const tag = e.target.closest(".ztag");
    const el = tag ? this.rects.querySelector(`.zrect[data-zone="${tag.dataset.zone}"]`) : e.target.closest(".zrect");
    if (!el || e.button !== 0) { if (!el) { this.sel = -1; this.syncSelection(); } return; }
    const i = Number(el.dataset.zone);
    this.sel = i;
    this.syncSelection();
    const g = this.geometry();
    this.drag = { i, hit: tag ? { move: true } : this.hit(e, el), k0: this.keyAt(e, g), v0: this.velAt(e, g), z0: JSON.parse(JSON.stringify(this.l.zones[i])) };
    this.map.setPointerCapture(e.pointerId);
    if (this.model.history) this.model.history.begin("zone");
    e.preventDefault();
  }
  mapMove(e) {
    const g = this.geometry();
    if (!this.drag) {
      const el = e.target.closest && e.target.closest(".zrect");
      this.map.style.cursor = el ? this.cursorFor(this.hit(e, el)) : "";
      return;
    }
    const { i, hit, k0, v0, z0 } = this.drag;
    const k = this.keyAt(e, g), v = this.velAt(e, g);
    const z = JSON.parse(JSON.stringify(z0));
    let [kl, kh] = z0.key, [vl, vh] = z0.vel;
    if (hit.move) {
      const dk = Math.max(-kl, Math.min(127 - kh, k - k0)), dv = Math.max(1 - vl, Math.min(127 - vh, v - v0));
      kl += dk; kh += dk; vl += dv; vh += dv;
    } else {
      if (hit.l) kl = Math.min(k, kh);
      if (hit.r) kh = Math.max(k, kl);
      if (hit.t) vh = Math.max(v, vl);
      if (hit.b) vl = Math.min(v, vh);
    }
    z.key = [kl, kh];
    z.vel = [vl, vh];
    if (JSON.stringify(z.key) === JSON.stringify(this.l.zones[i].key) && JSON.stringify(z.vel) === JSON.stringify(this.l.zones[i].vel)) return;
    this.edit((l) => { l.zones[i] = z; }, true);
  }
  mapUp(e) {
    if (!this.drag) return;
    this.drag = null;
    try { this.map.releasePointerCapture(e.pointerId); } catch { /* already released */ }
    if (this.model.history) this.model.history.end("zone");
  }

  // Arrows nudge: left/right move in keys, up/down in velocity; Shift resizes.
  zoneKey(e, i) {
    const dir = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, 1], ArrowDown: [0, -1] }[e.key];
    if (e.key === "Delete" || e.key === "Backspace") { e.preventDefault(); this.sel = i; this.deleteZone(); return; }
    if (!dir) return;
    e.preventDefault();
    const step = e.altKey ? 12 : 1;
    this.edit((l) => {
      const z = l.zones[i];
      let [kl, kh] = z.key, [vl, vh] = z.vel;
      const dk = dir[0] * step, dv = dir[1] * step;
      if (e.shiftKey) {
        kh = Math.max(kl, Math.min(127, kh + dk));
        vh = Math.max(vl, Math.min(127, vh + dv));
      } else {
        const sk = Math.max(-kl, Math.min(127 - kh, dk)), sv = Math.max(1 - vl, Math.min(127 - vh, dv));
        kl += sk; kh += sk; vl += sv; vh += sv;
      }
      z.key = [kl, kh];
      z.vel = [vl, vh];
    }, true);
    const el = this.rects.querySelector(`.zrect[data-zone="${i}"]`);
    if (el) el.focus();
  }
}
