// Builds the panel of sections from ui/layout.json, or automatically from
// parameter groups when a synth has no layout.

const KIT_PANELS = {
  voices: { title: "Voicing", controls: [
    ["voiceMode", "Mode"], ["glide", "Glide"], ["unison", "Unison"], ["unisonDetune", "Detune"],
    ["unisonSpread", "Spread"], ["bendRange", "Bend"],
    ["sk.halfPedal", "Half pedal", "For a continuous sustain pedal: part way down, notes you let go of fade slowly instead of stopping or ringing on, like a piano's dampers. Off: the pedal is simply down past half way. On/off pedals work the same either way."]] },
  master: { title: "Output", controls: [["master", "Level"], ["sk.pan", "Pan"], ["sk.transpose", "Transpose"],
    { type: "scale" }, ["sk.interval", "Interval", "Moves every note this many steps along the Scale (2 is a 3rd above, major or minor as the scale has it there). With no scale, a step is a semitone. In a multi, a voice without a scale counts in the multi's."],
    ["sk.counter", "Counter", "Plays a second line against your keys instead of the keys themselves, always in tune with them (3rds, 5ths, 6ths, octaves, 10ths) and never in parallel 5ths or octaves. Below plays as a bass: it brings phrases home to the key's root and favours I, IV and V on strong beats. Above plays as a voice over the tune, mostly in 3rds and 6ths. Melody turns it round: play a bass and it plays a tune over it, in runs to a high point and home to the key's root (Transpose +12 puts it where a melody sits). It counts in the Scale, else the multi's key. Follows one line best; layer it over another voice in a multi to hear both."],
    ["sk.a4", "A4"],
    ["sk.echo", "Echo", "Plays your keys again this long after, in time with the tempo. Without Dry only the echoes play."],
    ["sk.echoRepeats", "Repeats"], ["sk.echoDecay", "Decay", "Each repeat this much quieter than the one before."],
    ["sk.echoDry", "Dry", "Also plays the key at once."], ["sk.echoClimb", "Climb", "Each repeat another Interval further."]] },
  // The arpeggiator (features.arp, API.md §4b).
  arp: { title: "Arp / Sequencer", feature: "arp.on",
    info: "Arp plays the keys you hold one after another, locked to the tempo. Sequencer lets each key play as usual and adds its own copy of the pattern below: notes at intervals from that key. Latch keeps it going after you let go; the next key you press starts afresh.",
    // Each mode shows only its own controls.
    show: {
      "arp.mode": (m) => Math.round(m.get("arp.on")) === 1, "arp.octaves": (m) => Math.round(m.get("arp.on")) === 1, "arp.sync": (m) => Math.round(m.get("arp.on")) === 1,
      "arp.rows": (m) => Math.round(m.get("arp.on")) === 2, "arp.seqSync": (m) => Math.round(m.get("arp.on")) === 2,
      "arp.keyOn": (m) => Math.round(m.get("arp.on")) === 2,
      "arp.keyLevel": (m) => Math.round(m.get("arp.on")) === 2, "arp.seqLevel": (m) => Math.round(m.get("arp.on")) === 2,
      "arp.quantize": (m) => Math.round(m.get("arp.on")) === 2 && Math.round(m.get("arp.seqSync")) === 1,
      "arp.quantizeTo": (m) => Math.round(m.get("arp.on")) === 2 && Math.round(m.get("arp.seqSync")) === 1 && m.get("arp.quantize") >= 0.5,
      "arp.evolve": (m) => Math.round(m.get("arp.on")) === 2 || (Math.round(m.get("arp.on")) === 1 && Math.round(m.get("arp.mode")) === 7),
    },
    controls: [
    ["arp.on", "Type"], ["arp.mode", "Mode"], ["arp.rows", "Rows",
      "What the pattern's rows count from each key you play. Semitones, or steps along the Scale (the voice's, else the multi's), so every key's sequence stays in it."],
    ["arp.rate", "Rate"], ["arp.octaves", "Octaves"], ["arp.gate", "Gate",
      "Each note's length, as a share of a step. Over 100% notes overlap (in Mono or Legato voice mode they glide)."],
    ["arp.swing", "Swing", "Delays every other step. At 100% the late steps sit a third of a step behind: a triplet feel."],
    ["arp.latch", "Latch"], ["arp.sync", "Sync", "Grid: steps fall on the song's grid. Key: steps count from the first key of a phrase."],
    ["arp.seqSync", "Sync", "Key: each key's sequence starts from step 1 when you press it. Grid: it joins the pattern where the song's grid is, so every key's sequence lines up."],
    ["arp.quantize", "Quantize", "With Key sync: each key's sequence locks to the nearest increment (Quantize to). Press a little early and it waits for it; a little late and step 1 plays at once, with the steps after it back on the grid. The key itself always sounds as you press it."],
    ["arp.quantizeTo", "To"],
    ["arp.velMode", "Velocity"], ["arp.velFixed", "Fixed vel."],
    ["arp.evolve", "Evolve", "Each time the pattern comes round, a note or two changes (a step up or down, a little earlier or later, left out, louder or softer), so it evolves while staying recognisable. Each phrase (each key, in Sequencer) starts from the pattern as drawn."],
    ["arp.keyOn", "Key sound", "Whether you hear the key you hold. Off, it only starts its sequence."],
    ["arp.keyLevel", "Key level", "The keys you play, while the sequencer is on. The synth's master level applies to both."],
    ["arp.seqLevel", "Seq level", "The notes the sequencer adds."]] },
  arpEnv: { title: "Note envelope", feature: "arp.on", env: ["arp.attack", "arp.decay", "arp.sustain", "arp.release"],
    info: "An envelope for each note the arpeggiator or sequencer plays. Multiply puts it on top of the synth's own envelope; Replace uses it instead of the kit's amp envelope (a synth that shapes its own attack keeps that, so Replace may not line up with every synth). Crossfade has no attack or release shape: each note fades in as the one before fades out, with equal-power curves; the same pitch twice in a row just carries on.",
    show: {
      "arp.attack": (m) => Math.round(m.get("arp.envMode")) === 1 || Math.round(m.get("arp.envMode")) === 2, "arp.decay": (m) => Math.round(m.get("arp.envMode")) === 1 || Math.round(m.get("arp.envMode")) === 2,
      "arp.sustain": (m) => Math.round(m.get("arp.envMode")) === 1 || Math.round(m.get("arp.envMode")) === 2, "arp.release": (m) => Math.round(m.get("arp.envMode")) === 1 || Math.round(m.get("arp.envMode")) === 2,
      "arp.xfade": (m) => Math.round(m.get("arp.envMode")) === 3, envPreview: (m) => Math.round(m.get("arp.envMode")) === 1 || Math.round(m.get("arp.envMode")) === 2,
    },
    controls: [["arp.envMode", "Mode"], ["arp.attack", "Attack"], ["arp.decay", "Decay"], ["arp.sustain", "Sustain"], ["arp.release", "Release"],
      ["arp.xfade", "Crossfade", "How long each fade takes, as a share of a step. At 100% one note dissolves into the next across the whole step."]] },
  arpPhrase: { title: "Phrase envelope", feature: "arp.on", env: ["arp.phraseAttack", "arp.phraseDecay", "arp.phraseSustain", "arp.phraseRelease"],
    info: "The volume of what the arpeggiator or sequencer plays (the keys themselves don't follow it). It starts with a key and releases when you let go; the notes keep playing through the release, so they fade out instead of stopping. In Sequencer, each key has its own.",
    controls: [["arp.phraseAttack", "Attack"], ["arp.phraseDecay", "Decay"], ["arp.phraseSustain", "Sustain"], ["arp.phraseRelease", "Release"]] },
};

