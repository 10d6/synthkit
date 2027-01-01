// Boot and glue: header (presets, tempo, MIDI, output), panels, keyboard,
// toasts and menus.

const START_TEXT = "Sound is off. Click here, or anywhere, to start it.";

class App {
  constructor(model, wasmBytes, layout, packInfo) {
    this.model = model;
    this.wasm = wasmBytes;
    this.layout = layout || {};
    this.host = skHost;          // set when running inside the plugin
    // The sample pack (API.md §5c), loading from now on. (A failure is told
    // when the sound is started, which tries again.)
    this.pack = packInfo && !skHost ? new SamplePack(packInfo) : null;
    if (this.pack) this.pack.load().catch((err) => console.warn("sample pack:", err.message));
    this.audio = skHost ? new HostAudio() : new Audio(wasmBytes, this.pack);
    this.controls = [];
    this.widgets = new Map();
    this.enable = new SkEnable(this);   // greying out controls that do nothing right now (controls.js)
    this.links = model.multi && model.linkable.length ? new SkLinks(this) : null;   // linked controls (links.js)
    model.history = new SkHistory(model);   // undo / redo (history.js)
    this.history = model.history;
    this.transport = skStore.get("synthkit:transport", { bpm: 120, playing: false, num: 4, den: 4 });
    this.transport.playing = false;
    this.transportSubs = new Set();
    this.modMeters = new ModMeters(model);
    this.clock = new MidiClock(this);
    this.clockSource = skStore.get("synthkit:clock", "internal");
  }

  boot(rootEl) {
    const m = this.model;
    const theme = this.layout.theme || {};
    if (theme.accent) document.documentElement.style.setProperty("--accent-base", theme.accent);
    // Dark unless you've chosen otherwise (the header's light/dark button).
    const mode = skStore.get("synthkit:theme", "dark");
    if (mode !== "auto") document.documentElement.dataset.theme = mode;
    else delete document.documentElement.dataset.theme;   // the page starts dark (template.html)

    if (window.__skCustomRegister) {
      try {
        window.__skCustomRegister({
          widget: (name, factory) => this.widgets.set(name, factory),
          enabledWhen: (id, fn, why) => this.enable.setRule(id, fn, why),
        });
      }
      catch (err) { console.error(err); this.later(`ui/custom.js failed to load: ${err.message}`, "error"); }
    }

    // Messages to and from the synth (API.md §9b).
    this.messageIds = m.info.messages || [];
    this.messageSubs = new Map();
    this.midiTaps = new Set();        // a page taking MIDI messages (sk.takeMidi)
    this.midiListeners = new Set();   // a page listening to MIDI (sk.onMidi)
    this.spacePlays = true;           // Space starts the tempo clock (a page can turn it off)

    this.presets = new PresetBar(this);
    this.resets = new SkResets(this);     // the panels' reset buttons (reset.js)
    this.presets.listeners.add(() => this.resets.queue());
    this.undoEl = skUndoButtons(this);
    this.diag = new Diagnostics(this);   // before MIDI: it logs what comes in (API.md §10a)
    this.midi = new MidiInput(this);
    this.keyboard = new Keyboard(this);
    // A synth with features.multi (API.md §5b) picks whole sounds in the
    // sound bar at the top; its voices are the rack's (rack.js).
    this.sound = m.multi ? new SoundBar(this) : null;
    // The rack (API.md §9): each voice's compact strip, opening onto the
    // panels. On by default; "voiceStrip": false keeps the plain panels with
    // the Output panel (not for a multi synth, whose voices need it).
    this.rackOn = m.multi || this.layout.voiceStrip !== false;
    this.buildParts();

    this.toasts = h("div", { class: "toasts", role: "status", "aria-live": "polite" });
    this.banner = h("button", { type: "button", class: "start-banner", onclick: () => this.startAudio() },
      h("span", { class: "start-dot", "aria-hidden": "true" }),
      this.bannerText = h("span", { text: START_TEXT }));

    // A synth with ui/page.js brings its own page (API.md §9a); otherwise the
    // kit builds the standard one from layout.json.
    const ownPage = typeof window.__skPage === "function" ? window.__skPage : null;
    const problems = [];
    if (m.multi && this.layout.voiceStrip === false) problems.push(`layout.json: "voiceStrip": false is for synths without multis; a multi's voices need the rack.`);
    if (!ownPage) {
      const panels = new Panels(this);
      const panelEl = panels.build(this.layout.sections ? this.layout : null);
      problems.push(...panels.problems);
      this.rack = this.rackOn ? new Rack(this, panelEl) : null;
      rootEl.append(
        this.header(),
        this.spectrum.slot,
        this.spectrum.dock,
        this.banner,
        h("main", { class: "main" }, this.rack ? this.rack.root : panelEl),
        this.layout.keyboard === false ? null : this.keyboard.root,
        this.toasts);
      if (this.layout.keyboard === false) this.keyboard.typing = false;
      // "keyboard": { "controllers": false } leaves out the pedals and knobs.
      if (this.layout.keyboard && this.layout.keyboard.controllers === false) this.keyboard.allowControls(false);
    } else {
      this.keyboard.typing = false;   // until the page mounts the keyboard
      rootEl.classList.add("sk-own-page");
      rootEl.append(this.toasts);
    }
    rootEl.removeAttribute("aria-busy");
    this.keyboard.layout();

    // Tempo saved in patches (features.tempoInPatch): a patch that has one
    // sets the browser's tempo controls.
    this.tempoInPatch = !!m.info.synth.tempoInPatch;
    m.onPatch(() => this.applyPatchTempo());
    // Parameters the engine moved (mapped MIDI controllers, ctx.setParam).
    this.audio.onParams = (changes) => { for (const [i, v, part] of changes) this.model.applyHostPart(part || 0, i, v); };

    this.presets.restoreSession();
    this.soundLoaded();
    this.history.clear();   // starting up isn't a step to undo
    if (this.host) {
      // The plugin makes the sound: changes go straight to it.
      this.model.sink = this.audio.sink(() => this.model.part);
      this.banner.hidden = true;
      this.audio.onHost = (msg) => this.hostMessage(msg);
    }
    this.audio.onMessages = (list) => this.receiveMessages(list);

    if (ownPage) {
      const pageRoot = h("div", { class: "sk-page" });
      const tpl = document.getElementById("sk-page-html");
      if (tpl) pageRoot.append(tpl.content.cloneNode(true));
      rootEl.prepend(pageRoot);
      this.pageProblems = problems;
      try { ownPage(this.pageApi(), pageRoot); }
      catch (err) { console.error(err); problems.push({ msg: `ui/page.js failed: ${err.message}`, kind: "error" }); }
      this.buildHostBar(pageRoot);
    }

    this.refreshLearned();
    // Live modulation rings on knobs.
    const ringed = this.controls.filter((c) => c.modulated && !c.ringed);
    for (const c of ringed) c.ringed = true;
    this.modMeters.on((mm) => { for (const c of ringed) c.modulated(mm.active ? mm.param(c.p.index) : NaN); });
    this.pageProblems = null;
    for (const p of problems.concat(this.pending || [])) this.toast(p.msg || p, p.kind || "warn");

    // Browsers only allow audio during a click or key press: every one starts
    // (or resumes) it until it's running.
    const kick = () => { if (!this.audio.running) this.startAudio(); };
    document.addEventListener("pointerdown", kick, { capture: true });
    document.addEventListener("keydown", kick, { capture: true });
    document.addEventListener("keydown", (e) => { if (e.key === "Escape") { this.midi.cancelLearn(); this.midi.learnCC(null); this.closeMenu(); skPicker.close(); } });
    // Undo: Ctrl/⌘+Z; redo: Ctrl/⌘+Shift+Z or Ctrl+Y. Text fields keep their own.
    document.addEventListener("keydown", (e) => {
      if (!(e.ctrlKey || e.metaKey) || e.altKey) return;
      const t = e.target;
      if (t && (t.tagName === "INPUT" || t.tagName === "TEXTAREA" || t.isContentEditable)) return;
      const z = e.code === "KeyZ", y = e.code === "KeyY" && !e.shiftKey;
      if (!z && !y) return;
      e.preventDefault();
      if (z && !e.shiftKey) this.history.undo(); else this.history.redo();
    });

    if (this.clockSource === "midi" && !this.host) this.setClockSource("midi");
    this.audio.onMeter = (mtr) => this.meter(mtr);
    this.audio.onLog = (msg, kind) => this.toast(msg, kind || "error");
    for (const l of m.logs) this.toast(l, "error");
  }

