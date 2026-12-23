// Checks the page's plugin mode in headless Chromium, with a stand-in for
// JUCE's web view bridge that records what the page sends and plays the
// plugin's side:
//   node web/test/plugin-ui-test.cjs <synth.html> <out dir>
// The real web view is exercised by the plugin build itself (see CI); this
// covers the message protocol between page and plugin (plugin/Editor.cpp).
const { chromium } = require("playwright");
const fs = require("fs");
const path = require("path");

async function main() {
  const [html, outDir] = process.argv.slice(2);
  fs.mkdirSync(outDir, { recursive: true });
  const browser = await chromium.launch();
  const failures = [];
  const fail = (m) => { failures.push(m); console.log("  FAIL  " + m); };
  const pass = (m) => console.log("  PASS  " + m);
  const check = (ok, good, bad) => (ok ? pass(good) : fail(bad));

  const page = await browser.newPage({ viewport: { width: 1240, height: 820 } });
  const errors = [];
  page.on("console", (m) => { if (m.type() === "error" && !/Failed to load resource/.test(m.text())) errors.push(m.text()); });
  page.on("pageerror", (e) => errors.push(String(e)));

  // What the plugin injects, and a recording stand-in for window.__JUCE__.
  const startPatch = { synth: "sk-basic", name: "From the DAW", params: { "filter.cutoff": 777, "env1.attack": 0.042 } };
  await page.addInitScript((startPatch) => {
    window.__skHost = {
      format: "VST3", host: "Test host",
      state: { patch: startPatch, ui: { current: { kind: "session", name: "From the DAW" }, dirty: true } },
      store: { "synthkit:theme": "light", "synthkit:sk-basic:presets": { "Mine": { synth: "sk-basic", name: "Mine", params: { "filter.cutoff": 1500 } } } },
    };
    const listeners = new Map();
    window.__sent = [];
    window.__JUCE__ = { backend: {
      addEventListener: (id, fn) => { if (!listeners.has(id)) listeners.set(id, []); listeners.get(id).push(fn); },
      emitEvent: (id, payload) => window.__sent.push(JSON.parse(JSON.stringify({ id, ...payload }))),
    } };
    window.__deliver = (msg) => (listeners.get("sk") || []).forEach((fn) => fn(JSON.parse(JSON.stringify(msg))));
  }, startPatch);

  await page.goto("file://" + path.resolve(html));
  await page.waitForFunction(() => window.synthkit && window.synthkit.model, null, { timeout: 15000 });
  // (The unsaved-changes question would stop the imports and loads below; multi-test.cjs tests it.)
  await page.evaluate(() => window.synthkit.prefs.set({ warnUnsaved: false }));
  await page.waitForTimeout(200);
  const sent = (t) => page.evaluate((t) => window.__sent.filter((m) => !t || m.t === t), t);
  const clear = () => page.evaluate(() => { window.__sent.length = 0; });
  const get = (id) => page.evaluate((id) => window.synthkit.model.get(id), id);

  // 1. Starts from the plugin's sound, without sending it back.
  check(Math.abs((await get("filter.cutoff")) - 777) < 1 && Math.abs((await get("env1.attack")) - 0.042) < 1e-4,
    "page starts from the plugin's sound", `page started with cutoff ${await get("filter.cutoff")}`);
  const presetLabel = await page.evaluate(() => document.querySelector(".preset-select").selectedOptions[0].textContent);
  check(/From the DAW/.test(presetLabel), "preset bar shows the plugin's preset name", `preset bar shows "${presetLabel}"`);
  check((await sent("patch")).length === 0 && (await sent("param")).length === 0, "nothing echoed back on start",
    `sent on start: ${JSON.stringify(await sent())}`);

  // 2. Plugin-only layout.
  const layout = await page.evaluate(() => ({
    banner: document.querySelector(".start-banner").hidden,
    play: !!document.querySelector(".play-btn") && document.querySelector(".play-btn").isConnected,
    midi: !!document.querySelector(".midi") && document.querySelector(".midi").isConnected,
    theme: document.documentElement.dataset.theme,
  }));
  check(layout.banner && !layout.play && !layout.midi, "no start banner, play button or Web MIDI in the plugin",
    `layout: ${JSON.stringify(layout)}`);
  check(layout.theme === "light", "settings come from the plugin's store", `theme ${layout.theme}`);

  // 3. A knob drag is one gesture with values in between.
  await clear();
  await page.evaluate(() => document.querySelector('[data-param="filter.cutoff"]').scrollIntoView({ block: "center" }));
  const dial = await page.locator('[data-param="filter.cutoff"] .knob-dial').boundingBox();
  await page.mouse.move(dial.x + dial.width / 2, dial.y + dial.height / 2);
  await page.mouse.down();
  await page.mouse.move(dial.x + dial.width / 2, dial.y - 40, { steps: 5 });
  await page.mouse.up();
  // (The preset bar's "meta" note can arrive at any moment from its own
  // timer; it isn't part of the drag.)
  const drag = (await sent()).filter((m) => m.t !== "meta");
  const idx = await page.evaluate(() => window.synthkit.model.param("filter.cutoff").index);
  const kinds = drag.map((m) => m.t);
  const ok3 = kinds[0] === "gesture" && drag[0].on === true && drag[0].i === idx && kinds[kinds.length - 1] === "gesture" &&
    drag[drag.length - 1].on === false && drag.filter((m) => m.t === "param" && m.i === idx).length >= 2;
  check(ok3, "knob drag sends gesture start, values, gesture end", `drag sent ${JSON.stringify(kinds)}`);
  const lastV = drag.filter((m) => m.t === "param").pop();
  check(lastV && Math.abs(lastV.v - (await get("filter.cutoff"))) < 1e-3, "sent value matches the page", "sent value differs from the page");

  // 4. Automation from the DAW moves the knob without echoing.
  await clear();
  await page.evaluate((i) => window.__deliver({ t: "params", changes: [[i, 3000]] }), idx);
  const shown = await page.evaluate(() => document.querySelector('[data-param="filter.cutoff"] .ctl-value').textContent);
  check(Math.abs((await get("filter.cutoff")) - 3000) < 1 && /^3(\.00)? kHz$/.test(shown) && (await sent("param")).length === 0,
    "host automation updates the knob and isn't sent back", `after automation: ${await get("filter.cutoff")}, "${shown}", sent ${JSON.stringify(await sent())}`);

  // 4b. Undo reaches the plugin too; automation isn't a step to undo.
  await page.evaluate(() => window.synthkit.model.set("filter.cutoff", 1200, "ui"));
  await clear();
  await page.evaluate(() => window.synthkit.app.history.undo());
  const undoSent = (await sent("param")).filter((m) => m.i === idx).pop();
  check(Math.abs((await get("filter.cutoff")) - 3000) < 1 && undoSent && Math.abs(undoSent.v - 3000) < 1,
    "undo goes back past the page's change (not the DAW's) and tells the plugin", `after undo: ${await get("filter.cutoff")}, sent ${JSON.stringify(undoSent)}`);

  // 5. The DAW loads a project (and earlier steps no longer apply). Basic is a
  // multi synth (API.md §5b), so the plugin sends a whole multi and the top bar
  // is the sound bar.
  await clear();
  await page.evaluate(() => window.__deliver({ t: "state", multi: { format: "sk.multi", version: 1, synth: "sk-basic",
    parts: [{ patch: { synth: "sk-basic", name: "Pluck", params: { "filter.cutoff": 260 } } }] }, ui: {} }));
  const label5 = await page.evaluate(() => document.querySelector(".sound-select").selectedOptions[0].textContent);
  check(Math.abs((await get("filter.cutoff")) - 260) < 1 && label5 === "Pluck" && (await sent("multi")).length === 0,
    "a project load from the DAW shows its sound (factory name recognised)", `after state: cutoff ${await get("filter.cutoff")}, "${label5}", sent ${JSON.stringify((await sent()).map((m) => m.t))}`);

  // The A/B bypass (API.md §8): a message to the plugin, not a parameter.
  await clear();
  await page.click(".bypass-btn");
  await page.click(".bypass-btn");
  const byp = await sent("fxBypass");
  check(byp.length === 2 && byp[0].on === true && byp[1].on === false && (await sent("param")).length === 0,
    "Bypass FX tells the plugin (on, then off) and moves no parameter", JSON.stringify(await sent()));
  check(!(await page.evaluate(() => window.synthkit.app.history.canUndo)), "a project load from the DAW starts a fresh undo history", "undo steps survived a project load");

  // 6. Picking a preset sends the sound (one part playing it) and notes the preset for the project.
  await clear();
  await page.selectOption(".sound-select", "p:user:Mine");
  const p6 = await sent("multi"), m6 = await sent("meta");
  check(p6.length === 1 && JSON.parse(p6[0].json).parts[0].patch.params["filter.cutoff"] === 1500, "picking a preset sends its sound to the plugin",
    `preset pick sent ${JSON.stringify(p6)}`);
  await page.waitForTimeout(500);   // the session note is debounced
  const meta = (await sent("meta")).pop() || (m6 || []).pop();
  check(meta && meta.ui.current.kind === "user" && meta.ui.current.name === "Mine", "the plugin is told which preset is showing",
    `meta ${JSON.stringify(meta)}`);

  // 7. Saving a preset writes the shared store; another window's save shows up.
  await clear();
  await page.click('button[title="Save sound"]');
  const st = await sent("store");
  check(st.some((m) => m.key === "synthkit:sk-basic:presets" && m.value.Mine), "saving writes presets to the plugin's store",
    `save sent ${JSON.stringify(st.map((m) => m.key))}`);
  await page.evaluate(() => window.__deliver({ t: "store", key: "synthkit:sk-basic:presets", value: {
    Mine: { synth: "sk-basic", name: "Mine", params: {} }, "Other window": { synth: "sk-basic", name: "Other window", params: {} } } }));
  const opts = await page.evaluate(() => [...document.querySelectorAll(".sound-select option")].map((o) => o.textContent));
  check(opts.includes("Other window"), "a preset saved in another plugin window appears", `options ${JSON.stringify(opts)}`);

  // 8. On-screen keyboard plays through the plugin.
  await clear();
  const key = await page.locator(".keys .key").first().boundingBox();
  await page.mouse.click(key.x + key.width / 2, key.y + key.height - 10);
  const midi = await sent("midi");
  check(midi.length >= 2 && (midi[0].d[0] & 0xf0) === 0x90 && (midi[1].d[0] & 0xf0) === 0x80, "on-screen keys send note on/off to the plugin",
    `keys sent ${JSON.stringify(midi)}`);

  // 9. Meters, including NaN-as-null mod values and the DAW's time signature.
  // Layout: sources, then one per parameter (null = not modulated), then (phase, value) per shape.
  const nm = await page.evaluate(() => ({ src: window.synthkit.model.mod.sources.length, par: window.synthkit.model.params.length, shp: window.synthkit.model.mod.shapes }));
  await page.evaluate((nm) => window.__deliver({ t: "meter", voices: 2, limiterDb: 0, peak: 0.5, beat: 1.2, playing: true, bpm: 97.5, num: 3, den: 4,
    scope: Array.from({ length: 1024 }, (_, i) => Math.sin(i / 20) * 0.5),
    mod: [...Array(nm.src).fill(0.25), ...Array.from({ length: nm.par }, (_, i) => (i % 3 ? null : 0.4)), ...Array(nm.shp).fill([0.5, 0.7]).flat()] }), nm);
  await page.waitForTimeout(100);
  const m9 = await page.evaluate(() => ({ voices: document.querySelector(".voice-count").textContent, tempo: document.querySelector(".tempo-readout").textContent,
    beats: document.querySelectorAll(".beats .beat").length }));
  check(m9.voices === "2 voices" && /97\.5 BPM/.test(m9.tempo) && /3\/4/.test(m9.tempo) && m9.beats === 3,
    "meters, tempo and time signature follow the plugin", `meter view ${JSON.stringify(m9)}`);

  // 9b. The spectrum analyser reads the plugin's scope trace at the plugin's
  // sample rate: a 1 kHz sine at half scale peaks at 1 kHz, about -6 dB.
  // Pinning it is a setting kept in the plugin's store.
  await clear();
  await page.click(".spectrum-btn");
  for (let i = 0; i < 12; i++) {
    await page.evaluate(() => window.__deliver({ t: "meter", voices: 1, limiterDb: 0, peak: 0.5, beat: 0, playing: false, bpm: 120, num: 4, den: 4, sampleRate: 44100,
      scope: Array.from({ length: 1024 }, (_, i) => Math.round(Math.sin((2 * Math.PI * 1000 * i) / 44100) * 0.5 * 10000) / 10000), mod: [] }));
    await page.waitForTimeout(40);
  }
  const sp = await page.evaluate(() => {
    const s = window.synthkit.app.spectrum;
    if (!s.curve.cols) return null;
    let mi = 0;
    for (let i = 0; i < s.curve.cols.length; i++) if (s.curve.cols[i] > s.curve.cols[mi]) mi = i;
    return { hz: s.xToHz(mi + 0.5, s.curve.cols.length), db: s.curve.cols[mi], open: !s.root.hidden };
  });
  check(sp && sp.open && Math.abs(sp.hz - 1000) < 60 && Math.abs(sp.db + 6) < 1.5,
    `spectrum follows the plugin's scope (peak ${sp && sp.hz.toFixed(0)} Hz, ${sp && sp.db.toFixed(1)} dB)`, `spectrum from the plugin's scope: ${JSON.stringify(sp)}`);
  await page.click(".spectrum-pop .pop-pin");
  const pinStore = (await sent("store")).filter((m) => m.key === "synthkit:spectrumPinned");
  check(pinStore.length === 1 && pinStore[0].value === true, "pinning the spectrum is kept in the plugin's settings", `store messages: ${JSON.stringify(pinStore)}`);
  await page.click(".spectrum-pop .pop-close");

  // 10. Modulation and shape edits go to the plugin.
  await clear();
  await page.evaluate(() => { const m = window.synthkit.model; const r = m.routes(); r.push({ src: "lfo1", dst: "filter.cutoff", amt: 0.3 }); m.setRoutes(r); });
  await page.evaluate(() => { const m = window.synthkit.model; const s = m.shapes(); s[0].curves[0] = { points: [[0, 0, 0, 0], [1, 1, 0, 0]] }; m.setShapes(s); });
  const mod = await sent("mod"), shp = await sent("shapes");
  check(mod.length === 1 && JSON.parse(mod[0].json).some((r) => r.src === "lfo1") && shp.length === 1,
    "mod matrix and shape edits are sent to the plugin", `sent mod ${mod.length}, shapes ${shp.length}`);

  // 11. Export and import go through the plugin's file dialogs.
  await clear();
  await page.click('button[title="More sound actions"]');
  await page.click('.menu-item:has-text("Export to file")');
  await page.click('button[title="More sound actions"]');
  await page.click('.menu-item:has-text("Import from file")');
  const ex = await sent("export"), im = await sent("import");
  check(ex.length === 1 && JSON.parse(ex[0].json).synth === "sk-basic" && im.length === 1, "export and import ask the plugin for file dialogs",
    `sent ${JSON.stringify((await sent()).map((m) => m.t))}`);
  check(im[0].kind === "sound", "the sound bar's import is marked as a sound (a preset or a multi)", `import ${JSON.stringify(im[0])}`);
  await clear();
  await page.evaluate(() => window.__deliver({ t: "imported", kind: "sound", file: "Bass.json", text: JSON.stringify({ synth: "sk-basic", name: "Imported bass", params: { "filter.cutoff": 400 } }) }));
  const imported = await sent("store"), patch11 = await sent("multi");
  check(Math.abs((await get("filter.cutoff")) - 400) < 1 && imported.some((m) => m.value && m.value["Imported bass"]) && patch11.length === 1,
    "an imported file loads, plays and is saved as a preset", `after import: cutoff ${await get("filter.cutoff")}, sent ${JSON.stringify((await sent()).map((m) => m.t))}`);

  // 12. Logs from the plugin show as toasts.
  await page.evaluate(() => window.__deliver({ t: "log", msg: "Saved Bass.json", kind: "info" }));
  check(await page.evaluate(() => [...document.querySelectorAll(".toast")].some((t) => t.textContent === "Saved Bass.json")),
    "messages from the plugin show as toasts", "plugin message didn't show");

  // 13. Synth messages (API.md §9b) go to the plugin by index, and come back.
  await clear();
  await page.locator(".ctl-custom button", { hasText: "Clear echoes" }).click();
  const msgs = await sent("msg");
  const clearIndex = await page.evaluate(() => window.synthkit.model.info.messages.indexOf("delay.clear"));
  check(msgs.length === 1 && msgs[0].i === clearIndex && Array.isArray(msgs[0].v),
    "a synth message goes to the plugin", `sent ${JSON.stringify(msgs)}`);
  const clearedIndex = await page.evaluate(() => window.synthkit.model.info.messages.indexOf("delay.cleared"));
  await page.evaluate((i) => window.__deliver({ t: "msgs", list: [[i, [4]]] }), clearedIndex);
  check(await page.evaluate(() => document.querySelector(".clear-note").textContent === "Cleared"),
    "the synth's answer reaches the page", "delay.cleared from the plugin didn't show");

  // 14. A multi in the plugin (API.md §5b): the rack is there, the DAW's multi loads
  // without echo, and part-aware messages carry the part.
  check(await page.evaluate(() => !!document.querySelector(".rack .single-tab") && !!document.querySelector("header .sound")), "the sound menu and the rack show in the plugin", "no rack in plugin mode");
  const factoryMulti = await page.evaluate(() => window.synthkit.model.info.multis.map((m) => m.multi).find((m) => m && m.parts.length >= 2));
  check(!!factoryMulti, "the synth has a multi with two parts to test with", "no two-part factory multi");
  await clear();
  await page.evaluate((mu) => window.__deliver({ t: "state", multi: mu, ui: { part: 1, currents: {}, dirtyParts: [] } }), factoryMulti);
  const l14 = await page.evaluate(() => ({ parts: window.synthkit.model.layout().parts.length, part: window.synthkit.model.part }));
  check(l14.parts === factoryMulti.parts.length && l14.part === 1, "the DAW's multi loads, with the part the window had selected",
    `after multi state: ${JSON.stringify(l14)}`);
  check((await sent()).filter((m) => m.t !== "meta" && m.t !== "select" && m.key !== "synthkit:keyboard:velocity").length === 0,   // (saved a moment after it was last changed)
    "a multi from the DAW isn't echoed back", `sent ${JSON.stringify((await sent()).map((m) => m.t))}`);
  check(await page.evaluate(() => window.synthkit.app.sound.mode === "multi" && document.querySelectorAll(".voice-tab").length === 2),
    "a two-part multi from the DAW (saved before the modes) shows as a multi", "not a multi");
  // The mode comes with the window's state: one part can be a multi (Make Multi) or a single voice.
  const onePart = { ...factoryMulti, parts: factoryMulti.parts.slice(0, 1), zones: [{ part: 0, key: [0, 127] }] };
  const modeAfter = async (sound) => {
    await page.evaluate(([mu, sound]) => window.__deliver({ t: "state", multi: mu, ui: { part: 0, currents: {}, dirtyParts: [], sound } }), [onePart, sound]);
    return page.evaluate(() => ({ mode: window.synthkit.app.sound.mode, tabs: document.querySelectorAll(".voice-tab").length, single: !!document.querySelector(".single-tab"), name: window.synthkit.app.sound.shown().name }));
  };
  const asMulti = await modeAfter({ mode: "multi", current: { kind: "session", name: "Lone pad" }, baseline: null });
  check(asMulti.mode === "multi" && asMulti.tabs === 1 && asMulti.name === "Lone pad", "a one-part multi saved as a multi in the DAW comes back a multi", JSON.stringify(asMulti));
  const asSingle = await modeAfter({ mode: "single", current: { kind: "session", name: "Untitled multi" }, baseline: null });
  check(asSingle.mode === "single" && asSingle.single && asSingle.tabs === 0, "…and one saved as a single voice comes back single", JSON.stringify(asSingle));
  const legacy = await modeAfter(undefined);
  check(legacy.mode === "single", "a one-part state from before the modes is a single voice", JSON.stringify(legacy));
  await page.evaluate((mu) => window.__deliver({ t: "state", multi: mu, ui: { part: 1, currents: {}, dirtyParts: [] } }), factoryMulti);

  await clear();
  await page.evaluate(() => window.synthkit.model.set("filter.cutoff", 1234, "ui"));
  const p14 = (await sent("param")).pop();
  check(p14 && p14.p === 1, "a knob on part 2 sends its part", `param message ${JSON.stringify(p14)}`);
  await clear();
  await page.evaluate(() => window.synthkit.model.selectPart(0));
  check((await sent("select")).some((m) => m.p === 0), "selecting a part tells the plugin", `sent ${JSON.stringify(await sent())}`);

  // Messages in a multi (API.md §9b): sk.send names the selected part,
  // sk.sendTo a part or every part ("to": -1); a voice's answer carries its
  // part, and only { parts: "all" } hears a part that isn't selected.
  await clear();
  const m14 = await page.evaluate(async (i) => {
    const app = window.synthkit.app;
    app.sendMessage("delay.clear");
    app.sendMessage("delay.clear", [], 1);
    app.sendMessage("delay.clear", [], "all");
    const sel = [], all = [];
    const off1 = app.onMessage("delay.cleared", () => sel.push(1));
    const off2 = app.onMessage("delay.cleared", (...v) => all.push(v[v.length - 1]), { parts: "all" });
    window.__deliver({ t: "msgs", list: [[i, [], 1], [i, [], 0]] });
    off1(); off2();
    return { sel: sel.length, all };
  }, clearedIndex);
  const sent14 = (await sent("msg")).map((m) => (m.to !== undefined ? `to ${m.to}` : `p ${m.p}`));
  check(JSON.stringify(sent14) === JSON.stringify(["p 0", "to 1", "to -1"]), "sk.send goes to the selected part, sk.sendTo to a part or to all of them", `sent ${JSON.stringify(sent14)}`);
  check(m14.sel === 1 && JSON.stringify(m14.all) === "[1,0]", "answers from the plugin carry their part: the selected part's listener hears only its own", JSON.stringify(m14));

  // Automation of part 2's knob while part 1 is shown: applied to part 2, not shown on part 1.
  await clear();
  const before14 = await get("filter.cutoff");
  await page.evaluate((i) => window.__deliver({ t: "params", changes: [[i, 4321, 1]] }), idx);
  check(Math.abs((await get("filter.cutoff")) - before14) < 1e-3, "automation of another part leaves the shown part alone", "part 1's cutoff moved");
  await page.evaluate(() => window.synthkit.model.selectPart(1));
  check(Math.abs((await get("filter.cutoff")) - 4321) < 1, "…and the other part got it", `part 2 cutoff ${await get("filter.cutoff")}`);
  check((await sent("param")).length === 0, "host automation of a part isn't sent back", `sent ${JSON.stringify(await sent("param"))}`);

  // The DAW mutes a part (mix parameter); the page's layout follows without echo.
  await clear();
  await page.evaluate(() => { const l = window.synthkit.model.layout(); l.parts[0].mute = true; window.__deliver({ t: "layout", json: l }); });
  check(await page.evaluate(() => window.synthkit.model.layout().parts[0].mute === true) && (await sent("layout")).length === 0,
    "a mute set by the DAW shows in the page, not echoed", `layout ${JSON.stringify(await page.evaluate(() => window.synthkit.model.layout().parts[0]))}, sent ${JSON.stringify((await sent()).map((m) => m.t))}`);
  await clear();
  await page.evaluate(() => { const l = window.synthkit.model.layout(); l.parts[0].mute = false; window.synthkit.model.setLayout(l); });
  const lay14 = await sent("layout");
  check(lay14.length === 1 && !JSON.parse(lay14[0].json).parts[0].mute, "a layout edit in the page goes to the plugin", `sent ${JSON.stringify(lay14)}`);

  // Multi files go through the plugin's dialogs, and are told apart from patches.
  await clear();
  await page.evaluate(() => window.synthkit.app.sound.exportFile());
  const exm = (await sent("export")).pop();
  check(exm && exm.kind === "multi" && JSON.parse(exm.json).format === "sk.multi", "exporting a multi sends it, marked as a multi", `export ${JSON.stringify(exm && exm.kind)}`);
  await clear();
  await page.evaluate((mu) => window.__deliver({ t: "imported", kind: "sound", file: "x.multi.json", text: JSON.stringify(mu) }), factoryMulti);
  const mm = await sent("multi");
  check(mm.length === 1 && JSON.parse(mm[0].json).format === "sk.multi", "an imported multi loads and goes to the plugin", `sent ${JSON.stringify((await sent()).map((m) => m.t))}`);
  await page.waitForTimeout(500);
  const meta14 = (await sent("meta")).pop();
  check(meta14 && typeof meta14.ui.part === "number" && meta14.ui.currents && Array.isArray(meta14.ui.dirtyParts) && meta14.ui.sound && meta14.ui.sound.current,
    "the plugin is told the part, presets and changes per part, and the sound's name",
    `meta ${JSON.stringify(meta14)}`);

  // Recording automation: the plugin is told what's armed; the moves it heard become a curve.
  await clear();
  await page.evaluate(() => {
    const m = window.synthkit.model, b = m.custom("sk.seq");
    m.set("arp.on", 2);
    b.patterns[0] = { steps: 8, notes: [[0, 12, 8, 100]] };
    b.auto = [{ id: 1, target: "sk.pitch", mode: "set", snap: "semitones", follow: "held" }];
    m.setCustom("sk.seq", b);
  });
  const part15 = await page.evaluate(() => window.synthkit.model.part);
  await page.evaluate(() => document.querySelector(".auto-c1 .auto-rec").click());
  const arm15 = (await sent("autoArm")).pop();
  check(arm15 && arm15.layer === 1 && arm15.p === part15 && arm15.low === -12 && arm15.mid === 0 && arm15.high === 12 && arm15.step === 1, "Record arms the curve in the plugin, with what the wheels do", JSON.stringify(arm15));
  await clear();
  await page.evaluate((p) => window.__deliver({ t: "autoMoves", list: [[p, 0, 1, 0, 6.02, 3], [p, 1, 1, 0, 7.01, 5], [p, 1, 1, 0, 8.4, 5], [p, 2, 1, 0, 9.03, 5]] }), part15);
  const pts15 = await page.evaluate(() => window.synthkit.model.custom("sk.seq").patterns[0].auto["1"]);
  const order15 = (await sent()).map((m) => m.t).filter((t) => t === "custom" || t === "autoWritten");
  check(JSON.stringify(pts15) === JSON.stringify([[0, 5, 1], [1, 0, 1], [6, 3, 1], [7, 5, 1]]) && order15.join() === "custom,autoWritten", "a take that runs past the loop's end becomes the curve, then the plugin is told", JSON.stringify({ pts15, order15 }));
  await clear();
  await page.evaluate(() => window.synthkit.model.selectPart(0));
  check((await sent("autoArm")).some((m) => m.layer === 0 && m.p === part15), "showing another part disarms it", JSON.stringify(await sent("autoArm")));

  await page.screenshot({ path: path.join(outDir, "ui-plugin.png") });
  check(errors.length === 0, "no console errors in plugin mode", `console errors: ${errors.join(" | ")}`);
  await browser.close();
  if (failures.length) { console.log(`FAILED: ${failures.length}`); process.exit(1); }
  console.log("OK");
}

main().catch((e) => { console.error(e); process.exit(1); });