function envPanel(n, model) {
  const amp = n === 1 && model.info.synth.ampEnv;
  return {
    title: amp ? "Amp envelope" : `Envelope ${n}`,
    env: ["attack", "decay", "sustain", "release"].map((s) => `env${n}.${s}`),
    controls: ["attack", "decay", "sustain", "release", "velocity"].map((s) => [`env${n}.${s}`, s[0].toUpperCase() + s.slice(1)])
      .concat([[`env${n}.relVel`, "Rel. vel.", "Release velocity: how much the speed you let go of a key changes the release. Above 0, a quick key-up shortens it and a gentle one lengthens it; below 0, the other way round. Keyboards without release velocity send a middle value, which changes nothing."]]),
  };
}

// Small drawing of an ADSR's shape, redrawn as its knobs move.
class EnvPreview {
  constructor(model, ids) {
    this.model = model;
    this.ids = ids;   // attack, decay, sustain, release
    this.path = svg("path", { class: "env-line" });
    this.fill = svg("path", { class: "env-fill" });
    this.root = svg("svg", { class: "env-preview", viewBox: "0 0 200 60", preserveAspectRatio: "none", "aria-hidden": "true" });
    this.root.append(this.fill, this.path);
    for (const id of this.ids) model.on(id, () => this.draw());
    this.draw();
  }
  draw() {
    const [a, d, s, r] = this.ids.map((id) => this.model.get(id));
    // Times on a soft log scale so short and long envelopes both read well.
    const w = (t) => Math.log1p(t * 40);
    const hold = 0.6;
    const total = w(a) + w(d) + hold + w(r);
    const sx = 196 / total, top = 6, bottom = 56, y = (v) => bottom - v * (bottom - top);
    let x = 2;
    const pts = [[x, bottom]];
    x += w(a) * sx; pts.push([x, y(1)]);
    x += w(d) * sx; pts.push([x, y(s)]);
    x += hold * sx; pts.push([x, y(s)]);
    x += w(r) * sx; pts.push([x, bottom]);
    const line = pts.map((p, i) => (i ? "L" : "M") + p[0].toFixed(1) + " " + p[1].toFixed(1)).join(" ");
    this.path.setAttribute("d", line);
    this.fill.setAttribute("d", line + " Z");
  }
}