  // Before something replaces the sound (picking another, Init, importing):
  // if it has unsaved changes, ask first: Save, Don't save or Cancel. True to
  // go ahead. Preferences (or "Don't ask again") turn the question off.
  async confirmLeave() {
    const sb = this.sound, pr = this.presets;
    const dirty = sb ? sb.dirty : !!this.model.dirty;
    if (!dirty || !skPrefs.get().warnUnsaved) return true;
    const cur = sb ? sb.shown() : pr.current;
    const multi = sb ? !sb.isSingle : false;
    const again = h("input", { type: "checkbox", class: "sk-dont-ask" });
    const choice = await skDialog({
      title: "Unsaved changes",
      message: `“${cur.name || "This sound"}” has changes that haven't been saved.`,
      body: h("label", { class: "sk-check sk-check-small" }, again, h("span", { text: "Don't ask again" })),
      className: "sk-dialog-unsaved",
      buttons: [
        { label: "Cancel", value: "cancel" },
        { label: "Don't save", value: "discard" },
        { label: "Save", value: "save", primary: true },
      ],
    });
    if (choice === "cancel") return false;
    if (again.checked) skPrefs.set({ warnUnsaved: false });
    if (choice === "discard") return true;
    // Saving: in place if it's one of yours, else under a new name.
    if (cur.kind === "user") { if (sb) sb.save(); else pr.save(); return true; }
    const name = await this.askName({
      title: multi ? "Save multi" : "Save preset",
      label: "Name",
      initial: cur.kind === "factory" ? cur.name + " copy" : cur.name,
      taken: (n) => (multi ? sb.nameTaken(n) : pr.nameTaken(n)),
    });
    if (name === null) return false;
    if (sb) sb.storeAs(name); else pr.store(name);
    return true;
  }

  // A name for something new, in a dialog. A name that's taken gets a number
  // after it ("Warm Pad 2"). null if cancelled.
  async askName({ title, label = "Name", initial = "", taken = () => false, extra = null, ok = "Save", message = "" }) {
    const input = h("input", { type: "text", class: "sk-field", "aria-label": label });
    input.value = skUniqueName(initial, taken);
    const note = h("p", { class: "sk-hint", hidden: true });
    input.addEventListener("input", () => {
      const n = input.value.trim();
      note.hidden = !n || !taken(n);
      note.textContent = note.hidden ? "" : `That name is taken: it will be saved as “${skUniqueName(n, taken)}”.`;
    });
    let name = null;
    const res = await skDialog({
      title,
      message,
      body: h("div", { class: "sk-name-form" }, h("label", { class: "sk-field-row" }, h("span", { text: label }), input), note, extra),
      buttons: [
        { label: "Cancel", value: "cancel" },
        { label: ok, value: "ok", primary: true, run: () => {
          const n = input.value.trim();
          if (!n) { input.focus(); return false; }
          name = skUniqueName(n, taken);
          return true;
        } },
      ],
    });
    return res === "ok" ? name : null;
  }

  // A whole sound was loaded (the sound bar, an import, the session, the
  // plugin's state): the rack goes back to its defaults for it.
  soundLoaded() { if (this.rack) this.rack.soundLoaded(); }

  later(msg, kind) { (this.pending = this.pending || []).push({ msg, kind }); }

  async startAudio() {
    if (this.audio.running) return;
    try {
      if (this.pack && !this.pack.bytes) this.showPackProgress();
      await this.audio.start(this.model, this.transport);
      this.model.sink = this.audio.sink(() => this.model.part);
      this.banner.hidden = true;
      this.sendTransport();
      if (this.fxBypass) this.audio.send({ t: "fxBypass", on: true });
      if (this.metronome) this.metronome.send();
      if (this.automation) this.automation.rec.sync(true);
    } catch (err) {
      console.error(err);
      this.bannerText.textContent = START_TEXT;
      this.toast(`Audio couldn't start: ${err.message}`, "error");
    }
  }