// Opens whatever tab or collapsed panel is hiding an element, so it can be
// shown (e.g. the matrix after Modulate…).
function skReveal(el) {
  const chain = [];
  for (let n = el; n; n = n.parentElement) if (n.skReveal) chain.push(n.skReveal);
  for (const fn of chain.reverse()) fn();
}

const SK_CHEVRON = () => {
  const s = svg("svg", { class: "panel-chevron", viewBox: "0 0 12 12", "aria-hidden": "true" });
  s.append(svg("path", { d: "M3 4.5 6 7.5 9 4.5" }));
  return s;
};

const SK_POWER = () => {
  const s = svg("svg", { class: "power-icon", viewBox: "0 0 16 16", "aria-hidden": "true" });
  s.append(svg("path", { d: "M5 4.2A5 5 0 1 0 11 4.2", fill: "none", stroke: "currentColor", "stroke-width": 1.6, "stroke-linecap": "round" }),
    svg("path", { d: "M8 2v6", stroke: "currentColor", "stroke-width": 1.6, "stroke-linecap": "round" }));
  return s;
};

class Panels {
  constructor(app) {
    this.app = app;
    this.model = app.model;
    this.problems = [];
    this.placed = new Set();
    this.ids = 0;
    this.advSwitches = [];   // every panel's Advanced switch (Alt-click flips them all)
    this.root = h("div", { class: "panels" });
  }

  build(layout) {
    // Info text for parameters wherever they appear (kit panels included).
    const info = layout && layout.paramInfo;
    this.app.paramInfo = info && typeof info === "object" ? info : {};
    for (const id of Object.keys(this.app.paramInfo)) if (!this.model.param(id)) this.problems.push(`layout.json has paramInfo for "${id}", which isn't a parameter.`);
    // When parameters' controls are greyed out (controls.js, SkEnable).
    if (layout && this.app.enable) this.app.enable.load(layout.enabledWhen, this.problems);
    // Which tabs were showing and which panels were folded, per synth.
    this.storeKey = `synthkit:${this.model.info.synth.id}:ui`;
    this.ui = skStore.get(this.storeKey, {}) || {};
    this.blocks(layout && Array.isArray(layout.sections) ? layout.sections : this.autoSections(), this.root);
    // Anything the layout forgot still gets a place, so no parameter is unreachable.
    const rest = this.model.params.filter((p) => !p.hidden && !p.kit && !this.placed.has(p.id));
    if (rest.length) this.root.append(this.section({ title: "More", controls: rest.map((p) => ({ param: p.id })) }));
    // synth.json's "scale": "full": the scale editor is always on the page.
    if (this.model.info.synth.scale === "full" && !this.placed.has("sk.scaleSlot")) this.root.append(this.section({ kit: "scale" }));
    return this.root;
  }

  remember(key, value) {
    this.ui[key] = value;
    skStore.set(this.storeKey, this.ui);
  }

  autoSections() {
    const groups = new Map();
    for (const p of this.model.params) {
      if (p.hidden || p.kit) continue;
      const g = p.group || "Sound";
      if (!groups.has(g)) groups.set(g, []);
      groups.get(g).push({ param: p.id });
    }
    const out = [...groups].map(([title, controls]) => ({ title, controls }));
    out.push({ kit: "voices" });
    if (this.model.param("arp.on")) out.push({ kit: "arp" }, { kit: "arpPattern" }, { kit: "arpEnv" }, { kit: "arpPhrase" });
    for (let n = 1; n <= this.model.info.synth.standardEnvelopes; n++) out.push({ kit: "env" + n });
    const lfos = [], shapes = [];
    for (let n = 1; n <= this.model.mod.lfos; n++) lfos.push({ kit: "lfo" + n });
    for (let n = 1; n <= this.model.mod.shapes; n++) shapes.push({ kit: "shape" + n });
    // LFOs and shapes together make a long page: give each kind a tab.
    if (lfos.length && shapes.length) {
      out.push({ tabs: [
        { title: lfos.length > 1 ? "LFOs" : "LFO", sections: lfos },
        { title: shapes.length > 1 ? "Shapes" : "Shape", sections: shapes }] });
    } else out.push(...lfos, ...shapes);
    if (this.model.mod.slots) out.push({ kit: "modMatrix" });
    if (!this.app.rackOn) out.push({ kit: "master" });
    return out;
  }

  blocks(list, into) {
    for (const spec of list) {
      const el = this.block(spec);
      if (el) into.append(el);
    }
  }

  // One entry of "sections": a panel, a row of tabs, or an accordion.
  block(spec, collapsible = false) {
    if (!spec || typeof spec !== "object") { this.problems.push(`layout.json has a section that isn't an object: ${JSON.stringify(spec)}.`); return null; }
    if ("tabs" in spec) return this.tabs(spec);
    if ("accordion" in spec) return this.accordion(spec);
    const el = this.section(spec);
    if (el) this.decorate(el, el.skKitInfo && !("info" in spec) ? { ...spec, info: el.skKitInfo } : spec, collapsible);
    return el;
  }

  // Info icon and folding for a panel (the kit's own panels included).
  decorate(sec, spec, collapsible) {
    const title = sec.querySelector(":scope > .panel-title");
    if (!title) return;
    if (spec.title && !title.textContent) title.textContent = spec.title;
    const text = title.textContent;
    if (collapsible || typeof spec.collapsed === "boolean") {
      if (!text) this.problems.push("A collapsible panel in layout.json needs a title to click.");
      const body = h("div", { class: "panel-body", id: `sk-panel-${++this.ids}` });
      while (title.nextSibling) body.append(title.nextSibling);
      sec.append(body);
      const btn = h("button", { type: "button", class: "panel-toggle", "aria-controls": body.id }, SK_CHEVRON(), h("span", { text }));
      title.textContent = "";
      title.append(btn);
      sec.classList.add("is-collapsible");
      const key = "open:" + (spec.id || spec.kit || text);
      sec.skOpen = (open, save) => {
        body.hidden = !open;
        sec.classList.toggle("is-collapsed", !open);
        btn.setAttribute("aria-expanded", String(open));
        if (save) this.remember(key, open);
        if (open && save && sec.skSiblings) for (const o of sec.skSiblings) if (o !== sec && !o.querySelector(":scope > .panel-body").hidden) o.skOpen(false, true);
      };
      sec.skReveal = () => { if (body.hidden) sec.skOpen(true, true); };
      btn.addEventListener("click", () => sec.skOpen(body.hidden, true));
      // The whole title row folds it (the button is there for the keyboard).
      title.addEventListener("click", (e) => { if (!e.target.closest(".panel-toggle, .info-btn, .reset-btn, .adv-btn")) sec.skOpen(body.hidden, true); });
      sec.skOpen(typeof this.ui[key] === "boolean" ? this.ui[key] : spec.collapsed !== true, false);
    }
    if (spec.info) title.append(skInfoButton(spec.info, text));
    if (spec.power !== undefined) this.power(sec, title, spec.power, text);
    if (spec.advanced !== undefined) this.advanced(sec, title, spec, text);
    // A button that puts the panel's controls back (reset.js); "reset": false leaves it out.
    if (spec.reset !== false && this.app.resets) {
      const g = this.groupOf(sec);
      if (g.params.length || g.shapes || g.routes || g.custom) title.append(this.app.resets.button(text, g));
    }
  }