  // The samples are still coming (API.md §5c): the banner says how far along.
  showPackProgress() {
    this.pack.onProgress = (f) => { this.bannerText.textContent = `Loading the samples: ${Math.round(f * 100)}%`; };
    this.pack.onProgress(this.pack.progress);
  }

  // Messages from the plugin (see host.js).
  hostMessage(m) {
    if (m.t === "params") { for (const [i, v, part] of m.changes || []) this.model.applyHostPart(part || 0, i, v); }
    else if (m.t === "state") this.presets.applyHostState(m.patch, m.ui, m.multi);
    else if (m.t === "layout") { this.model.setLayout(typeof m.json === "string" ? JSON.parse(m.json) : m.json, { fromHost: true }); }
    else if (m.t === "store") skStore.external(m.key, m.value);
    else if (m.t === "imported") { if ((m.kind === "multi" || m.kind === "sound") && this.sound) this.sound.importText(m.text, m.file); else this.presets.importText(m.text, m.file); }
  }

  sendMidi(bytes) {
    if (!this.audio.node) { this.startAudio().then(() => this.audio.midi(bytes)); return; }
    this.audio.midi(bytes);
  }
  // MIDI from the page's own controls (wheels, pedals, knobs). It goes where
  // a MIDI controller's would: a CC learned to a control moves that control
  // (or satisfies a Learn waiting for one) instead of reaching the synth.
  controlMidi(bytes) {
    if (!this.host && (bytes[0] & 0xf0) === 0xb0 && this.midi.takeCC(bytes[1], bytes[2])) return;
    this.diag.midi("page controls", bytes);
    this.sendMidi(bytes);
    this.keyboard.sync(bytes);
  }
  noteOn(n, v) { this.keyboard.light(n, true, v); this.diag.midi("screen keys", [0x90, n, v]); this.sendMidi([0x90, n, v]); }
  // v: the key-up (release) velocity, 1–127; 64 means "none".
  noteOff(n, v = 64) {
    const bytes = [0x80, n, Math.max(0, Math.min(127, Math.round(v)))];
    this.keyboard.light(n, false);
    this.diag.midi("screen keys", bytes);
    this.sendMidi(bytes);
  }

  // ---- messages (API.md §9b) -----------------------------------------------

  // To the selected part (sk.send), or to `to`: a part's number, or "all",
  // every part in use (sk.sendTo).
  sendMessage(id, values = [], to = null) {
    const i = this.messageIds.indexOf(id);
    if (i < 0) { console.warn(`[synthkit] no message "${id}" (declare it in defineMessages)`); return false; }
    const v = Array.from(values, Number).slice(0, 4);
    const msg = to === null ? { t: "msg", i, v, p: this.model.part || 0 } : { t: "msg", i, v, to: to === "all" ? -1 : Math.max(0, Math.round(Number(to)) || 0) };
    if (!this.audio.node) { this.startAudio().then(() => this.audio.send(msg)); return true; }
    this.audio.send(msg);
    return true;
  }
  // fn(...values): the selected part's messages; with { parts: "all" },
  // every part's, as fn(...values, part).
  onMessage(id, fn, opts = {}) {
    if (!this.messageSubs.has(id)) this.messageSubs.set(id, new Set());
    const sub = { fn, all: opts.parts === "all" };
    this.messageSubs.get(id).add(sub);
    return () => this.messageSubs.get(id).delete(sub);
  }
  receiveMessages(list) {
    const selected = this.model.part || 0;
    for (const [i, v, part = 0] of list) {
      const id = this.messageIds[i];
      for (const sub of this.messageSubs.get(id) || []) {
        if (!sub.all && part !== selected) continue;
        try { if (sub.all) sub.fn(...v, part); else sub.fn(...v); } catch (err) { console.error(err); }
      }
    }
  }
  // MIDI from Web MIDI, before the synth sees it. Listeners (sk.onMidi) see
  // every message; a taker (sk.takeMidi) returning true takes it, and the
  // synth doesn't get it.
  tapMidi(d) {
    for (const fn of this.midiListeners) { try { fn(d); } catch (err) { console.error(err); } }
    for (const fn of this.midiTaps) { try { if (fn(d) === true) return true; } catch (err) { console.error(err); } }
    return false;
  }

  // ---- header --------------------------------------------------------------

  // The header's parts, built once: the default page places them, and a
  // synth's own page can mount them (API.md §9a).
  buildParts() {
    const t = this.transport;
    this.bpm = h("input", { class: "bpm-input", type: "number", min: 30, max: 300, step: 1, value: t.bpm, "aria-label": "Tempo in BPM" });
    this.bpm.addEventListener("change", () => {
      const v = Math.min(300, Math.max(30, Number(this.bpm.value) || 120));
      this.bpm.value = v; t.bpm = v; this.sendTransport(); this.recordTempo();
    });
    this.bpm.addEventListener("keydown", (e) => e.stopPropagation());
    this.sig = h("select", { class: "sig-select", "aria-label": "Time signature", onchange: () => {
      const [n, d] = this.sig.value.split("/").map(Number); t.num = n; t.den = d; this.buildBeats(); this.sendTransport(); this.recordTempo();
      for (const fn of this.transportSubs) fn(t);
    } }, ...["2/4", "3/4", "4/4", "5/4", "6/8", "7/8", "12/8"].map((s) => h("option", { value: s, text: s })));
    this.clockSel = h("select", { class: "sig-select", "aria-label": "Tempo source", onchange: () => this.setClockSource(this.clockSel.value) },
      h("option", { value: "internal", text: "Internal" }), h("option", { value: "midi", text: "MIDI clock" }));
    this.clockSel.value = this.clockSource;
    this.sig.value = `${t.num}/${t.den}`;
    this.play = h("button", { type: "button", class: "btn play-btn", "aria-pressed": "false", title: "Start the tempo clock (space)", onclick: () => this.togglePlay() }, "Play");
    document.addEventListener("keydown", (e) => {
      if (this.host || !this.tempoShown || !this.spacePlays) return;   // the DAW's transport, no tempo on the page, or the page uses Space
      if (e.code === "Space" && !/INPUT|SELECT|TEXTAREA|BUTTON/.test(e.target.tagName)) { e.preventDefault(); this.togglePlay(); }
    });
    this.beats = h("div", { class: "beats", "aria-hidden": "true" });
    this.buildBeats();
    this.metronome = new Metronome(this);   // beside Play (API.md §7)
    this.recorder = this.host ? null : new Recorder(this);   // beside Play (recorder.js); a DAW records the plugin

    this.scope = h("canvas", { class: "scope", width: 240, height: 64, "aria-label": "Output waveform", role: "img" });
    this.levelFill = h("div", { class: "level-fill" });
    this.levelEl = h("div", { class: "level", "aria-hidden": "true" }, this.levelFill);
    this.voices = h("span", { class: "voice-count", text: "0 voices" });
    this.panicBtn = h("button", { type: "button", class: "btn btn-quiet", title: "Silence everything right now", onclick: () => this.panic() }, "Stop all sound");
    // Beside it, diagnostics (API.md §10a): a report of what the synth was
    // given, made on demand or (if turned on) whenever Stop all sound is pressed.
    this.diagBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon diag-btn", title: "Diagnostics", "aria-label": "Diagnostics", "aria-haspopup": "menu",
      onclick: () => this.diag.menu(this.diagBtn) }, "▾");
    this.panicEl = h("span", { class: "panic-group" }, this.panicBtn, this.diagBtn);
    // The A/B bypass (API.md §8): every effect off while you listen, to hear
    // the sound dry. Not saved; lit while it's on, so a dry sound is never a surprise.
    this.fxBypass = false;
    this.bypassBtn = h("button", { type: "button", class: "btn btn-quiet bypass-btn", "aria-pressed": "false",
      onclick: () => this.setFxBypass(!this.fxBypass) }, "Bypass FX");
    this.showBypass();
    const icon = svg("svg", { viewBox: "0 0 16 16", width: 16, height: 16, "aria-hidden": "true" });
    icon.append(svg("circle", { cx: 8, cy: 8, r: 6.25, fill: "none", stroke: "currentColor", "stroke-width": 1.5 }),
                svg("path", { d: "M8 1.75 A6.25 6.25 0 0 1 8 14.25 Z", fill: "currentColor" }));
    const gear = svg("svg", { viewBox: "0 0 16 16", width: 16, height: 16, "aria-hidden": "true" });
    gear.append(svg("circle", { cx: 8, cy: 8, r: 2.2, fill: "none", stroke: "currentColor", "stroke-width": 1.5 }),
      svg("path", { d: "M8 1.5v2M8 12.5v2M1.5 8h2M12.5 8h2M3.4 3.4l1.4 1.4M11.2 11.2l1.4 1.4M3.4 12.6l1.4-1.4M11.2 4.8l1.4-1.4", stroke: "currentColor", "stroke-width": 1.5, "stroke-linecap": "round" }));
    this.prefsBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon prefs-btn", title: "Preferences", "aria-label": "Preferences", "aria-haspopup": "dialog", onclick: () => skPreferences() }, gear);
    this.themeBtn = h("button", { type: "button", class: "btn btn-quiet btn-icon theme-btn", title: "Switch light / dark", "aria-label": "Switch light or dark theme", onclick: () => this.cycleTheme() }, icon);
    this.tempoReadout = h("span", { class: "tempo-readout", text: "" });
    this.outputEl = h("div", { class: "output" }, this.scope, h("div", { class: "output-side" }, this.levelEl, this.voices));
  }

  // Tempo controls (play, BPM, signature, clock source, beat lights); in the
  // plugin, a readout of the DAW's tempo.
  tempoEl() {
    this.tempoShown = true;
    if (this.host) return h("div", { class: "tempo is-host", title: "Tempo and time signature come from your DAW" }, this.tempoReadout, this.beats, this.metronome.el);
    return h("div", { class: "tempo" }, this.play, h("label", { class: "bpm" }, this.bpm, h("span", { text: "BPM" })), this.sig, this.clockSel, this.beats, this.metronome.el);
  }

  panic() { this.audio.send({ t: "panic" }); this.keyboard.clearLights(); this.diag.panicked(); }

  setFxBypass(on) {
    this.fxBypass = !!on;
    this.audio.send({ t: "fxBypass", on: this.fxBypass });
    this.showBypass();
  }
  showBypass() {
    const b = this.bypassBtn;
    b.setAttribute("aria-pressed", String(this.fxBypass));
    b.classList.toggle("is-on", this.fxBypass);
    b.title = this.fxBypass
      ? "Effects bypassed: you're hearing the sound dry. Click to hear the effects again."
      : "Bypass every effect (the voices' and, in a multi, the Room) to compare the sound dry. Not saved.";
  }
  // Whether the sound has effects to bypass: a panel with a power switch, or a multi's Room.
  hasEffects() {
    const powered = (list) => (list || []).some((s) => s && (s.power !== undefined || powered(s.accordion) || powered(s.sections) ||
      (Array.isArray(s.tabs) && s.tabs.some((t) => t && powered(t.sections)))));
    return !!(this.model.multi || (this.layout && powered(this.layout.sections)) || this.model.info.synth.fxBypass);
  }

  header() {
    const info = this.model.info.synth;
    // Playing controls (tempo, MIDI) live with the keyboard. In the plugin the
    // DAW sets the tempo, so they become a readout.
    if (this.host) this.keyboard.addToBar(this.tempoEl());
    else {
      this.keyboard.addToBar(this.tempoEl(), this.midi.root);
      this.play.after(this.recorder.place());
    }
    // The sound menu (filter, list, Save, More) and undo sit beside the synth's
    // name; the sound's own controls are on its tab, in the rack (rack.js).
    // Beside the output, the spectrum analyser's button (spectrum.js): it
    // opens under the header, floating or pinned.
    this.spectrum = new Spectrum(this);
    return h("header", { class: "top" },
      h("div", { class: "brand" },
        h("h1", { class: "synth-name", text: info.name }),
        h("span", { class: "synth-meta", text: [info.vendor, info.version && "v" + info.version].filter(Boolean).join(" ") })),
      h("div", { class: "sound-menu" }, (this.sound || this.presets).root, this.undoEl),
      this.outputEl,
      this.spectrum.btn,
      h("div", { class: "top-actions" }, this.recorder && this.layout.keyboard === false ? this.recorder.place() : null, this.hasEffects() ? this.bypassBtn : null, this.panicEl, this.prefsBtn, this.themeBtn));
  }

  buildBeats() {
    this.beats.textContent = "";
    for (let i = 0; i < this.transport.num; i++) this.beats.append(h("span", { class: "beat" + (i === 0 ? " is-down" : "") }));
  }

  togglePlay() {
    this.transport.playing = !this.transport.playing;
    this.play.setAttribute("aria-pressed", String(this.transport.playing));
    this.play.textContent = this.transport.playing ? "Stop" : "Play";
    this.startAudio().then(() => this.sendTransport());
  }

  sendTransport() {
    const t = this.transport;
    skStore.set("synthkit:transport", { bpm: t.bpm, num: t.num, den: t.den });
    this.audio.send({ t: "transport", bpm: t.bpm, playing: t.playing, num: t.num, den: t.den, source: this.clockSource === "midi" ? "midi" : "internal" });
  }

  // Tempo in patches (features.tempoInPatch): the tempo controls write the
  // patch's tempo, and loading a patch with one sets them.
  recordTempo() {
    if (!this.tempoInPatch || this.host) return;
    const t = this.transport;
    this.model.setPatchTempo(t.bpm, t.num, t.den);
  }
  applyPatchTempo() {
    if (!this.tempoInPatch || this.host || this.clockSource === "midi") return;
    const pt = this.model.patchTempo();
    if (!pt) return;
    const t = this.transport;
    if (t.bpm === pt.bpm && t.num === pt.num && t.den === pt.den) return;
    t.bpm = pt.bpm; t.num = pt.num; t.den = pt.den;
    if (this.bpm) { this.bpm.value = pt.bpm; this.sig.value = `${pt.num}/${pt.den}`; this.buildBeats(); }
    if (this.audio.node) this.sendTransport();
    for (const fn of this.transportSubs) fn(t);
  }

  // The host bar: on a synth's own page, the parts a DAW would provide (start
  // the sound, MIDI input, tempo, stop all sound) that the page didn't place
  // itself. At the top of the page, or where the page mounted "hostbar";
  // sk.hostBar(false) or { midi / tempo / panic: false } leave parts out.
  buildHostBar(pageRoot) {
    const o = this.hostBarOpts || {};
    if (o === false || this.hostBarOpts === false) return;
    const parts = [];
    if (!this.host) parts.push(this.banner);
    if (!this.host && o.midi !== false && !this.midi.root.parentNode) parts.push(this.midi.root);
    if (o.tempo !== false && !this.noTempo && !this.tempoShown) parts.push(this.tempoEl());
    if (o.bypass !== false && this.hasEffects() && !this.bypassBtn.parentNode) parts.push(this.bypassBtn);
    if (o.panic !== false && !this.panicEl.parentNode) parts.push(this.panicEl);
    if (o.space === false) this.spacePlays = false;
    this.banner.classList.add("in-hostbar");
    const bar = h("div", { class: "sk-hostbar" }, ...parts);
    if (this.hostBarEl) this.hostBarEl.append(bar);
    else pageRoot.prepend(bar);
  }

  cycleTheme() {
    const order = ["dark", "light", "auto"];
    const cur = document.documentElement.dataset.theme || "auto";
    const next = order[(order.indexOf(cur) + 1) % order.length];
    if (next === "auto") delete document.documentElement.dataset.theme;
    else document.documentElement.dataset.theme = next;
    skStore.set("synthkit:theme", next);
    this.toast(next === "auto" ? "Theme follows your system" : `${next[0].toUpperCase() + next.slice(1)} theme`);
  }

  onTransport(fn) { this.transportSubs.add(fn); return () => this.transportSubs.delete(fn); }

  followClock(bpm, playing, beat) {
    if (this.clockSource !== "midi") return;
    const t = this.transport;
    t.bpm = bpm;
    t.playing = playing;
    this.bpm.value = bpm;
    this.play.setAttribute("aria-pressed", String(playing));
    this.play.textContent = playing ? "Stop" : "Play";
    this.audio.send({ t: "clock", bpm, playing, beat });
  }

  setClockSource(src) {
    this.clockSource = src;
    skStore.set("synthkit:clock", src);
    const midi = src === "midi";
    this.bpm.disabled = midi;
    this.play.disabled = midi;
    this.play.title = midi ? "Follows your MIDI clock's start and stop" : "Start the tempo clock (space)";
    if (midi) {
      if (!this.midi.access) this.midi.connect();
      this.toast("Following MIDI clock. Start your sequencer or DAW to play.");
    } else {
      this.transport.playing = false;
      this.play.setAttribute("aria-pressed", "false");
      this.play.textContent = "Play";
      this.sendTransport();
    }
  }

  meter(mtr) {
    if (this.host) this.followHost(mtr);
    if (this.rack) this.rack.meter(mtr);
    if (this.keyboard) this.keyboard.showVoices(mtr.keys);
    if (this.spectrum) this.spectrum.meter(mtr);
    for (const fn of this.meterTaps || []) { try { fn(mtr); } catch (err) { console.error(err); } }
    this.modMeters.update(mtr.mod, mtr.voices > 0);
    this.lastVoices = mtr.voices;
    this.voices.textContent = `${mtr.voices} ${mtr.voices === 1 ? "voice" : "voices"}`;
    const db = mtr.peak > 0 ? 20 * Math.log10(mtr.peak) : -100;
    const n = Math.max(0, Math.min(1, (db + 48) / 48));
    this.levelFill.style.width = (n * 100).toFixed(1) + "%";
    this.levelEl.classList.toggle("is-hot", mtr.limiterDb > 0.5);
    const beats = [...this.beats.children];
    const per = (4 / this.transport.den);
    const idx = mtr.playing ? Math.floor(mtr.beat / per) % this.transport.num : -1;
    beats.forEach((b, i) => b.classList.toggle("is-on", i === idx));
    this.drawScope(mtr.scope);
  }

  // The DAW's tempo and time signature, as the plugin last saw them.
  followHost(mtr) {
    const t = this.transport;
    const bpm = Math.round(mtr.bpm * 100) / 100;
    const sigChanged = mtr.num !== t.num || mtr.den !== t.den;
    t.bpm = bpm; t.playing = mtr.playing; t.num = mtr.num; t.den = mtr.den;
    const text = `${bpm} BPM · ${t.num}/${t.den}`;
    if (this.tempoReadout.textContent !== text) this.tempoReadout.textContent = text;
    if (sigChanged) { this.buildBeats(); for (const fn of this.transportSubs) fn(t); }
  }

  drawScope(data) {
    const c = this.scope, g = c.getContext("2d");
    const dpr = window.devicePixelRatio || 1;
    const w = c.clientWidth, hgt = c.clientHeight;
    if (c.width !== Math.round(w * dpr)) { c.width = Math.round(w * dpr); c.height = Math.round(hgt * dpr); }
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, hgt);
    // Start at a rising zero crossing so periodic waves stand still.
    let s = 0;
    for (let i = 1; i < data.length / 2; i++) if (data[i - 1] <= 0 && data[i] > 0) { s = i; break; }
    const n = Math.min(512, data.length - s);
    g.strokeStyle = getComputedStyle(c).color;
    g.lineWidth = 1.5;
    g.beginPath();
    for (let i = 0; i < n; i++) {
      const x = (i / (n - 1)) * w, y = hgt / 2 - data[s + i] * (hgt / 2 - 3);
      if (i) g.lineTo(x, y); else g.moveTo(x, y);
    }
    g.stroke();
  }

  // ---- menus, toasts, learn ------------------------------------------------

  paramMenu(ctl, x, y) {
    const cc = this.midi.ccFor(ctl.p.id);
    const learning = this.midi.learning === ctl.p.id;
    const canMod = ctl.p.modulatable && this.model.mod.slots > 0;
    this.menu(x, y, [
      { label: `Reset to ${this.model.format(ctl.p.index, ctl.p.def)}`, run: () => ctl.reset() },
      canMod ? { label: "Modulate…", run: () => this.modulateMenu(ctl, x, y) } : null,
      // In the plugin, map controllers with the DAW's own MIDI mapping instead.
      this.host ? null : learning ? { label: "Stop MIDI learn", run: () => this.midi.cancelLearn() } : { label: "MIDI learn", run: () => this.midi.learn(ctl) },
      !this.host && cc !== null ? { label: `Forget CC ${cc}`, run: () => this.midi.forget(ctl.p.id) } : null,
      ...(this.links && ctl.app === this ? this.links.menuItems(ctl) : []),
    ].filter(Boolean));
  }

  // Modulate…: the source picker (modulation.js), then a new route.
  modulateMenu(ctl, x, y) {
    skPicker.open(this, { x, y }, { title: `Modulate ${ctl.label} with`, groups: skSourceGroups(this),
      onPick: (id) => { const s = this.model.mod.sources.find((q) => q.id === id); if (s) this.addModulation(s, ctl); } });
  }
  addModulation(src, ctl) {
    const routes = this.model.routes();
    if (routes.length >= this.model.mod.slots) { this.toast(`All ${this.model.mod.slots} modulation routes are in use. Remove one to add another.`); return; }
    routes.push({ src: src.id, dst: ctl.p.id, amt: 0.25 });
    this.model.setRoutes(routes);
    this.toast(`${src.name} now modulates ${ctl.label} by 25%. Adjust it in the Modulation panel.`);
    if (this.matrix) { skReveal(this.matrix.root); this.matrix.root.scrollIntoView({ behavior: "smooth", block: "nearest" }); }
  }

  refreshLearned() { for (const c of this.controls) c.learned(this.midi.ccFor(c.p.id)); }

  // items: { label, run, disabled?, checked? (a choice: ✓ when true), accent? } or null (a line).
  menu(x, y, items, { title = "" } = {}) {
    this.closeMenu();
    const list = h("div", { class: "menu", role: "menu" });
    if (title) list.append(h("div", { class: "menu-title", text: title }));
    for (const it of items) {
      if (!it) { list.append(h("div", { class: "menu-sep", role: "separator" })); continue; }
      const choice = it.checked !== undefined;
      list.append(h("button", { type: "button", class: "menu-item" + (it.accent ? " is-accent" : ""), role: choice ? "menuitemradio" : "menuitem",
        "aria-checked": choice ? String(!!it.checked) : null, disabled: it.disabled, onclick: () => { this.closeMenu(); it.run(); } },
        choice ? h("span", { class: "menu-check", "aria-hidden": "true", text: it.checked ? "\u2713" : "" }) : null, it.label));
    }
    document.body.append(list);
    const r = list.getBoundingClientRect();
    list.style.left = Math.max(8, Math.min(x, innerWidth - r.width - 8)) + "px";
    list.style.top = Math.max(8, Math.min(y, innerHeight - r.height - 8)) + "px";
    this.openMenu = list;
    const first = list.querySelector("button:not([disabled])");
    if (first) first.focus();
    setTimeout(() => {
      this.menuAway = (e) => { if (!list.contains(e.target)) this.closeMenu(); };
      document.addEventListener("pointerdown", this.menuAway, true);
    });
  }
  closeMenu() {
    if (this.openMenu) this.openMenu.remove();
    this.openMenu = null;
    if (this.menuAway) document.removeEventListener("pointerdown", this.menuAway, true);
  }

  toast(msg, kind = "info") {
    const t = h("div", { class: "toast is-" + kind, text: msg });
    this.toasts.append(t);
    while (this.toasts.children.length > 4) this.toasts.firstChild.remove();
    setTimeout(() => t.remove(), kind === "error" ? 9000 : 3500);
  }

  // ---- a synth's own page (ui/page.js, API.md §9a) --------------------------

  // The object passed to the page's mount(sk, root).
  pageApi() {
    const m = this.model, app = this;
    const pr = this.presets;
    const entry = (name, kind, category) => pr.entries().find((e) => e.name === name && (!kind || e.kind === kind) && (category === undefined || e.category === category));
    const storeKey = (k) => `synthkit:${m.info.synth.id}:page:${k}`;
    return {
      info: { synth: m.info.synth, params: m.params, messages: this.messageIds.slice(), custom: m.info.custom.slice() },
      host: !!this.host,

      // parameters
      param: (id) => m.param(id),
      get: (id) => m.get(id),
      set: (id, v) => m.set(id, v, "ui"),
      setNorm: (id, n) => m.setNorm(id, n, "ui"),
      norm: (id) => m.norm(id),
      format: (id, v) => m.format(id, v),
      parse: (id, text) => m.parse(id, text),
      reset: (id) => m.reset(id),
      gesture: (id, on) => m.gesture(id, on),

      // undo / redo
      undo: () => app.history.undo(),
      redo: () => app.history.redo(),
      batch: (label, fn) => app.history.batch(label, fn),
      onHistory: (fn) => { const off = app.history.onChange(fn); fn(app.history.state()); return off; },
      onParam: (id, fn) => { const off = m.on(id, fn); fn(m.get(id)); return off; },
      // greying out (API.md §9): a rule for a parameter, and following one
      enabledWhen: (id, fn, why) => app.enable.setRule(id, fn, why),
      enabled: (id) => app.enable.enabled(id),
      onEnabled: (id, fn) => app.enable.onEnabled(id, fn),

      // custom state (API.md §5a)
      custom: (id) => m.custom(id),
      setCustom: (id, v) => m.setCustom(id, v),
      onCustom: (id, fn) => { const off = m.onCustom(id, fn); fn(m.custom(id)); return off; },

      // the arpeggiator's / sequencer's pattern generator (API.md §4b)
      arpGenerate: (settings) => m.arpGenerate(settings),

      // messages (API.md §9b)
      send: (id, ...values) => app.sendMessage(id, values),
      sendTo: (to, id, ...values) => app.sendMessage(id, values, to),
      onMessage: (id, fn, opts) => app.onMessage(id, fn, opts),

      // meters: a mod source's live value, or the whole meter frame
      onMeter: (id, fn) => app.modMeters.onSource(id, fn),
      onMeters: (fn) => { const prev = app.meterTaps || (app.meterTaps = new Set()); prev.add(fn); return () => prev.delete(fn); },

      // playing
      noteOn: (n, v = 100) => app.noteOn(n, v),
      noteOff: (n, v = 64) => app.noteOff(n, v),
      midi: (bytes) => app.sendMidi(bytes),
      onMidi: (fn) => { app.midiListeners.add(fn); return () => app.midiListeners.delete(fn); },
      takeMidi: (fn) => { app.midiTaps.add(fn); return () => app.midiTaps.delete(fn); },
      hostBar: (opts) => { app.hostBarOpts = opts === false ? false : { ...(app.hostBarOpts || {}), ...(opts || {}) }; },
      transport: () => ({ ...app.transport, source: app.host ? "daw" : app.clockSource === "midi" ? "midiClock" : "browser" }),
      onTransport: (fn) => app.onTransport(fn),
      connectMidi: () => app.midi.connect(),
      allNotesOff: () => { app.audio.send({ t: "allOff" }); app.keyboard.clearLights(); },
      panic: () => app.panic(),
      start: () => app.startAudio(),
      get running() { return app.host ? true : app.audio.running; },

      // presets (the kit's preset store; mount "presets" for its bar)
      presets: {
        list: () => pr.entries().map((e) => ({ name: e.name, kind: e.kind, category: e.category })),
        current: () => ({ kind: pr.current.kind, name: pr.current.name, category: m.patchCategory, dirty: !!m.dirty }),
        load: (name, kind, category) => { const e = entry(name, kind, category); return e ? pr.load(e) : false; },
        // categories (API.md §5): the names in the bar's order ("" for none),
        // the one the bar shows (null: all), and the sound's own
        categories: () => pr.categories(),
        filter: () => pr.category,
        setFilter: (c) => { pr.pickCategory(c === null || c === undefined ? "*" : "c:" + c); },
        setCategory: (c) => pr.setCategory(c),
        save: () => { if (pr.current.kind !== "user") return false; pr.store(pr.current.name); return true; },
        saveAs: (name) => { if (!String(name || "").trim()) return false; pr.store(String(name).trim()); return true; },
        rename: (name) => pr.renameTo(String(name || "").trim()),
        remove: () => { if (pr.current.kind !== "user") return false; pr.remove(); return true; },
        revert: () => { const e = pr.current.kind === "session" ? null : pr.find(pr.current); return e ? pr.load(e) : false; },
        init: () => pr.init(),
        exportFile: () => pr.exportFile(),
        importFile: () => pr.startImport(),
        // A patch the page made (from an older format, say): loaded, then
        // saved as one of your presets under its own name (made unique).
        importPatch: (patch) => {
          const res = m.loadPatch({ ...patch, synth: m.info.synth.id });
          if (!res.ok) return { ok: false, error: res.error };
          const base = String(patch.name || "Imported").trim() || "Imported";
          const taken = new Set(pr.entries().map((e) => e.name));
          let name = base;
          for (let k = 2; taken.has(name); k++) name = `${base} (${k})`;
          pr.store(name);
          return { ok: true, name, warnings: res.warnings || [] };
        },
        onChange: (fn) => { pr.listeners.add(fn); return () => pr.listeners.delete(fn); },
      },

      // settings kept for this synth (the browser's storage, or the plugin's
      // shared settings file); not part of the sound
      store: {
        get: (key, fallback) => skStore.get(storeKey(key), fallback),
        set: (key, value) => skStore.set(storeKey(key), value),
      },

      toast: (msg, kind) => app.toast(msg, kind),
      menu: (x, y, items) => app.menu(x, y, items),
      mount: (el, name, opts) => app.mountPart(el, name, opts || {}),
      // Multis (API.md §5b): the part the page's controls edit.
      get part() { return m.part; },
      selectPart: (i) => m.selectPart(i),
      onPart: (fn) => m.onPart(fn),
    };
  }

  // Puts one of the kit's parts into an element of the synth's page.
  mountPart(el, name, opts) {
    let part = null;
    switch (name) {
      case "presets": part = (this.sound || this.presets).root; break;   // a multi synth: the sound bar
      case "keyboard":
        part = this.keyboard.root;
        this.keyboard.typing = opts.typing !== false;
        if (opts.controllers === false) this.keyboard.allowControls(false);   // no pedals or knobs
        {
          // The keyboard's bar takes the tempo and MIDI controls unless the
          // page placed them elsewhere (or asked for no tempo).
          const bar = [];
          if (opts.tempo === false) this.noTempo = true;   // an instrument without a clock
          if (opts.tempo !== false && !this.tempoShown) bar.push(this.tempoEl());
          if (!this.host && opts.midi !== false && !this.midi.root.parentNode) bar.push(this.midi.root);
          if (bar.length) this.keyboard.addToBar(...bar);
        }
        break;
      case "midi": part = this.host ? null : this.midi.root; break;   // the DAW routes MIDI in the plugin
      case "tempo": part = this.tempoEl(); if (opts.space === false) this.spacePlays = false; break;
      case "hostbar":
        // Filled in once mount() returns, with whatever the page didn't place.
        if (opts) this.hostBarOpts = { ...(this.hostBarOpts || {}), ...opts };
        this.hostBarEl = el;
        return el;
      case "rack":
      case "multi":   // (the old name)
        // The voices (API.md §9): strips, Layers and splits, Add voice. The
        // page's own controls follow sk.part, so the open voice shows only
        // its preset bar.
        if (!this.rack) this.rack = new Rack(this, null);
        part = this.rack.root;
        break;
      case "output": part = this.outputEl; break;
      case "panic": part = this.panicEl; break;
      case "bypass": part = this.bypassBtn; break;
      case "undo": part = this.undoEl; break;
      case "theme": part = this.themeBtn; break;
      case "preferences": part = this.prefsBtn; break;
      case "panels": {
        const p = new Panels(this);
        part = p.build(opts.sections ? opts : (this.layout.sections ? this.layout : null));
        this.reportProblems(p.problems);
        break;
      }
      case "section": {
        const p = new Panels(this);
        part = p.section(opts);
        this.reportProblems(p.problems);
        break;
      }
      case "control": {
        const p = new Panels(this);
        part = p.control(opts);
        this.reportProblems(p.problems);
        break;
      }
      default:
        this.toast(`mount: there's no part called "${name}"`, "warn");
        return null;
    }
    if (part && el) el.append(part);
    if (name === "keyboard") requestAnimationFrame(() => this.keyboard.layout());
    // Controls added after boot get their modulation rings too.
    const ringed = this.controls.filter((c) => c.modulated && !c.ringed);
    for (const c of ringed) c.ringed = true;
    if (ringed.length) this.modMeters.on((mm) => { for (const c of ringed) c.modulated(mm.active ? mm.param(c.p.index) : NaN); });
    return part;
  }

  reportProblems(list) {
    if (this.pageProblems) this.pageProblems.push(...list);
    else for (const p of list) this.toast(p.msg || p, p.kind || "warn");
  }

  // ---- custom widgets (ui/custom.js) ---------------------------------------

  customWidget(spec) {
    const el = h("div", { class: "ctl ctl-custom" });
    const m = this.model;
    const ctx = {
      spec,
      param: (id) => m.param(id),
      get: (id) => m.get(id),
      set: (id, v) => m.set(id, v, "ui"),
      format: (id, v) => m.format(id, v),
      onParam: (id, fn) => { const off = m.on(id, fn); fn(m.get(id)); return off; },
      enabled: (id) => this.enable.enabled(id),
      onEnabled: (id, fn) => this.enable.onEnabled(id, fn),
      custom: (id) => m.custom(id),
      setCustom: (id, v) => m.setCustom(id, v),
      onCustom: (id, fn) => { const off = m.onCustom(id, fn); fn(m.custom(id)); return off; },
      onMeter: (id, fn) => this.modMeters.onSource(id, fn),
      noteOn: (n, v = 100) => this.noteOn(n, v),
      noteOff: (n, v = 64) => this.noteOff(n, v),
      send: (id, ...values) => this.sendMessage(id, values),
      sendTo: (to, id, ...values) => this.sendMessage(id, values, to),
      onMessage: (id, fn, opts) => this.onMessage(id, fn, opts),
      arpGenerate: (settings) => m.arpGenerate(settings),
      toast: (msg, kind) => this.toast(msg, kind),
    };
    try { this.widgets.get(spec.type)(el, ctx); }
    catch (err) { console.error(err); el.textContent = `Widget "${spec.type}" failed: ${err.message}`; el.classList.add("is-broken"); }
    return el;
  }
}