  // "power": a toggle parameter that turns the panel's effect on and off
  // (API.md §9): a ⏻ before its title; off, the panel's controls are greyed
  // and the panel dims. The panel's ↺ covers it too.
  power(sec, title, id, text) {
    const p = this.model.param(id);
    if (!p) { this.problems.push(`layout.json: the "${text}" panel's power "${id}" isn't a parameter.`); return; }
    this.placed.add(p.id);
    const name = text || p.name;
    const btn = h("button", { type: "button", class: "power-btn", "data-param": p.id, "aria-label": `${name} on`, role: "switch",
      onclick: (e) => { e.stopPropagation(); this.model.set(p.id, this.model.get(p.id) >= 0.5 ? 0 : 1, "ui"); } }, SK_POWER());
    btn.addEventListener("keydown", (e) => e.stopPropagation());
    title.prepend(btn);
    const ids = [...sec.querySelectorAll(".controls [data-param]")].map((el) => el.dataset.param).filter((x) => x !== p.id);
    if (this.app.enable) for (const c of ids) this.app.enable.setPower(c, p.id, `Turn on ${name} to use this.`);
    const show = () => {
      const on = this.model.get(p.id) >= 0.5;
      btn.setAttribute("aria-checked", String(on));
      btn.title = `${name} is ${on ? "on" : "off"}: click to turn it ${on ? "off" : "on"}`;
      sec.classList.toggle("is-off", !on);
    };
    this.model.on(p.id, show);
    show();
  }