// ---- boot ---------------------------------------------------------------------

(async () => {
  const root = document.getElementById("app");
  try {
    const data = JSON.parse(document.getElementById("sk-data").textContent);
    const bytes = skBase64ToBytes(data.wasm);
    const model = await Model.create(bytes);
    document.title = model.info.synth.name;
    const app = new App(model, bytes, data.layout, data.pack);
    app.boot(root);
    window.synthkit = {
      app,
      model,
      prefs: skPrefs,   // (Preferences, for tests)
      evalCurve: skEvalCurve,
      // A multi renders as it is (every part and the zones); otherwise the one patch.
      renderOffline: async (opts = {}) => {
        const pack = app.pack ? await app.pack.load() : undefined;
        return Audio.renderOffline(bytes, model.multi
          ? { pack, multi: JSON.stringify(model.multiSave()), ...opts }
          : { pack, patch: JSON.stringify(model.savePatch()), custom: model.customSnapshot(), ...opts });
      },
    };
  } catch (err) {
    console.error(err);
    root.removeAttribute("aria-busy");
    root.append(h("div", { class: "fatal" },
      h("h1", { text: "This synth couldn't start" }),
      h("p", { text: String(err && err.message || err) }),
      h("p", { text: "Try a recent Chrome, Edge, Firefox or Safari. If it keeps happening, the browser console has the details." })));
  }
})();