  // "advanced": parameters of the panel that stay out of sight until its
  // Advanced switch is on (API.md §9). They move to a row of their own under
  // the others, in the panel's order, so the basic controls never shift. The
  // switch shows a dot while a hidden one differs from where ↺ would take it.
  advanced(sec, title, spec, text) {
    const where = `the "${text || spec.kit}" panel's "advanced"`;
    const list = spec.advanced;
    if (!Array.isArray(list) || list.some((id) => typeof id !== "string")) { this.problems.push(`layout.json: ${where} should be a list of parameter IDs.`); return; }
    if (!list.length) return;
    const want = new Set(list), found = new Set(), moved = [];
    let first = null;
    for (const el of sec.querySelectorAll(".controls > [data-param], .controls > [data-params]")) {
      const ids = el.dataset.param ? [el.dataset.param] : el.dataset.params.split(" ");
      if (!ids.some((id) => want.has(id))) continue;
      for (const id of ids) found.add(id);
      first = first || el.parentElement;
      moved.push(el);
    }
    for (const id of want) {
      if (found.has(id)) continue;
      if (id === spec.power) this.problems.push(`layout.json: ${where} lists "${id}", its power switch, which stays in the title.`);
      else if (this.model.param(id)) this.problems.push(`layout.json: ${where} lists "${id}", which isn't a control in that panel.`);
      // Kit params only exist for some feature combinations; skip those quietly.
      else if (!/^(voiceMode|glide|unison|unisonDetune|unisonSpread)$/.test(id)) this.problems.push(`layout.json: ${where} lists "${id}", which isn't a parameter.`);
    }
    if (!moved.length) return;
    if (!first.children.length) this.problems.push(`layout.json: every control in ${where.replace(/'s "advanced"$/, "")} is advanced, so it shows none until its switch is on.`);
    const row = h("div", { class: "controls" });
    row.append(...moved);
    const wrap = h("div", { class: "panel-advanced", id: `sk-adv-${++this.ids}` },
      h("div", { class: "panel-advanced-rule", "aria-hidden": "true" }, h("span", { text: "Advanced" })), row);
    if (first.children.length) first.after(wrap); else first.replaceWith(wrap);
    const dot = h("span", { class: "adv-dot" });
    const btn = h("button", { type: "button", class: "adv-btn", role: "switch", "aria-controls": wrap.id },
      h("span", { class: "adv-label", text: "Advanced" }), h("span", { class: "adv-track", "aria-hidden": "true" }, h("span", { class: "adv-thumb" }), dot));
    title.append(btn);
    const name = text || "this panel";
    const ids = [...found].filter((id) => this.model.param(id));
    const labelOf = (id) => {
      const el = moved.find((m) => m.dataset.param === id);
      const l = el && el.querySelector(".ctl-label");
      return (l && l.textContent.trim()) || this.model.param(id).name;
    };
    const key = "adv:" + (spec.id || spec.kit || text);
    let open = this.ui[key] === true;
    const show = () => {
      wrap.hidden = !open;
      btn.setAttribute("aria-checked", String(open));
      sec.classList.toggle("is-advanced", open);
      const changed = open || !this.app.resets ? [] : this.app.resets.changedParams(ids);
      btn.classList.toggle("has-changes", changed.length > 0);
      const n = moved.length;
      btn.title = changed.length
        ? `${changed.length === 1 ? "A hidden control differs" : `${changed.length} hidden controls differ`} from ${this.app.resets.savedState() ? "the preset" : "the defaults"}: ${changed.map(labelOf).join(", ")}`
        : open ? `Hide ${name}'s advanced controls` : `Show ${n} more control${n === 1 ? "" : "s"} in ${name}`;
      btn.setAttribute("aria-label", `${name}: advanced controls`);
    };
    const set = (v, save) => { open = v; show(); if (save) this.remember(key, v); };
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      // Alt-click: every panel's switch the same way as this one now goes.
      const to = !open;
      if (e.altKey) for (const s of this.advSwitches) s(to);
      else set(!open, true);
    });
    // Letters and Space on the switch aren't notes; Ctrl/⌘ shortcuts still work.
    btn.addEventListener("keydown", (e) => { if (!e.ctrlKey && !e.metaKey) e.stopPropagation(); });
    this.advSwitches.push((v) => set(v, true));
    // Opened by whatever needs to show a control in it (skReveal).
    wrap.skReveal = () => { if (!open) set(true, true); };
    show();
    if (this.app.resets) this.app.resets.watch(() => {
      if (!btn.isConnected && btn.skMounted) return false;
      if (btn.isConnected) btn.skMounted = true;
      show();
      return true;
    });
  }

  // What a panel's reset button covers: the parameters of its controls, and
  // whatever else a kit panel says it holds (sec.skGroup).
  groupOf(sec) {
    const params = [];
    for (const el of sec.querySelectorAll("[data-param], [data-params]")) {
      if (el.dataset.param) params.push(el.dataset.param);
      if (el.dataset.params) params.push(...el.dataset.params.split(" "));
    }
    const extra = sec.skGroup || {};
    return { ...extra, params: [...new Set(params.concat(extra.params || []))].filter((id) => this.model.param(id)) };
  }

  // { "accordion": [ sections… ], "single": true }: panels stacked in one
  // column, each folding at its title; "single" keeps one open at a time.
  accordion(spec) {
    if (!Array.isArray(spec.accordion)) { this.problems.push(`"accordion" in layout.json should be a list of sections.`); return null; }
    const wrap = h("div", { class: "accordion" + (spec.wide ? " is-wide" : "") });
    const items = [];
    for (const item of spec.accordion) {
      if (item && ("tabs" in item || "accordion" in item)) { this.problems.push("An accordion in layout.json holds panels, not tabs or other accordions."); continue; }
      const el = this.block(item, true);
      if (el) { wrap.append(el); if (el.skOpen) items.push(el); }
    }
    if (!wrap.children.length) return null;
    if (spec.single) {
      let seen = false;
      for (const el of items) {
        el.skSiblings = items;
        const open = !el.querySelector(":scope > .panel-body").hidden;
        if (open && seen) el.skOpen(false, false);
        seen = seen || open;
      }
    }
    return wrap;
  }

  // { "tabs": [ { "title": "…", "sections": [ … ] }, … ] }: one tab's
  // sections show at a time. Takes a full row.
  tabs(spec) {
    if (!Array.isArray(spec.tabs)) { this.problems.push(`"tabs" in layout.json should be a list of { "title", "sections" }.`); return null; }
    const wrap = h("div", { class: "tabs" });
    const list = h("div", { class: "tab-list", role: "tablist", "aria-label": spec.title || "Sections" });
    const buttons = [], panes = [];
    for (const t of spec.tabs) {
      if (!t || !t.title || !Array.isArray(t.sections)) { this.problems.push(`Each tab in layout.json needs a "title" and a list of "sections" (got ${JSON.stringify(t)}).`); continue; }
      const id = ++this.ids;
      const pane = h("div", { class: "tab-pane panels", role: "tabpanel", id: `sk-tabpane-${id}`, "aria-labelledby": `sk-tab-${id}` });
      this.blocks(t.sections, pane);
      if (!pane.children.length) continue;   // e.g. only panels this synth doesn't enable
      const i = buttons.length;
      const b = h("button", { type: "button", class: "tab", role: "tab", id: `sk-tab-${id}`, "aria-controls": pane.id, text: t.title });
      b.addEventListener("click", () => select(i, true));
      buttons.push(b);
      panes.push(pane);
      pane.skReveal = () => select(i, true);
    }
    if (!panes.length) return null;
    const key = "tab:" + (spec.id || spec.title || spec.tabs.map((t) => t && t.title).join("|"));
    const select = (i, save) => {
      buttons.forEach((b, j) => {
        b.setAttribute("aria-selected", String(j === i));
        b.tabIndex = j === i ? 0 : -1;
        panes[j].hidden = j !== i;
      });
      if (save) this.remember(key, buttons[i].textContent);
    };
    list.addEventListener("keydown", (e) => {
      const at = buttons.indexOf(document.activeElement);
      if (at < 0) return;
      const to = { ArrowRight: at + 1, ArrowLeft: at - 1, Home: 0, End: buttons.length - 1 }[e.key];
      if (to === undefined) return;
      e.preventDefault();
      e.stopPropagation();
      const n = (to + buttons.length) % buttons.length;
      select(n, true);
      buttons[n].focus();
    });
    list.append(...buttons);
    wrap.append(list, ...panes);
    const stored = buttons.findIndex((b) => b.textContent === this.ui[key]);
    select(stored >= 0 ? stored : 0, false);
    return wrap;
  }

  section(spec) {
    let s = spec;
    const lfo = spec.kit && /^lfo(\d+)$/.exec(spec.kit);
    if (lfo) return Number(lfo[1]) <= this.model.mod.lfos ? new LfoPanel(this.app, Number(lfo[1])).root : this.missing(spec.kit);
    const shape = spec.kit && /^shape(\d+)$/.exec(spec.kit);
    if (shape) return Number(shape[1]) <= this.model.mod.shapes ? new ShapePanel(this.app, Number(shape[1]), spec.title).root : this.missing(spec.kit);
    if (spec.kit === "arpPattern") return this.model.param("arp.pattern") ? new ArpPatternPanel(this.app, spec.title).root : this.missing(spec.kit);
    if (spec.kit === "scale") {
      if (!this.model.param("sk.scaleSlot")) return this.missing(spec.kit);
      this.placed.add("sk.scaleSlot");
      return new ScalePanel(this.app, spec.title).root;
    }
    if (spec.kit === "modMatrix") {
      if (!this.model.mod.slots) return this.missing(spec.kit);
      this.app.matrix = new MatrixPanel(this.app);
      return this.app.matrix.root;
    }
    // The rack's voice strips have the Output panel's controls (rack.js).
    if (spec.kit === "master" && this.app.rackOn) return null;
    if (spec.kit) {
      const m = /^env(\d+)$/.exec(spec.kit);
      if (m) s = envPanel(Number(m[1]), this.model);
      else if (KIT_PANELS[spec.kit]) s = KIT_PANELS[spec.kit];
      else return this.missing(spec.kit);
      if (s.feature && !this.model.param(s.feature)) return this.missing(spec.kit);
      s = { ...s, title: spec.title || s.title, wide: spec.wide, controls: s.controls.map((c) => (Array.isArray(c) ? (c[2] ? { param: c[0], label: c[1], info: c[2] } : { param: c[0], label: c[1] }) : c)) };
    }
    const controls = h("div", { class: "controls" });
    for (const c of s.controls || []) {
      const el = this.control(c);
      if (el) controls.append(el);
    }
    if (!controls.children.length) return null;
    const sec = h("section", { class: "panel" + (s.wide ? " is-wide" : "") },
      h("h2", { class: "panel-title", text: s.title || "" }));
    const preview = s.env ? new EnvPreview(this.model, s.env).root : null;
    if (preview) sec.append(preview);
    if (spec.kit && s.info) sec.skKitInfo = s.info;   // a kit panel's own ⓘ text, unless the layout gives one
    sec.append(controls);
    if (s.show) {
      // Controls that only apply in some modes come and go with them.
      const update = () => {
        for (const [id, fn] of Object.entries(s.show)) {
          const el = id === "envPreview" ? preview : sec.querySelector(`.controls [data-param="${id}"]`);
          if (el) el.hidden = !fn(this.model);
        }
      };
      for (const id of ["arp.on", "arp.mode", "arp.envMode", "arp.seqSync", "arp.quantize"]) if (this.model.param(id)) this.model.on(id, update);
      update();
    }
    return sec;
  }

  missing(kit) {
    this.problems.push(`layout.json asks for the "${kit}" panel, but synth.json doesn't enable that feature.`);
    return null;
  }

  control(c) {
    // The kit's EQ (eq.js, API.md §8c): a curve and knobs over parameters
    // named after "prefix" (eq.hp, eq.low.freq…).
    if (c.type === "eq") {
      const v = new EqView(this.app, typeof c.prefix === "string" ? c.prefix : "eq.");
      const ids = v.ids();
      if (!ids.length) { this.problems.push(`An eq control found no parameters named "${c.prefix || "eq."}hp", "…low.freq" and so on (API.md §8c).`); return null; }
      for (const id of ids) this.placed.add(id);
      return v.root;
    }
    // The Scale control (scales.js, API.md §4c).
    if (c.type === "scale") return this.model.param("sk.scaleSlot") ? new ScaleField(this.app, skPatchScales(this.model)).el : null;
    if (c.type === "xy") {
      const [a, b] = (c.params || []).map((id) => this.model.param(id));
      if (!a || !b) { this.problems.push(`An xy control needs two known params (got ${JSON.stringify(c.params)}).`); return null; }
      this.placed.add(a.id); this.placed.add(b.id);
      const pad = new XYPad(this.app, a, b, c).root;
      pad.dataset.params = `${a.id} ${b.id}`;
      return pad;
    }
    if (c.type && this.app.widgets.has(c.type)) {
      const el = this.app.customWidget(c);
      const ids = [c.param, ...(Array.isArray(c.params) ? c.params : [])].filter((id) => typeof id === "string" && this.model.param(id));
      if (el && ids.length && !el.dataset.param) el.dataset.params = ids.join(" ");
      return el;
    }
    const p = this.model.param(c.param);
    if (!p) {
      // Kit params only exist for some feature combinations; skip those quietly.
      if (!/^(voiceMode|glide|unison|unisonDetune|unisonSpread)$/.test(c.param)) this.problems.push(`layout.json mentions "${c.param}", which isn't a parameter.`);
      return null;
    }
    this.placed.add(p.id);
    const ctl = makeControl(this.app, p, c);
    if (!ctl) { this.problems.push(`Unknown control type "${c.type}" for ${c.param}.`); return null; }
    this.app.controls.push(ctl);
    return ctl.root;
  }
}
