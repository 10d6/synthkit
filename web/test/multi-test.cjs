// Headless-Chromium checks for the sound menu and the rack (API.md §5b, §9)
// on a synth with features.multi:
//   node web/test/multi-test.cjs <synth.html> <out dir> [multi scenario.json …]
// The first scenario is written as web-render.f32, the others as
// web-render-<name>.f32, for web/test/compare.py against the native renderer.
// A single voice and Make Multi; a multi's voice tabs (selecting, adding,
// removing, renaming), the Layers and FX popovers (pinning), and their independent
// state, the zone editor (fields, dragging,
// keyboard), undo, saved multis, the session, edits reaching the audio
// thread tagged with their part, and a split rendered through the real
// AudioWorklet.
const { chromium } = require("playwright");
const fs = require("fs");
const path = require("path");

async function main() {
  const [html, outDir, ...scenarioPaths] = process.argv.slice(2);
  fs.mkdirSync(outDir, { recursive: true });
  const url = "file://" + path.resolve(html);
  const browser = await chromium.launch({ args: ["--autoplay-policy=no-user-gesture-required"] });
  const failures = [];
  const fail = (m) => { failures.push(m); console.log("  FAIL  " + m); };
  const pass = (m) => console.log("  PASS  " + m);
  const check = (ok, m, detail) => (ok ? pass(m) : fail(m + (detail !== undefined ? ` (${JSON.stringify(detail)})` : "")));

  const context = await browser.newContext({ viewport: { width: 1440, height: 1000 } });
  const page = await context.newPage();
  const errors = [];
  page.on("console", (m) => { if (m.type() === "error" && !/Failed to load resource/.test(m.text())) errors.push(m.text()); });
  page.on("pageerror", (e) => errors.push(String(e)));
  const boot = async () => {
    await page.goto(url);
    await page.waitForFunction(() => window.synthkit && window.synthkit.model, null, { timeout: 15000 });
    await page.waitForTimeout(200);
  };
  const ev = (fn, arg) => page.evaluate(fn, arg);
  await boot();
  await ev(() => localStorage.clear());
  await boot();

  // ---- effects: a panel's power (layout "power") and the A/B bypass (API.md §8, §9) ---------
  {
    check(await ev(() => !!document.querySelector('.panel .power-btn[data-param="delay.on"]') && !!document.querySelector('.panel .power-btn[data-param="reverb.on"]')),
      "the Delay and Reverb panels have a power switch in their titles");
    check(await ev(() => ![...document.querySelectorAll(".panel-title")].some((t) => t.textContent.trim() === "More")), "the power parameters don't fall into More");
    const depth = await ev(() => window.synthkit.model.history.undoStack.length);
    await page.click('.power-btn[data-param="delay.on"]');
    check(await ev(() => window.synthkit.model.get("delay.on") === 0 && document.querySelector('.power-btn[data-param="delay.on"]').getAttribute("aria-checked") === "false" &&
      document.querySelector('.power-btn[data-param="delay.on"]').closest(".panel").classList.contains("is-off")),
      "the power switch turns the effect off (and the panel dims)");
    await page.waitForTimeout(50);
    check(await ev(() => document.querySelector('.panel [data-param="delay.mix"]').classList.contains("is-disabled") &&
      window.synthkit.app.enable.why("delay.mix") === "Turn on Delay to use this."),
      "its controls are greyed out while it's off");
    await ev(() => window.synthkit.model.history.undo());
    check(await ev(() => window.synthkit.model.get("delay.on") === 1) && await ev(() => window.synthkit.model.history.undoStack.length) === depth, "undo turns it back on (it's part of the patch)");
    // The A/B bypass: no parameter, no undo step, lit while on.
    check(await ev(() => !!document.querySelector("header.top .bypass-btn")), "the header has Bypass FX");
    await page.click(".bypass-btn");
    check(await ev(() => window.synthkit.app.fxBypass === true && document.querySelector(".bypass-btn").getAttribute("aria-pressed") === "true" &&
      window.synthkit.model.get("delay.on") === 1 && window.synthkit.model.history.undoStack.length) === depth, "Bypass FX is a listening switch: lit, nothing saved, no undo step");
    await page.click(".bypass-btn");
    check(await ev(() => window.synthkit.app.fxBypass === false && document.querySelector(".bypass-btn").getAttribute("aria-pressed") === "false"), "and clicks back off");
    // The metronome (API.md §7): beside Play; on starts the clock; its sound,
    // volume and accent reach the engine and are kept as a page setting.
    await ev(() => {
      const a = window.synthkit.app.audio;
      a.sentLog = [];
      const send = a.send.bind(a);
      a.send = (m) => { a.sentLog.push(m); return send(m); };
      if (window.synthkit.app.transport.playing) window.synthkit.app.togglePlay();
    });
    const lastMetro = () => ev(() => [...window.synthkit.app.audio.sentLog].reverse().find((m) => m.t === "metronome") || null);
    check(await ev(() => !!document.querySelector(".tempo .metro-btn") && !!document.querySelector(".tempo .metro-more")), "the tempo bar has the metronome and its menu");
    await page.click(".metro-btn");
    let mt = await lastMetro();
    check(mt && mt.on === true && await ev(() => window.synthkit.app.transport.playing === true &&
      document.querySelector(".metro-btn").getAttribute("aria-pressed") === "true"), "turning it on sends it to the engine and starts the clock", JSON.stringify(mt));
    await page.click(".metro-more");
    check(await ev(() => !!document.querySelector(".metro-pop select.metro-sound")), "▾ opens its sound, volume and accent");
    await page.selectOption(".metro-pop select.metro-sound", { label: "Woodblock" });
    await ev(() => { const v = document.querySelector(".metro-pop .metro-volume"); v.value = "-18"; v.dispatchEvent(new Event("input", { bubbles: true })); });
    await page.click(".metro-pop .metro-accent");
    mt = await lastMetro();
    check(mt && mt.sound === 1 && mt.volume === -18 && mt.accent === false, "sound, volume and accent reach the engine", JSON.stringify(mt));
    check(await ev(() => { const s = JSON.parse(localStorage.getItem("synthkit:metronome") || "{}"); return s.on === true && s.sound === 1 && s.volume === -18 && s.accent === false; }),
      "and are kept as a page setting (not in the sound)");
    check(await ev(() => window.synthkit.model.history.undoStack.length) === depth, "no undo step, nothing marked edited");
    await page.keyboard.press("Escape");
    check(await ev(() => !document.querySelector(".metro-pop")), "Escape closes its menu");
    await page.click(".metro-btn");
    mt = await lastMetro();
    check(mt && mt.on === false && await ev(() => window.synthkit.app.transport.playing === true), "off again (the clock keeps playing)");
    await ev(() => { if (window.synthkit.app.transport.playing) window.synthkit.app.togglePlay(); });
  }

  // ---- the rack: a single voice ------------------------------------------------------------
  const rackState = () => ev(() => ({
    multi: document.querySelector(".rack").classList.contains("is-multi"),
    mode: window.synthkit.app.sound.mode,
    tabs: document.querySelectorAll(".voice-tab").length,
    selected: [...document.querySelectorAll(".voice-tab")].map((t) => t.classList.contains("is-selected")),
    part: window.synthkit.model.part,
  }));
  const tab = (p) => `.voice-tab:nth-child(${p + 1})`;
  const select = async (p) => { await page.click(`${tab(p)} .voice-tab-name`); };
  check(await ev(() => window.synthkit.model.multi === true), "the synth is a multi (features.multi)");
  let rs = await rackState();
  check(!rs.multi && rs.mode === "single" && rs.tabs === 0 && await ev(() => !document.querySelector(".add-voice") || document.querySelector(".add-voice").offsetParent === null) &&
    await ev(() => !!document.querySelector(".rack .sound-body .panels")),
    "a single voice: its tab and the synth's panels, no voice tabs or Add voice", rs);
  check(await ev(() => window.synthkit.app.sound.factoryMultis.length) === 7, "factory multis are embedded in the page");
  check(await ev(() => !!document.querySelector("header.top .sound-menu .sound") && !!document.querySelector("header.top .sound-menu .undo") &&
    !document.querySelector(".rack .sound") && !document.querySelector(".rack .undo")),
    "the sound menu and undo are in the page's header, beside the synth's name");
  // A single voice has no tab: its controls are the first row of its page, as wide as the panels.
  {
    const g = await ev(() => {
      const body = document.querySelector(".rack .sound-body"), head = document.querySelector(".single-head");
      const panels = body && body.querySelector(".panels");
      const r = (e) => e.getBoundingClientRect();
      return { inBody: !!head && head.parentElement === body && body.firstElementChild === head, tabEmpty: !document.querySelector(".sound-tab").children.length,
        headW: head && r(head).width, panelsW: panels && r(panels).width, below: head && panels && r(panels).top >= r(head).bottom };
    });
    check(g.inBody && g.tabEmpty && g.below && Math.abs(g.headW - g.panelsW) < 2,
      "a single voice's controls are its page's first row, as wide as the panels (no tab)", g);
  }
  // The single voice's row, left to right.
  const order = await ev(() => {
    const t = document.querySelector(".single-tab");
    const at = (sel) => { const el = t.querySelector(sel); return el ? [...t.querySelectorAll("*")].indexOf(el) : -1; };
    return [".name-text", ".name-edit", ".meter", ".voice-mute", '[data-param="master"]', '[data-param="sk.pan"]', '[data-param="sk.a4"]', ".voice-num", ".scale-name", ".scale-root", '[aria-label="Interval, in steps"]', ".interval-name"].map(at);
  });
  check(order.every((x, i) => x >= 0 && (i === 0 || x > order[i - 1])), "the single tab: name, rename, meter, M, Volume, Pan, Tune, Transpose, Scale, Interval", order);
  check(await ev(() => !document.querySelector(".single-tab .voice-solo") && document.querySelector(".single-tab .name-text").textContent === "Init"),
    "no Solo on a single voice; the tab shows the voice's name");
  check(await ev(() => document.querySelector('.single-tab [data-param="sk.a4"] .ctl-value').textContent === "0 ct"), "Tune reads in cents");
  check(await ev(() => ![...document.querySelectorAll(".panel-title")].some((t) => t.textContent.trim() === "Output")),
    "the Output panel's place is taken by the tab");
  const groups = await ev(() => [...document.querySelectorAll(".sound-select optgroup")].map((g) => g.label));
  check(groups.includes("Multis") && groups.includes("Pads"), "the sound list has the preset categories and a Multis category", groups);
  check(await ev(() => ![...document.querySelectorAll(".sound .btn")].some((b) => /Previous|Next/.test(b.title))), "no ‹ › beside the sound list");

  // Picking a multi from the sound menu loads the whole sound; picking a preset goes back to one voice.
  await page.selectOption(".sound-select", "m:factory:multis/bass-and-pad.json");
  rs = await rackState();
  check(rs.multi && rs.mode === "multi" && rs.tabs === 2 && rs.selected.filter(Boolean).length === 1 && await page.locator(".multi-tab .pop-toggle-layers").isVisible() &&
    await page.locator(".multi-tab .pop-toggle-fx").isVisible() && await ev(() => document.querySelector(".multi-tab .name-text").textContent === "Bass and pad"),
    "a multi: its tab (name, Layers, FX) and a tab per voice, one selected", rs);
  const warm = await ev(() => { const e = window.synthkit.app.sound.entries().find((x) => x.type === "patch" && x.name === "Warm Pad"); return window.synthkit.app.sound.value(e); });
  await page.selectOption(".sound-select", warm);
  rs = await rackState();
  check(!rs.multi && rs.mode === "single" && rs.part === 0, "a preset from the sound menu: a single voice", rs);
  await ev(() => window.synthkit.model.history.undo());
  rs = await rackState();
  check(await ev(() => window.synthkit.model.layout().parts.length) === 2 && rs.mode === "multi", "loading a sound can be undone (back to the multi)", rs);
  await page.selectOption(".sound-select", warm);

  // ---- Make Multi ----------------------------------------------------------------------------------
  await page.click('.sound button[title="More sound actions"]');
  check(await ev(() => document.querySelector(".menu .menu-item").textContent === "Make Multi…"), "a single voice's More starts with Make Multi…");
  await page.click('.menu-item:has-text("Make Multi")');
  await page.waitForSelector(".sk-dialog");
  check(await ev(() => document.querySelector(".sk-dialog .sk-field").value) === "Warm Pad" &&
    await ev(() => [...document.querySelectorAll(".sk-dialog button")].map((b) => b.textContent).join()) === "Cancel,Make Multi",
    "Make Multi asks for the multi's name, the voice's to start, with Cancel and Make Multi");
  await page.click(".sk-dialog button[data-value=cancel]");
  check((await rackState()).mode === "single", "Cancel leaves the single voice");
  await page.click('.sound button[title="More sound actions"]');
  await page.click('.menu-item:has-text("Make Multi")');
  await page.waitForSelector(".sk-dialog");
  await page.click(".sk-dialog button[data-value=ok]");
  rs = await rackState();
  check(rs.multi && rs.tabs === 1 && rs.selected[0] && await ev(() => window.synthkit.app.sound.shown().name === "Warm Pad" && window.synthkit.app.sound.dirty) &&
    await ev(() => window.synthkit.model.layout().parts.length) === 1 && await page.locator(".sound .preset-dirty").isVisible(),
    "…Make Multi: a multi of that voice, named, marked changed (not saved)", rs);
  check(await ev(() => !document.querySelectorAll(".menu .menu-item").length), "(the menu closed)");
  await page.click('.sound button[title="More sound actions"]');
  check(await ev(() => ![...document.querySelectorAll(".menu .menu-item")].some((b) => /Make Multi/.test(b.textContent))), "a multi's More has no Make Multi");
  await page.keyboard.press("Escape");
  await ev(() => window.synthkit.model.history.undo());
  check((await rackState()).mode === "single", "Make Multi is one undo step");
  await ev(() => window.synthkit.model.history.redo());
  rs = await rackState();
  check(rs.mode === "multi" && await ev(() => window.synthkit.app.sound.shown().name) === "Warm Pad", "…and redo makes the multi again", rs);
  await ev(() => window.synthkit.app.sound.renameMulti("Pad split"));
  check(await ev(() => window.synthkit.app.sound.shown().name === "Pad split" && document.querySelector(".multi-tab .name-text").textContent === "Pad split"),
    "the multi tab's pencil renames the multi");

  // ---- Add voice ------------------------------------------------------------------------------
  const addOpt = (name) => ev((name) => [...document.querySelector(".add-voice-select").options].find((o) => o.textContent === name).value, name);
  check(await ev(() => { const n = document.querySelector(".voice-tabs"); return n.lastElementChild === n.querySelector(".add-voice") &&
    !!(n.querySelector(".voice-tab-list").compareDocumentPosition(n.querySelector(".add-voice")) & Node.DOCUMENT_POSITION_FOLLOWING); }),
    "Add voice is under the voice tabs");
  await page.selectOption(".add-voice-select", await addOpt("Mono Bass"));
  let lay = await ev(() => window.synthkit.model.layout());
  rs = await rackState();
  check(lay.parts.length === 2 && lay.zones.length === 2 && lay.zones[0].part === 0 && JSON.stringify(lay.zones[0].key) === "[28,67]" &&
    lay.zones[1].part === 1 && JSON.stringify(lay.zones[1].key) === "[0,127]",
    "Add voice adds a voice layered over its preset's keys (Mono Bass's zone), as voice 1 (the others move down)", lay);
  check(rs.tabs === 2 && rs.part === 0 && rs.selected[0], "the new voice is selected", rs);
  check(await ev(() => document.querySelectorAll(".voice-tab .name-text")[0].textContent) === "Mono Bass" &&
    await ev(() => window.synthkit.model.getIn(0, "master")) === await ev(() => window.synthkit.app.presets.entries().find((e) => e.name === "Mono Bass").patch.params.master ?? 0),
    "the new voice is the preset, its own volume and all");
  // Each voice tab: name, M, S, Volume, Pan, Tune, Send, meter.
  const tabOrder = await ev(() => {
    const t = document.querySelector(".voice-tab");
    const at = (sel) => { const el = t.querySelector(sel); return el ? [...t.querySelectorAll("*")].indexOf(el) : -1; };
    return [".name-text", ".name-edit", ".voice-mute", ".voice-solo", '[data-param="master"]', '[data-param="sk.pan"]', '[data-param="sk.a4"]', '[data-param="send"]', ".meter"].map(at);
  });
  check(tabOrder.every((x, i) => x >= 0 && (i === 0 || x > tabOrder[i - 1])), "a voice tab: name, rename, M, S, Volume, Pan, Tune, Send, meter", tabOrder);
  check(await ev(() => document.querySelector(".voice-strip .voice-pick-select").selectedOptions[0].textContent) === "Mono Bass" &&
    await ev(() => !!document.querySelector(".voice-strip .voice-save-copy") && !document.querySelector(".voice-strip .name-text")),
    "the selected voice's strip: its preset picker (showing its preset) and Save as new voice, without its name again");

  // ---- Layers and splits and FX: popovers under the multi tab, pinnable -----------------------------
  const pops = () => ev(() => ({
    layers: !document.querySelector(".pop-layers").hidden, fx: !document.querySelector(".pop-fx").hidden,
    layersDocked: !!document.querySelector(".sound-dock .pop-layers"), ui: window.synthkit.model.layout().ui || {},
  }));
  check(!(await pops()).layers && !(await pops()).fx, "Layers and FX start closed");
  await page.click(".pop-toggle-layers");
  let pp = await pops();
  check(pp.layers && !pp.layersDocked && await ev(() => document.querySelector(".pop-toggle-layers").getAttribute("aria-expanded") === "true"), "the Layers button opens Layers and splits, floating", pp);
  await page.click(".pop-toggle-fx");
  pp = await pops();
  check(!pp.layers && pp.fx, "only one floats at a time: FX replaces it", pp);
  await page.mouse.click(1300, 900);
  check(!(await pops()).fx, "a click elsewhere closes a floating popover");
  // Layers and splits selects a zone at first: the last voice added (nothing edited yet).
  const selPart = () => ev(() => { const l = window.synthkit.model.layout(), i = window.synthkit.app.rack.layers.sel; return i >= 0 ? l.zones[i].part : -1; });
  check(await selPart() === 0, "Layers and splits selects the zone of the voice just added", await selPart());
  const undoLabel = await ev(() => window.synthkit.model.history.undoLabel);
  await page.click(".pop-toggle-layers");
  await page.click(".pop-layers .pop-pin");
  pp = await pops();
  check(pp.layers && pp.layersDocked && pp.ui.layersPinned === true && await ev(() => window.synthkit.model.history.undoLabel) === undoLabel,
    "pinning docks it at the top of the page, saved with the multi (not an undo step)", pp);
  await page.mouse.click(1300, 900);
  check((await pops()).layers, "a pinned popover stays open after a click elsewhere");
  await page.screenshot({ path: path.join(outDir, "multi-pinned.png"), fullPage: true });
  check(await ev(() => document.querySelector('.zform .zf:has([aria-label="Zone transpose"])').hidden), "a zone without a transpose doesn't show one (each voice has its own)");
  await ev(() => { const m = window.synthkit.model, l = m.layout(); l.zones[0].transpose = 5; m.setLayout(l); });
  check(await ev(() => !document.querySelector('.zform .zf:has([aria-label="Zone transpose"])').hidden), "…but one that has a transpose (an older multi) shows it, to clear");
  await ev(() => window.synthkit.model.history.undo());
  // Once a voice is edited, it's the one: add a third voice and voice 1's zone is selected.
  await ev(() => window.synthkit.model.setIn(1, "sk.pan", 0.3, "ui"));
  await page.selectOption(".add-voice-select", await addOpt("Init"));
  check(await selPart() === 2, "…after an edit, the zone of the voice last edited (now voice 3), not the one added", await selPart());
  check(await ev(() => window.synthkit.model.part === 0 && window.synthkit.model.nameOf(0) === "Init"), "a new voice goes on top, selected");
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.model.history.undo());
  await select(0);
  // Modulate… on another voice's Pan: that voice is selected, and gets the route.
  {
    const n = () => ev(() => [0, 1].map((p) => window.synthkit.model.routesOf(p).filter((r) => r.dst === "sk.pan").length));
    const was = await n();
    await page.click(`${tab(1)} [data-param="sk.pan"] .knob-dial`, { button: "right" });
    await page.click('.menu-item:has-text("Modulate")');
    await page.click('.pick-pop .pick-cat:text-is("LFOs")');
    await page.click('.pick-pop .pick-item:has-text("LFO 1")');
    const now = await n();
    check(now[0] === was[0] && now[1] === was[1] + 1 && await ev(() => window.synthkit.model.part === 1), "Modulate on another voice's Pan selects it and adds the route there", { was, now });
    await ev(() => window.synthkit.model.history.undo());
    await select(0);
  }

  // Save as new voice: a copy in your presets under a name not taken (a number after it);
  // the voice itself and the multi don't change.
  const sig0 = await ev(() => window.synthkit.app.sound.sig());
  await page.click(".voice-strip .voice-save-copy");
  await page.waitForSelector(".sk-dialog");
  check(await ev(() => document.querySelector(".sk-dialog .sk-field").value) === "Mono Bass 2", "the copy's name: the voice's, with a number as a factory preset has it");
  await page.keyboard.press("Enter");
  check(await ev(() => { const u = window.synthkit.app.presets.user["Mono Bass 2"]; return !!u && u.params && window.synthkit.model.nameOf(0) === "Mono Bass"; }),
    "Save copy keeps it as one of your presets; the voice keeps its name");
  check(await ev(() => window.synthkit.app.sound.sig()) === sig0, "saving a copy doesn't change the multi");
  await page.click(".voice-strip .voice-save-copy");
  await page.waitForSelector(".sk-dialog");
  await page.fill(".sk-dialog .sk-field", "Mono Bass 2");
  check(await page.locator(".sk-dialog .sk-hint").isVisible(), "typing a taken name says what it will be saved as");
  await page.click(".sk-dialog button[data-value=ok]");
  check(await ev(() => !!window.synthkit.app.presets.user["Mono Bass 3"]), "a taken name gets the next number (Mono Bass 3), never replacing one");
  await page.click(".voice-strip .voice-save-copy");
  await page.waitForSelector(".sk-dialog");
  await page.keyboard.press("Escape");
  check(await ev(() => !document.querySelector(".sk-dialog") && Object.keys(window.synthkit.app.presets.user).length === 2), "Escape cancels");

  // ---- another preset for a voice ---------------------------------------------------------
  const pickSel = ".voice-strip .voice-pick-select";
  const pickOpt = (name) => ev(([q, name]) => [...document.querySelector(q).options].find((o) => o.textContent === name).value, [pickSel, name]);
  const zones0 = await ev(() => JSON.stringify(window.synthkit.model.layout().zones));
  const cut0 = await ev(() => window.synthkit.model.getIn(0, "filter.cutoff"));
  // Kept as it is (it's the preset it came from, and a copy was just saved): no question.
  await page.selectOption(pickSel, await pickOpt("Warm Pad"));
  await page.waitForTimeout(100);
  check(await ev(() => !document.querySelector(".sk-dialog") && window.synthkit.model.nameOf(0) === "Warm Pad" && window.synthkit.model.part === 0) &&
    await ev(() => JSON.stringify(window.synthkit.model.layout().zones)) === zones0,
    "picking a preset for an unchanged voice replaces it straight away, keeping its zones; it stays selected");
  await page.click(".voice-strip .voice-pick-step[title='Next preset']");
  await page.waitForTimeout(100);
  check(await ev(() => window.synthkit.model.nameOf(0)) !== "Warm Pad", "› steps to the next preset");
  await ev(() => window.synthkit.model.history.undo());
  check(await ev(() => window.synthkit.model.nameOf(0)) === "Warm Pad", "replacing a voice is one undo step");
  // Changed, and kept nowhere: it asks to save it as a new voice.
  await ev(() => window.synthkit.model.setIn(0, "filter.cutoff", 500, "ui"));
  await page.selectOption(pickSel, await pickOpt("Mono Bass"));
  await page.waitForSelector(".sk-dialog");
  check(await ev(() => [...document.querySelectorAll(".sk-dialog button")].map((b) => b.textContent).join()) === "Cancel,Don't save,Save as new voice",
    "replacing a changed voice asks: Cancel, Don't save, Save as new voice");
  await page.click(".sk-dialog button[data-value=cancel]");
  check(await ev((q) => Math.abs(window.synthkit.model.getIn(0, "filter.cutoff") - 500) < 1 && document.querySelector(q).selectedOptions[0].textContent === "Warm Pad", pickSel),
    "Cancel keeps the voice and its changes");
  await page.selectOption(pickSel, await pickOpt("Mono Bass"));
  await page.waitForSelector(".sk-dialog");
  await page.click(".sk-dialog button[data-value=save]");
  await page.waitForSelector(".sk-dialog .sk-field");
  check(await ev(() => document.querySelector(".sk-dialog .sk-field").value) === "Warm Pad 2", "Save as new voice asks for the copy's name");
  await page.keyboard.press("Enter");
  await page.waitForTimeout(100);
  check(await ev(() => Math.abs(window.synthkit.app.presets.user["Warm Pad 2"].params["filter.cutoff"] - 500) < 1 && window.synthkit.model.nameOf(0) === "Mono Bass"),
    "…saves the changed voice as a preset, then replaces it");
  await ev(() => window.synthkit.model.history.undo());
  check(Math.abs(await ev(() => window.synthkit.model.getIn(0, "filter.cutoff")) - 500) < 1, "undo brings the changed voice back");
  await page.selectOption(pickSel, await pickOpt("Mono Bass"));
  await page.waitForTimeout(100);
  check(await ev(() => !document.querySelector(".sk-dialog") && window.synthkit.model.nameOf(0) === "Mono Bass"), "a voice saved as a new voice doesn't ask");
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.model.setIn(0, "filter.reso", 0.5, "ui"));
  await page.selectOption(pickSel, await pickOpt("Mono Bass"));
  await page.waitForSelector(".sk-dialog");
  await page.click(".sk-dialog button[data-value=discard]");
  check(await ev(() => window.synthkit.model.nameOf(0) === "Mono Bass" && !window.synthkit.app.presets.user["Warm Pad 3"]), "Don't save replaces it without saving");
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.app.sound.storeAs("Kept voices"));
  await page.selectOption(pickSel, await pickOpt("Mono Bass"));
  await page.waitForTimeout(100);
  check(await ev(() => !document.querySelector(".sk-dialog") && window.synthkit.model.nameOf(0) === "Mono Bass"), "a voice saved with the multi as it is doesn't ask");
  await ev(() => window.synthkit.model.history.undo());
  for (let k = 0; k < 3; k++) await ev(() => window.synthkit.model.history.undo());   // the resonance and cutoff edits, and the first pick
  check(await ev((c) => window.synthkit.model.nameOf(0) === "Mono Bass" && window.synthkit.model.getIn(0, "filter.cutoff") === c, cut0), "…and undo goes back through all of it");
  // A swap keeps the voice's strip: pan, tune, transpose, scale and key,
  // interval, echo, and its volume as a change from its preset's level.
  {
    const near = (a, b) => Math.abs(a - b) < 1e-3;
    const depth = await ev(() => window.synthkit.model.history.undoStack.length);
    const strip = { "sk.pan": -0.4, "sk.a4": 442, "sk.transpose": -12, "sk.scaleSlot": 1, "sk.scaleLock": 0, "sk.interval": 2, "sk.echo": 6, "sk.echoRepeats": 3, "master": -6 };
    await ev((st) => { for (const [id, v] of Object.entries(st)) window.synthkit.model.setIn(0, id, v, "ui");
      window.synthkit.model.setCustom("sk.scale", { slots: [null, { root: 9, scale: "Rast" }] }); }, strip);
    const lv = await ev(() => { const pr = window.synthkit.app.presets, f = (n) => pr.entries().find((e) => e.kind === "factory" && e.name === n).patch.params;
      return { bass: f("Mono Bass").master ?? 0, pad: f("Warm Pad").master ?? 0, padCut: f("Warm Pad")["filter.cutoff"] }; });
    await page.selectOption(pickSel, await pickOpt("Warm Pad"));
    await page.waitForTimeout(100);
    const got = await ev((ids) => Object.fromEntries(ids.map((id) => [id, window.synthkit.model.getIn(0, id)])), [...Object.keys(strip), "filter.cutoff"]);
    check(await ev(() => !document.querySelector(".sk-dialog") && window.synthkit.model.nameOf(0) === "Warm Pad"),
      "changes only to what a swap keeps don't ask before replacing the voice");
    check(Object.keys(strip).filter((id) => id !== "master").every((id) => near(got[id], strip[id])),
      "the new preset keeps the voice's pan, tune, transpose, interval and echo", got);
    check(await ev(() => { const x = window.synthkit.model.custom("sk.scale").slots[1]; return !!x && x.root === 9 && x.scale.name === "Rast"; }), "…and its scales");
    check(near(got.master, lv.pad + (strip.master - lv.bass)) && near(got["filter.cutoff"], lv.padCut),
      "…keeps its volume as a change from its preset's level, and takes the rest of the sound from the preset", { got, lv });
    check(await ev(() => window.synthkit.model.dirtyParts[0] === true), "…and shows as changed from the preset");
    while (await ev(() => window.synthkit.model.history.undoStack.length) > depth) await ev(() => window.synthkit.model.history.undo());
    check(await ev(() => window.synthkit.model.nameOf(0) === "Mono Bass" && window.synthkit.model.getIn(0, "sk.transpose") === 0), "undo goes back to the voice as it was");
    await page.selectOption(pickSel, await pickOpt("Warm Pad"));
    await page.waitForTimeout(100);
    check(await ev((pad) => window.synthkit.model.nameOf(0) === "Warm Pad" && Math.abs(window.synthkit.model.getIn(0, "master") - pad) < 1e-3 &&
      window.synthkit.model.dirtyParts[0] === false, lv.pad), "an untouched voice swapped takes the preset's own level, and isn't marked changed");
    await ev(() => window.synthkit.model.history.undo());
  }
  // ---- Duplicate (the voice strip) ----------------------------------------------------------------
  {
    const depth = await ev(() => window.synthkit.model.history.undoStack.length);
    const before = await ev(() => { const m = window.synthkit.model, l = m.layout();
      return { n: l.parts.length, names: l.parts.map((_, k) => m.nameOf(k)), zones: l.zones }; });
    await ev(() => { const m = window.synthkit.model; m.setIn(0, "filter.cutoff", 777, "ui"); window.synthkit.app.rack.setFlag(0, "solo"); window.synthkit.app.rack.setFlag(0, "mute"); });
    check(await ev(() => !!document.querySelector(".voice-strip .voice-duplicate") && !document.querySelector(".voice-strip .voice-duplicate").disabled),
      "the selected voice's strip has Duplicate");
    await page.click(".voice-strip .voice-duplicate");
    await page.waitForTimeout(100);
    const after = await ev(() => { const m = window.synthkit.model, l = m.layout();
      return { n: l.parts.length, part: m.part, names: l.parts.map((_, k) => m.nameOf(k)), zones: l.zones, flags: l.parts.map((q) => [!!q.mute, !!q.solo]),
        cut: m.getIn(1, "filter.cutoff"), dirty: m.dirtyParts.slice(0, l.parts.length), tabs: document.querySelectorAll(".voice-tab").length }; });
    const strip = (zs, k) => JSON.stringify(zs.filter((z) => z.part === k).map(({ part, ...z }) => z));
    check(after.n === before.n + 1 && after.tabs === after.n && after.part === 1 && after.names[1] === before.names[0] &&
      JSON.stringify(after.names.slice(2)) === JSON.stringify(before.names.slice(1)),
      "Duplicate adds a copy of the voice right below it, with its name, and selects it; the voices after it move down", after);
    check(Math.abs(after.cut - 777) < 1 && after.dirty[1] === true, "…with its unsaved edits, and marked changed as the original is", after);
    check(after.flags[1][0] === true && after.flags[1][1] === false && after.flags[0][1] === true, "…muted as it is, but not soloed", after.flags);
    check(strip(after.zones, 1) === strip(before.zones, 0) && strip(after.zones, 0) === strip(before.zones, 0) &&
      before.names.slice(1).every((_, k) => strip(after.zones, k + 2) === strip(before.zones, k + 1)),
      "…with a copy of each of its zones; the other voices keep theirs", { before: before.zones, after: after.zones });
    await ev(() => window.synthkit.model.history.undo());
    check(await ev((n) => window.synthkit.model.layout().parts.length === n && Math.abs(window.synthkit.model.getIn(0, "filter.cutoff") - 777) < 1, before.n),
      "duplicating is one undo step");
    for (let k = before.n; k < await ev(() => window.synthkit.model.maxParts); k++) await page.click(".voice-strip .voice-duplicate");
    await page.waitForTimeout(100);
    check(await ev(() => window.synthkit.model.layout().parts.length === window.synthkit.model.maxParts && document.querySelector(".voice-strip .voice-duplicate").disabled),
      "Duplicate is off once the sound has as many voices as it can");
    while (await ev(() => window.synthkit.model.history.undoStack.length) > depth) await ev(() => window.synthkit.model.history.undo());
    check(await ev((n) => window.synthkit.model.layout().parts.length === n && !window.synthkit.model.layout().parts[0].solo, before.n), "…and undo goes back through all of it");
  }
  await ev(() => { delete window.synthkit.app.sound.userMultis["Kept voices"]; const p = window.synthkit.app.presets.user; delete p["Warm Pad 2"]; });
  await ev(() => window.synthkit.model.history.undo());
  check((await rackState()).tabs === 1, "adding a voice is one undo step");
  await ev(() => window.synthkit.model.history.redo());

  // ---- selecting voices ---------------------------------------------------------------------------
  await select(0);
  rs = await rackState();
  check(rs.part === 0 && rs.selected[0] && !rs.selected[1] && await ev(() => !!document.querySelector(".voice-page .panels")),
    "a voice's tab selects it, and its page shows the synth's panels", rs);
  await ev(() => window.synthkit.model.set("filter.cutoff", 1234));
  const cut2 = await ev(() => window.synthkit.model.get("filter.cutoff"));
  await select(1);
  const cut1 = await ev(() => window.synthkit.model.get("filter.cutoff"));
  check(cut1 !== cut2 && Math.abs(cut2 - 1234) < 20 && (await rackState()).part === 1, "each voice keeps its own parameters", { cut1, cut2 });
  // A voice's tab edits that voice, without selecting it.
  await page.focus(`${tab(0)} [data-param="master"] .knob-dial`);
  await page.keyboard.press("ArrowDown");
  rs = await rackState();
  check(await ev(() => window.synthkit.model.getIn(0, "master")) < await ev(() => window.synthkit.app.presets.entries().find((e) => e.name === "Mono Bass").patch.params.master ?? 0) && rs.part === 1,
    "a voice tab's Volume turns that voice down, without selecting it", rs);
  await ev(() => window.synthkit.model.history.undo());
  rs = await rackState();
  check(rs.part === 1 && rs.selected[1], "undoing a tab's edit doesn't move the selection", rs);
  // The selected voice's strip: transpose.
  await page.fill(".voice-strip .voice-num", "-12");
  await page.keyboard.press("Tab");
  check(await ev(() => window.synthkit.model.getIn(1, "sk.transpose")) === -12 && await ev(() => window.synthkit.model.getIn(0, "sk.transpose")) === 0,
    "the strip's Transpose sets the selected voice's patch");
  await ev(() => window.synthkit.model.history.undo());
  // The multi's key and the voice's Interval (steps along it).
  const ivName = () => ev(() => document.querySelector(".voice-strip .interval-name").textContent);
  const depth = await ev(() => window.synthkit.model.history.undoStack.length);
  await page.fill('.voice-strip [aria-label="Interval, in steps"]', "2");
  await page.keyboard.press("Tab");
  check(await ev(() => window.synthkit.model.getIn(1, "sk.interval")) === 2 && await ivName() === "maj 2nd above",
    "the strip's Interval sets the voice's sk.interval; with no key, steps are semitones", await ivName());
  check(await ev(() => document.querySelector(".multi-tab .scale-name").textContent === "None" && document.querySelector(".multi-tab .scale-root").hidden), "the multi starts with no scale, and no root to pick");
  await page.click(".multi-tab .scale-name");
  await page.click('.scale-pop .scale-row:text-is("Dorian")');
  await page.selectOption(".multi-tab .scale-root", { label: "D" });
  check(await ev(() => { const m = (window.synthkit.model.layout().master || {}).scale; return !!m && m.scale.name === "Dorian" && m.root === 2; }),
    "the multi tab's Scale sets the layout's master scale and root");
  check(await ivName() === "3rd above" && await ev(() => document.querySelector(".voice-strip .scale-name").textContent) === "Multi: Dorian on D",
    "a voice without a scale follows the multi's: its Interval reads as a 3rd", await ivName());
  await page.click('.voice-strip [aria-label="Interval up a step"]');
  await page.click('.voice-strip [aria-label="Interval up a step"]');
  check(await ivName() === "5th above", "+ steps along the key");
  await page.fill('.voice-strip [aria-label="Interval, in steps"]', "-7");
  await page.keyboard.press("Tab");
  check(await ivName() === "octave below", "seven steps down is an octave below");
  // The voice's own scale wins.
  await ev(() => window.synthkit.model.setCustom("sk.scale", { slots: [{ root: 0, scale: "Major Pentatonic" }] }));
  await page.fill('.voice-strip [aria-label="Interval, in steps"]', "2");
  await page.keyboard.press("Tab");
  check(await ivName() === "2 steps above", "a voice's own scale counts the steps instead (a pentatonic has no 3rd)", await ivName());
  // Counter: a second line in place of the Interval, which dims while it plays.
  await page.selectOption('.voice-strip select.voice-counter', { label: "Below" });
  check(await ev(() => window.synthkit.model.getIn(1, "sk.counter")) === 2 && await ev(() => window.synthkit.model.getIn(0, "sk.counter")) === 0,
    "the strip's Counter sets the selected voice's sk.counter");
  check(await ev(() => document.querySelector('.voice-strip [aria-label="Interval"]').classList.contains("is-overridden")), "the Interval dims while the Counter plays instead");
  await page.selectOption('.voice-strip select.voice-counter', { label: "Off" });
  check(await ev(() => window.synthkit.model.getIn(1, "sk.counter")) === 0 && await ev(() => !document.querySelector('.voice-strip [aria-label="Interval"]').classList.contains("is-overridden")),
    "Counter off: the Interval is back");
  // Echo: the time, then repeats, decay, Dry and Climb once it's on.
  check(await ev(() => document.querySelector(".voice-strip .echo-more").hidden), "Echo is off: only its time shows");
  await page.selectOption('.voice-strip [aria-label="Echo time"]', { label: "1/8." });
  check(await ev(() => !document.querySelector(".voice-strip .echo-more").hidden) && await ev(() => window.synthkit.model.format("sk.echo", window.synthkit.model.getIn(1, "sk.echo"))) === "1/8.",
    "picking a time turns Echo on for the selected voice, and shows the rest");
  await page.selectOption('.voice-strip [aria-label="Echo repeats"]', "3");
  await page.fill('.voice-strip [aria-label="Echo decay, dB per repeat"]', "-9");
  await page.keyboard.press("Tab");
  await page.click(".voice-strip .voice-echo-flag >> text=Climb");
  check(await ev(() => { const m = window.synthkit.model; return m.getIn(1, "sk.echoRepeats") === 3 && m.getIn(1, "sk.echoDecay") === -9 && m.getIn(1, "sk.echoClimb") === 1 && m.getIn(1, "sk.echoDry") === 0 && m.getIn(0, "sk.echo") === 0; }),
    "repeats, decay and Climb set the voice's echo (and only that voice's)");
  await ev((d) => { const hi = window.synthkit.model.history; while (hi.undoStack.length > d) hi.undo(); }, depth);
  check(await ev(() => !window.synthkit.model.layout().master && window.synthkit.model.getIn(1, "sk.interval") === 0 && window.synthkit.model.custom("sk.scale").slots.length === 0 && window.synthkit.model.getIn(1, "sk.echo") === 0),
    "undo takes back the key, the interval and the echo", await ev(() => [window.synthkit.model.layout().master, window.synthkit.model.getIn(1, "sk.interval")]));

  // Renaming: the pencil, then ✓ (or Enter), ✗ (or Escape).
  await page.click(`${tab(0)} .name-edit`);
  check(await page.locator(`${tab(0)} .name-input`).isVisible() && await page.locator(`${tab(0)} .name-ok`).isVisible() &&
    await page.locator(`${tab(0)} .name-cancel`).isVisible(), "the pencil turns the name into a field with ✓ and ✗");
  await page.fill(`${tab(0)} .name-input`, "Low end");
  await page.click(`${tab(0)} .name-ok`);
  check(await ev(() => window.synthkit.model.nameOf(0)) === "Low end" && await ev(() => document.querySelectorAll(".voice-tab .name-text")[0].textContent) === "Low end",
    "✓ renames the voice's patch");
  await page.click(`${tab(0)} .name-edit`);
  await page.fill(`${tab(0)} .name-input`, "Nope");
  await page.keyboard.press("Escape");
  check(await ev(() => window.synthkit.model.nameOf(0)) === "Low end", "Escape cancels");
  await ev(() => window.synthkit.model.history.undo());
  check(await ev(() => window.synthkit.model.nameOf(0)) === "Mono Bass", "renaming can be undone");
  await ev(() => window.synthkit.model.history.redo());

  // ---- undo follows the part -----------------------------------------------------------
  await select(0);
  await ev(() => window.synthkit.model.set("filter.reso", 0.9));
  await select(1);
  await ev(() => window.synthkit.model.history.undo());
  rs = await rackState();
  check(rs.part === 0 && rs.selected[0] && (await ev(() => window.synthkit.model.get("filter.reso"))) !== 0.9,
    "undo goes back to (and selects) the voice a change was made in", rs);

  // ---- the master: the multi tab's Volume, Pan and Tune --------------------------------------
  await page.focus('.multi-tab [data-param="level"] .knob-dial');
  await page.keyboard.press("ArrowDown");
  await page.focus('.multi-tab [data-param="tune"] .knob-dial');
  await page.keyboard.press("ArrowUp");
  lay = await ev(() => window.synthkit.model.layout());
  check(lay.master && lay.master.level < 0 && lay.master.tune > 0, "the multi tab's Volume and Tune set the multi's master", lay.master);
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.model.history.undo());
  check(!(await ev(() => window.synthkit.model.layout())).master, "…and undo (a master at its defaults isn't saved)");

  // ---- meters: each voice's, with a clip light ----------------------------------------------------
  const meters = await ev(() => {
    const r = window.synthkit.app.rack;
    r.meter({ peak: 0.5, clip: false, limiterDb: 0, parts: [1.3, 0.05, 0, 0, 0, 0, 0, 0] });
    const m = [...document.querySelectorAll(".voice-tab .meter")];
    return { clip: m.map((e) => e.classList.contains("is-clip")), on: m.map((e) => e.classList.contains("is-on")),
      label: m[0].getAttribute("aria-label"), master: document.querySelector(".multi-tab .meter").classList.contains("is-on") };
  });
  check(meters.clip[0] && !meters.clip[1] && meters.on[1] && meters.master && /clipping/.test(meters.label), "voice meters show sound and clipping (voice 1 clips)", meters);

  // ---- voice tabs hold still -------------------------------------------------------------------
  // A value's text growing or shrinking doesn't move a tab's knobs, and selecting a voice doesn't
  // move its tab's controls (the selected tab joins its page without getting wider inside).
  const tabXs = () => ev(() => [...document.querySelectorAll(".voice-tab")].map((t) =>
    ['[data-param="master"]', '[data-param="sk.pan"]', '[data-param="sk.a4"]', '[data-param="send"]', ".voice-mute", ".voice-solo", ".meter"]
      .map((q) => Math.round(t.querySelector(q).getBoundingClientRect().left)).join()));
  const xs0 = await tabXs();
  check(xs0.every((x) => x === xs0[0]), "every voice tab lines its controls up the same, selected or not", xs0);
  await ev(() => { window.synthkit.model.setIn(0, "master", -37.5, "ui"); window.synthkit.app.rack.tabs[0].sendModel.set("send", -1.5); });
  check(JSON.stringify(await tabXs()) === JSON.stringify(xs0), "a longer value (−37.5 dB) doesn't move the knobs", await tabXs());
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.model.history.undo());
  await select(1);
  check(JSON.stringify(await tabXs()) === JSON.stringify(xs0), "selecting another voice doesn't move M, S, the knobs or the meter", await tabXs());
  await select(0);

  // ---- zone editor (in the pinned Layers and splits) -------------------------------------------------
  // (Undoing back past the pin unpinned it: pinned or not is part of the multi as it was.)
  if (!(await pops()).layersDocked) { await page.click(".pop-toggle-layers"); await page.click(".pop-layers .pop-pin"); }
  check(await page.locator(".zrect").count() === 2, "the zone map shows both zones");
  // Voices by number and patch name ("1. Mono Bass"): the zone list, the map and the zone's Voice picker.
  const zoneNames = () => ev(() => ({
    chips: [...document.querySelectorAll(".zchip")].map((c) => c.textContent.split(" \u00b7 ")[0]),
    tags: [...document.querySelectorAll(".zrect-tag")].map((t) => t.textContent),
    picker: [...document.querySelector('.zform select[aria-label="Voice"]').options].map((o) => o.textContent),
    names: [0, 1].map((p) => window.synthkit.model.nameOf(p)),
  }));
  let zn = await zoneNames();
  const want = zn.names.map((n, p) => `${p + 1}. ${n}`);
  check(JSON.stringify(zn.chips) === JSON.stringify(want) && JSON.stringify(zn.tags) === JSON.stringify(want) && JSON.stringify(zn.picker) === JSON.stringify(want),
    "Layers and splits names each voice by number and patch (\"1. Mono Bass\")", zn);
  await ev(() => window.synthkit.app.rack.rename(1, "Pad bed"));
  zn = await zoneNames();
  check(zn.chips[1] === "2. Pad bed" && zn.tags[1] === "2. Pad bed" && zn.picker[1] === "2. Pad bed", "…and follows a rename", zn);
  await ev(() => window.synthkit.model.history.undo());
  await page.screenshot({ path: path.join(outDir, "multi-zones.png"), fullPage: true });

  await page.click(".zchip:nth-child(1)");
  await page.fill('.zform [aria-label="Highest key"]', "59");
  await page.keyboard.press("Tab");
  lay = await ev(() => window.synthkit.model.layout());
  check(lay.zones[0].key[1] === 59, "typing a highest key sets the zone", lay.zones[0]);
  await page.click(".zchip:nth-child(2)");
  await page.fill('.zform [aria-label="Lowest key"]', "57");
  await page.fill('.zform [aria-label="Key fade in"]', "3");
  await page.keyboard.press("Tab");
  lay = await ev(() => window.synthkit.model.layout());
  check(lay.zones[1].key[0] === 57 && lay.zones[1].keyFade && lay.zones[1].keyFade[0] === 3, "a lowest key and a fade", lay.zones[1]);

  // Drag zone 1's body: it moves along the keys.
  const box = await page.locator('.zrect[data-zone="0"]').boundingBox();
  const before = (await ev(() => window.synthkit.model.layout())).zones[0].key.slice();
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width / 2 + 60, box.y + box.height / 2, { steps: 6 });
  await page.mouse.up();
  const after = (await ev(() => window.synthkit.model.layout())).zones[0].key;
  check(after[0] > before[0] && after[1] - after[0] === before[1] - before[0], "dragging a zone moves it and keeps its width", { before, after });
  await ev(() => window.synthkit.model.history.undo());
  check(JSON.stringify((await ev(() => window.synthkit.model.layout())).zones[0].key) === JSON.stringify(before), "a whole drag is one undo step");

  // Drag its right edge: it resizes.
  const b2 = await page.locator('.zrect[data-zone="0"]').boundingBox();
  await page.mouse.move(b2.x + b2.width - 2, b2.y + b2.height / 2);
  await page.mouse.down();
  await page.mouse.move(b2.x + b2.width - 40, b2.y + b2.height / 2, { steps: 5 });
  await page.mouse.up();
  const resized = (await ev(() => window.synthkit.model.layout())).zones[0].key;
  check(resized[0] === before[0] && resized[1] < before[1], "dragging an edge resizes", { before, resized });

  // Keyboard: arrows nudge the focused zone.
  await page.focus('.zrect[data-zone="0"]');
  const k0 = (await ev(() => window.synthkit.model.layout())).zones[0].key.slice();
  await page.keyboard.press("ArrowRight");
  const k1 = (await ev(() => window.synthkit.model.layout())).zones[0].key;
  check(k1[0] === k0[0] + 1 && k1[1] === k0[1] + 1, "Right arrow nudges a zone by a key", { k0, k1 });

  // Quick setups.
  await page.click(".zones-bar .btn-quiet:has-text('Set up')");
  await page.click(".menu-item:has-text('Velocity layers')");
  lay = await ev(() => window.synthkit.model.layout());
  check(lay.zones.length === 2 && lay.zones[0].velFade && lay.zones[0].velFade[1] > 0 && lay.zones[1].velFade[0] > 0, "Set up → velocity layers crossfades two parts", lay.zones);
  await ev(() => window.synthkit.model.history.undo());
  check((await ev(() => window.synthkit.model.layout())).zones[0].velFade === undefined, "a set-up is one undo step");

  // Zones that go by note (API.md §5b): Set up…, the zone's own controls, the labels and undo.
  {
    const layNow = () => ev(() => window.synthkit.model.layout());
    const was = JSON.stringify(await layNow()), depth = await ev(() => window.synthkit.model.history.undoStack.length);
    check(await ev(() => document.querySelector('.zwho [aria-label="Held notes"]').closest(".zf").hidden && document.querySelector('[aria-label="Chord wait"]').closest(".zf").hidden),
      "a zone that plays every key shows no Held notes or Chord wait");
    await page.click(".zones-bar .btn-quiet:has-text('Set up')");
    await page.click(".menu-item:has-text('chords and lead')");
    lay = await layNow();
    check(lay.zones.length === 2 && lay.zones[0].notes === "rest" && lay.zones[1].notes === "highest" && lay.zones[1].key[0] === 60, "Set up → By note: chords and lead", lay.zones);
    await page.click('.ztag[data-zone="0"]');
    check(await ev(() => document.querySelector('.zrect[data-zone="0"]').classList.contains("is-selected")), "a zone's label selects it, under another zone or not");
    await page.click('.zwho [role="radio"][data-value="lowest"]');
    await page.click('.zwho [role="radio"][data-value="stay"]');
    await page.selectOption('[aria-label="Chord wait"]', "20");
    lay = await layNow();
    check(lay.zones[0].notes === "lowest" && lay.zones[0].held === "stay" && lay.chordWait === 20, "Notes, Held notes and Chord wait set the layout", lay);
    check((await ev(() => document.querySelector(".zwho-text").textContent)).includes("only the lowest key"), "the zone says what it plays");
    await page.screenshot({ path: path.join(outDir, "multi-by-note.png"), fullPage: true });
    await page.click('.zwho [role="radio"][data-value="all"]');
    lay = await layNow();
    check(lay.zones[0].notes === undefined && lay.zones[0].held === undefined, "back to All leaves nothing behind", lay.zones[0]);
    await ev((d) => { const u = window.synthkit.model.history; while (u.undoStack.length > d) u.undo(); }, depth);
    check(JSON.stringify(await layNow()) === was, "undo takes it all back", await layNow());
  }
  // Unpinning: it floats again, until a click elsewhere.
  await page.click(".pop-layers .pop-pin");
  pp = await pops();
  check(pp.layers && !pp.layersDocked && pp.ui.layersPinned === false, "unpinning leaves it open, floating", pp);
  await page.mouse.click(1300, 900);
  check(!(await pops()).layers, "…until a click elsewhere");

  // Mute and solo.
  await page.click(`${tab(0)} .voice-mute`);
  check((await ev(() => window.synthkit.model.layout())).parts[0].mute === true && await ev(() => document.querySelector(".voice-tab").classList.contains("is-muted")), "M mutes a voice");
  await page.click(`${tab(0)} .voice-mute`);
  await page.click(`${tab(1)} .voice-solo`);
  check((await ev(() => window.synthkit.model.layout())).parts[1].solo === true, "S solos a voice");
  await page.click(`${tab(1)} .voice-solo`);

  // ---- edits reach the audio thread tagged with their part ----------------------------------
  await page.mouse.click(5, 5);
  await page.waitForFunction(() => window.synthkit.app.audio.running, null, { timeout: 10000 });
  await ev(() => {
    const a = window.synthkit.app.audio, orig = a.send.bind(a);
    window.__sent = [];
    a.send = (m) => { window.__sent.push(m); orig(m); };
  });
  await select(0);
  await select(1);
  await ev(() => window.synthkit.model.set("filter.cutoff", 777));
  await ev(() => window.synthkit.model.setLayout({ ...window.synthkit.model.layout() }));
  await page.focus(`${tab(0)} [data-param="sk.pan"] .knob-dial`);
  await page.keyboard.press("ArrowRight");
  const sent = await ev(() => window.__sent);
  check(sent.some((m) => m.t === "select" && m.p === 1), "selecting a voice tells the audio thread");
  check(sent.some((m) => m.t === "param" && m.p === 1), "a parameter edit says which part it is for", sent);
  check(sent.some((m) => m.t === "param" && m.p === 0), "a voice tab's edit goes to its own part", sent);
  check(sent.some((m) => m.t === "layout"), "a layout edit is sent to the audio thread");
  await ev(() => window.synthkit.model.history.undo());
  await page.mouse.click(5, 5);

  // ---- removing voices -------------------------------------------------------------------------
  await page.selectOption(".add-voice-select", await addOpt("Warm Pad"));             // a third voice (at the top)
  await select(2);
  await ev(() => window.synthkit.model.set("filter.cutoff", 3210));
  await select(1);
  check(await ev(() => document.querySelectorAll(".voice-strip .voice-remove").length === 1 && !document.querySelector(".voice-strip .voice-remove").disabled),
    "the selected voice's strip has ×");
  await page.click('.voice-remove[aria-label="Remove voice 2"]');                       // voice 3 moves up, selected
  lay = await ev(() => window.synthkit.model.layout());
  const moved = await ev(() => ({ part: window.synthkit.model.part, cutoff: window.synthkit.model.get("filter.cutoff") }));
  rs = await rackState();
  check(lay.parts.length === 2 && lay.zones.every((z) => z.part < 2) && moved.part === 1 && Math.abs(moved.cutoff - 3210) < 20 && rs.tabs === 2 && rs.selected[1],
    "× removes the selected voice; the one after it moves up with its sound and zone, selected", { parts: lay.parts.length, moved, rs });
  await ev(() => window.synthkit.model.history.undo());
  check(await ev(() => window.synthkit.model.layout().parts.length) === 3, "removing a voice can be undone");
  await ev(() => window.synthkit.model.history.redo());
  // Down to one voice: still a multi (it's saved as one), with no ×.
  await select(1);
  await page.click('.voice-remove[aria-label="Remove voice 2"]');
  rs = await rackState();
  check(rs.tabs === 1 && rs.mode === "multi" && await ev(() => document.querySelector(".voice-strip .voice-remove").disabled),
    "one voice left: still a multi, its × disabled", rs);
  await ev(() => window.synthkit.model.history.undo());
  await select(1);

  // ---- a part in a scale -----------------------------------------------------------------------------
  // (The voice's patch's own scales, on the selected voice's strip.)
  check(await ev(() => document.querySelector(".voice-strip .scale-name").textContent === "Chromatic" && document.querySelector(".voice-strip .scale-root").hidden),
    "voices start chromatic, with no root to pick");
  await page.click(".voice-strip .scale-name");
  await page.click('.scale-pop .scale-row:text-is("Major Pentatonic")');
  await page.selectOption(".voice-strip .scale-root", "2");
  check(await ev(() => { const x = window.synthkit.model.custom("sk.scale").slots[0]; return !!x && x.scale.name === "Major Pentatonic" && x.root === 2; }),
    "a scale and root for the selected part's patch", await ev(() => window.synthkit.model.custom("sk.scale")));
  const snapped = await ev(async () => {
    const sk = window.synthkit;
    const patch = sk.model.savePatch();
    patch.custom["sk.scale"] = { slots: [] };                    // (the part's own scale, set above, out of the way)
    const one = (scale) => ({ format: "sk.multi", version: 1, synth: sk.model.info.synth.id, parts: [{ patch, ...(scale ? { scale, key: 0 } : {}) }] });
    const play = async (multi, note) => (await sk.renderOffline({ multi: JSON.stringify(multi), seconds: 0.6, events: [{ t: 0, d: [0x90, note, 100] }, { t: 0.4, d: [0x80, note, 64] }] })).left;
    const a = await play(one("Major"), 61), b = await play(one(null), 60), c = await play(one(null), 61);
    let dab = 0, dac = 0, e = 0;
    for (let i = 0; i < a.length; i++) { dab = Math.max(dab, Math.abs(a[i] - b[i])); dac = Math.max(dac, Math.abs(a[i] - c[i])); e = Math.max(e, Math.abs(b[i])); }
    return { dab, dac, e };
  });
  check(snapped.e > 0.01 && snapped.dab < 1e-6 && snapped.dac > 1e-3, "in C major, C♯ plays C (rendered in the worklet; a part's scale moves into its patch)", snapped);

  // ---- saving ----------------------------------------------------------------------------------
  await ev(() => window.synthkit.app.sound.storeAs("My split"));
  check(await ev(() => Object.keys(window.synthkit.app.sound.userMultis).includes("My split") && document.querySelector(".sound .preset-dirty").hidden),
    "Save keeps a multi as one of yours, unchanged since", await ev(() => Object.keys(window.synthkit.app.sound.userMultis)));
  check(await ev(() => [...document.querySelectorAll(".sound-select optgroup")].some((g) => g.label === "Multis · yours")), "your multis are listed under Multis");
  await ev(() => window.synthkit.model.set("filter.cutoff", 999));
  await page.waitForTimeout(100);
  check(await page.locator(".sound .preset-dirty").isVisible(), "an edit marks the sound changed");

  // ---- unsaved changes ---------------------------------------------------------------------------
  await page.selectOption(".sound-select", warm);
  await page.waitForSelector(".sk-dialog");
  check(await ev(() => [...document.querySelectorAll(".sk-dialog button")].map((b) => b.textContent).join()) === "Cancel,Don't save,Save" &&
    await ev(() => document.querySelector(".sk-dialog").textContent.includes("My split")), "picking another sound after an edit asks: Cancel, Don't save, Save");
  await page.click(".sk-dialog button[data-value=cancel]");
  check(await ev(() => window.synthkit.app.sound.shown().name === "My split" && window.synthkit.app.sound.dirty && document.querySelector(".sound-select").selectedOptions[0].textContent.startsWith("My split")),
    "Cancel keeps the sound and its changes (and the list shows it)");
  await ev(() => { window.synthkit.app.sound.step(1); });
  await page.waitForSelector(".sk-dialog");
  await page.click(".sk-dialog button[data-value=save]");
  check(await ev(() => window.synthkit.app.sound.userMultis["My split"].parts.some((p) => Math.abs(p.patch.params["filter.cutoff"] - 999) < 1)),
    "Save (on one of your multis) saves it in place, then moves on");
  await ev(() => window.synthkit.model.history.undo());
  await ev(() => window.synthkit.model.set("filter.cutoff", 1200));
  await page.selectOption(".sound-select", warm);
  await page.waitForSelector(".sk-dialog");
  await page.check(".sk-dialog .sk-dont-ask");
  await page.click(".sk-dialog button[data-value=discard]");
  check(await ev(() => window.synthkit.app.sound.plain() && !window.synthkit.prefs.get().warnUnsaved), "Don't save goes on without saving; Don't ask again turns the question off");
  await ev(() => window.synthkit.model.set("filter.cutoff", 1300));
  await page.selectOption(".sound-select", "m:factory:multis/bass-and-pad.json");
  check(await ev(() => !document.querySelector(".sk-dialog") && window.synthkit.model.layout().parts.length === 2), "…and then it doesn't ask");
  // Preferences turn it back on (Cancel changes nothing).
  await page.click(".prefs-btn");
  await page.waitForSelector(".sk-dialog");
  await page.check("#sk-pref-warn");
  await page.click(".sk-dialog button[data-value=cancel]");
  check(await ev(() => !window.synthkit.prefs.get().warnUnsaved), "Preferences' Cancel changes nothing");
  await page.click(".prefs-btn");
  await page.check("#sk-pref-warn");
  await page.click(".sk-dialog button[data-value=save]");
  check(await ev(() => window.synthkit.prefs.get().warnUnsaved), "Preferences' Save turns the warning back on");
  // A sound that isn't yours yet: Save asks for a name first.
  await ev(() => window.synthkit.model.set("filter.cutoff", 1400));
  await page.selectOption(".sound-select", warm);
  await page.waitForSelector(".sk-dialog");
  await page.click(".sk-dialog button[data-value=save]");
  await page.waitForSelector(".sk-dialog .sk-field");
  check(await ev(() => document.querySelector(".sk-dialog .sk-field").value) === "Bass and pad copy", "Save on a factory multi asks for a name (a copy's)");
  await page.keyboard.press("Enter");
  check(await ev(() => !!window.synthkit.app.sound.userMultis["Bass and pad copy"] && window.synthkit.app.sound.plain()), "…saves it under that name and moves on");
  await ev(() => window.synthkit.prefs.set({ warnUnsaved: false }));   // (the rest of the test switches sounds freely)

  await ev(() => window.synthkit.model.set("filter.cutoff", 1500));
  await ev(() => window.synthkit.app.sound.storeAs("My pad"));
  check(await ev(() => !!window.synthkit.app.presets.user["My pad"] && !window.synthkit.app.sound.userMultis["My pad"]), "one plain part saves as a preset");
  await page.selectOption(".sound-select", "m:user:My split");
  check(await ev(() => window.synthkit.model.layout().parts.length) === 2 && await ev(() => window.synthkit.app.sound.shown().name) === "My split", "a saved multi loads back");

  // ---- the session ------------------------------------------------------------------------------
  await ev(() => window.synthkit.model.selectPart(1));
  await page.waitForTimeout(600);
  await boot();
  check(await ev(() => window.synthkit.model.layout().parts.length) === 2 && await ev(() => window.synthkit.model.part) === 1 &&
    await ev(() => window.synthkit.app.sound.shown().name) === "My split" && await page.locator(".sound .preset-dirty").isHidden(),
    "the multi, its name and the selected part come back after a reload");
  rs = await rackState();
  check(rs.multi && rs.tabs === 2 && rs.selected[1], "…as a multi, its voices' tabs, the selected one lit", rs);
  // The mode is part of the session: a one-voice multi (Make Multi, not saved yet) comes back a
  // multi, not a single voice, and a single voice comes back single.
  await page.selectOption(".sound-select", warm);
  await page.click('.sound button[title="More sound actions"]');
  await page.click('.menu-item:has-text("Make Multi")');
  await page.waitForSelector(".sk-dialog");
  await page.fill(".sk-dialog .sk-field", "Lone pad");
  await page.click(".sk-dialog button[data-value=ok]");
  await page.waitForTimeout(600);
  await boot();
  rs = await rackState();
  check(rs.mode === "multi" && rs.tabs === 1 && await ev(() => window.synthkit.app.sound.shown().name === "Lone pad" && window.synthkit.app.sound.dirty),
    "a one-voice multi from Make Multi comes back a multi after a reload, named and still unsaved", rs);
  await page.selectOption(".sound-select", warm);
  await page.waitForTimeout(600);
  await boot();
  rs = await rackState();
  check(rs.mode === "single" && !rs.multi && await ev(() => !!document.querySelector(".single-tab")), "a single voice comes back single", rs);
  await page.selectOption(".sound-select", "m:user:My split");
  await page.screenshot({ path: path.join(outDir, "multi-sound.png"), fullPage: true });

  // ---- a split, rendered through the AudioWorklet --------------------------------------------------
  const levels = await ev(async () => {
    const sk = window.synthkit;
    const multi = sk.model.multiSave();
    // Part 1 plays the keys below 60 at full level, part 2 the keys from 60 up, 50 dB down.
    multi.parts = multi.parts.slice(0, 2);
    multi.parts[0].level = 0; multi.parts[1].level = -50;
    multi.parts[0].mute = multi.parts[1].mute = false; delete multi.parts[0].solo; delete multi.parts[1].solo;
    multi.zones = [{ part: 0, key: [0, 59] }, { part: 1, key: [60, 127] }];
    const rms = (a) => { let s = 0; for (const v of a) s += v * v; return Math.sqrt(s / a.length); };
    const out = {};
    for (const note of [48, 72]) {
      const r = await sk.renderOffline({ multi: JSON.stringify(multi), seconds: 1, events: [{ t: 0, d: [0x90, note, 100] }, { t: 0.8, d: [0x80, note, 64] }] });
      out[note] = rms(r.left.subarray(9600, 36000));
    }
    return out;
  });
  check(levels[48] > 0.01 && levels[48] / Math.max(levels[72], 1e-9) > 100, "a split rendered in the worklet: the low key is loud, the high key (part 2, −50 dB) is quiet", levels);

  // ---- keyswitches (API.md §4) and default zones (§5b) ---------------------------------
  const ksPage = await ev(() => {
    const sk = window.synthkit, m = sk.model, kb = sk.app.keyboard;
    const was = kb.base;
    kb.base = 24;
    kb.layout();
    const key = (n) => document.querySelector(`.key[data-note="${n}"]`);
    const out = {
      info: m.info.synth.keyswitches,
      tinted: [24, 25, 26].map((n) => key(n).classList.contains("is-keyswitch")),
      title: key(24).title,
      band: !!document.querySelector(".zmap .zks"),
    };
    kb.base = was;
    kb.layout();
    return out;
  });
  check(ksPage.info && ksPage.info.lo === 24 && ksPage.info.hi === 25 && ksPage.info.names["25"] === "Arp / Seq \u2192 on",
    "the page knows the synth's keyswitches (synth.json)", ksPage.info);
  check(ksPage.tinted.join() === "true,true,false" && /Arp \/ Seq \u2192 off/.test(ksPage.title), "the keyboard marks the keyswitch keys and names them", ksPage);
  check(ksPage.band, "the zone map shows the keyswitch range");

  // Basic's keyswitches, played: C1 turns Seq Dorian Riff's sequencer off, and
  // C#1 brings the sequencer back (not the arpeggiator, with its own pattern).
  const ksPlay = await ev(async () => {
    const sk = window.synthkit, m = sk.model;
    const e = sk.app.presets.entries().find((x) => x.name === "Seq Dorian Riff");
    m.loadPatch(JSON.parse(JSON.stringify(e.patch)));
    const until = async (want) => { for (let i = 0; i < 60 && Math.round(m.get("arp.on")) !== want; i++) await new Promise((r) => setTimeout(r, 50)); return Math.round(m.get("arp.on")); };
    const start = Math.round(m.get("arp.on"));
    sk.app.sendMidi([0x90, 24, 100]); sk.app.sendMidi([0x80, 24, 0]);
    const off = await until(0);
    sk.app.sendMidi([0x90, 25, 100]); sk.app.sendMidi([0x80, 25, 0]);
    const back = await until(2);
    // Basic logs each switch as a finding of its own (ctx.diag, API.md §10a).
    const report = JSON.parse(await sk.app.diag.report("test"));
    const part = report.engine.parts[m.part || 0];
    const found = part.events.filter((e) => e[1] === "arp.switched").map((e) => [e[3], e[4]]);
    return { start, off, back, found, count: part.counts.synth && part.counts.synth["arp.switched"] };
  });
  check(ksPlay.start === 2 && ksPlay.off === 0 && ksPlay.back === 2,
    "Seq Dorian Riff: C1 turns the sequencer off and C#1 back on (the sequencer, as it was), and the page follows", ksPlay);
  check(JSON.stringify(ksPlay.found.slice(-2)) === "[[24,0],[25,2]]" && ksPlay.count >= 2,
    "the synth's own findings (ctx.diag) are in the diagnostics report: arp.switched for C1 and C#1, counted", ksPlay);

  const zoned = await ev(() => {
    const sk = window.synthkit, m = sk.model, rack = sk.app.rack;
    const pr = sk.app.presets;
    m.loadMulti({ format: "sk.multi", synth: m.info.synth.id, parts: [{ patch: m.savePatch() }], zones: [{ part: 0, key: [0, 127] }] }, { label: "one" });
    rack.soundLoaded();
    const bass = pr.entries().find((e) => e.name === "Mono Bass");
    rack.addPatch(JSON.parse(JSON.stringify(bass.patch)), bass);
    const l = m.layout();
    return { zones: l.zones, bassZone: bass.patch.zone };
  });
  check(zoned.bassZone && JSON.stringify(zoned.zones[0].key) === "[28,67]" && zoned.zones[0].part === 0 && JSON.stringify(zoned.zones[1].key) === "[0,127]",
    "Add voice gives a preset with a \"zone\" its own keys (Mono Bass: E1–G4); the other voice keeps its zone", zoned.zones);

  const setUp = async (label) => {
    if (await ev(() => document.querySelector(".pop-layers").hidden)) await page.click(".pop-toggle-layers");
    await page.locator(".layers .btn", { hasText: "Set up" }).click();
    await page.locator(".menu [role=menuitem]", { hasText: label }).first().click();
    return ev(() => window.synthkit.model.layout().zones.map((z) => z.key));
  };
  const asLayers = await setUp("Layer:");
  check(JSON.stringify(asLayers) === "[[28,67],[0,127]]", "Set up… → layers puts each voice over its own keys", asLayers);
  const asSplit = await setUp("Split:");
  check(JSON.stringify(asSplit) === "[[0,59],[60,127]]", "Set up… → split still cuts at C4 (outside the keyswitches)", asSplit);

  // ---- messages from every part (API.md §9b) ----------------------------------------
  // Basic answers delay.clear with delay.cleared. Voice 1 selected; sk.onMessage
  // hears it, { parts: "all" } hears every voice with its number.
  const msgs = await ev(async () => {
    const sk = window.synthkit, m = sk.model, app = sk.app;
    const entry = m.info.multis.find((e) => e.path.endsWith("bass-and-pad.json"));
    m.loadMulti(entry.multi, { label: "two" });
    app.rack.soundLoaded();
    m.selectPart(0);
    const sel = [], all = [];
    const off1 = app.onMessage("delay.cleared", (...v) => sel.push(v.length));
    const off2 = app.onMessage("delay.cleared", (...v) => all.push(v[v.length - 1]), { parts: "all" });
    const settle = () => new Promise((r) => setTimeout(r, 400));
    const take = () => { const out = { sel: sel.length, all: [...all].sort() }; sel.length = 0; all.length = 0; return out; };
    app.sendMessage("delay.clear", [], 1); await settle(); const toTwo = take();
    app.sendMessage("delay.clear", [], "all"); await settle(); const toAll = take();
    app.sendMessage("delay.clear"); await settle(); const toSelected = take();
    // Voice 2 answers more times than its queue holds (255) while voice 1 is
    // selected: before, nothing drained it, so it filled and dropped the rest.
    // (Basic answers once a block, so each send waits for its answer.)
    for (let i = 0; i < 300; i++) {
      const before = all.length;
      app.sendMessage("delay.clear", [], 1);
      for (let w = 0; w < 100 && all.length === before; w++) await new Promise((r) => setTimeout(r, 2));
      if (all.length === before) break;   // an answer didn't come
    }
    await settle();
    const many = take();
    off1(); off2();
    return { toTwo, toAll, toSelected, many: many.all.length };
  });
  check(msgs.toTwo.sel === 0 && JSON.stringify(msgs.toTwo.all) === "[1]",
    "sk.sendTo(1) reaches voice 2 only; its answer reaches { parts: \"all\" } as part 1, not the selected voice's listener", msgs.toTwo);
  check(msgs.toAll.sel === 1 && JSON.stringify(msgs.toAll.all) === "[0,1]", "sk.sendTo(\"all\") reaches every voice; each answers with its number", msgs.toAll);
  check(msgs.toSelected.sel === 1 && JSON.stringify(msgs.toSelected.all) === "[0]", "sk.send reaches the selected voice, as before", msgs.toSelected);
  check(msgs.many === 300, "300 answers (more than a queue holds) from a voice that isn't selected all reach the page", msgs);

  // ---- the Room: the shared bus (API.md §5b) ----------------------------------------
  const room = await ev(() => {
    const sk = window.synthkit, m = sk.model;
    const entry = m.info.multis.find((e) => e.path.endsWith("pluck-and-pad-in-a-hall.json"));
    m.loadMulti(entry.multi, { label: "the hall" });
    sk.app.rack.soundLoaded();
    const panel = document.querySelector(".room");
    return {
      shown: !!panel && !panel.hidden && !document.querySelector(".room-body").hidden,
      state: panel ? panel.querySelector(".room-state").textContent : "",
      spaces: (m.info.spaces || []).length,
      sends: document.querySelectorAll('.voice-tab [data-param="send"]').length,
      lit: document.querySelector(".pop-toggle-fx").classList.contains("is-active"),
      knobs: document.querySelectorAll(".room-ctls .ctl").length,
      bus: m.layout().bus,
    };
  });
  check(room.shown && /Hall/.test(room.state) && room.spaces === 5 && room.sends === 2 && room.knobs === 9 && room.bus.on && room.bus.level === 0 && room.lit,
    "a multi with the room on: the FX popover holds the Room (on, Hall), the FX button is lit, each voice tab has a Send", room);
  await page.click(".pop-toggle-fx");
  check(await ev(() => !document.querySelector(".pop-fx").hidden), "the FX button opens the Room");
  await page.screenshot({ path: path.join(outDir, "multi-room.png"), fullPage: true });
  await page.mouse.click(1300, 900);

  const roomEdits = await ev(async () => {
    const sk = window.synthkit, m = sk.model, lm = sk.app.rack.room.lm;
    lm.set("level", -12);
    lm.set("space", 3);
    const afterKnobs = m.layout().bus;
    const state = document.querySelector(".room-state").textContent;
    await new Promise((r) => setTimeout(r, 800));   // later than quick repeats, which merge into one step
    sk.app.rack.select(0);
    document.querySelector(".voice-strip .voice-own").click();
    const own = m.layout().parts[0].fx;
    const idle = document.querySelectorAll('.voice-tab [data-param="send"]')[0].classList.contains("is-idle");
    m.history.undo();
    const undone = m.layout().parts[0].fx;
    sk.app.rack.tabs[1].sendModel.set("send", -40);   // the bottom of voice 2's Send: off
    const off = m.layout().parts[1].send;
    return { level: afterKnobs.level, space: afterKnobs.space, own, idle, undone: undone === undefined, off, state, still: m.layout().bus.space };
  });
  check(roomEdits.level === -12 && roomEdits.space === "Cathedral" && /Cathedral/.test(roomEdits.state),
    "the Room's knobs change the multi's bus (level, space)", roomEdits);
  check(roomEdits.own === "own" && roomEdits.idle && roomEdits.undone && roomEdits.still === "Cathedral", "Own sends a voice through its own effects (its Send greys out), and undoes", roomEdits);
  check(roomEdits.off === -120, "a Send at the bottom of its knob is off", roomEdits);

  const roomSound = await ev(async () => {
    const sk = window.synthkit;
    const multi = sk.model.multiSave();
    const rms = (a, from, to) => { let s = 0; for (let i = from; i < to; i++) s += a[i] * a[i]; return Math.sqrt(s / (to - from)); };
    const tail = async (on) => {
      const mm = JSON.parse(JSON.stringify(multi));
      mm.bus.on = on;
      for (const p of mm.parts) p.patch.params["delay.mix"] = 0;   // only the room rings on
      const r = await sk.renderOffline({ multi: JSON.stringify(mm), seconds: 3, events: [{ t: 0, d: [0x90, 72, 100] }, { t: 0.3, d: [0x80, 72, 64] }] });
      return rms(r.left, 48000 * 1.5, 48000 * 2.5);
    };
    return { on: await tail(true), off: await tail(false) };
  });
  check(roomSound.on > 1e-4 && roomSound.on > roomSound.off * 10, "rendered in the worklet, the room rings on after the notes; without it, they stop", roomSound);

  // The multi's EQ, in the FX popover (API.md §5b, §8c): its On switch and a
  // dragged point land in the layout ("eq"), the FX button lights, and it's
  // saved with the multi.
  {
    await ev(() => { const l = window.synthkit.model.layout(); delete l.eq; l.bus = { ...(l.bus || {}), on: false }; window.synthkit.model.setLayout(l); });
    if (!(await page.locator(".pop-fx").isVisible())) await page.click(".multi-tab .pop-toggle-fx");
    const head = page.locator(".pop-fx .fx-eq-sub .fx-sub-title");
    await head.locator('[role="switch"], input, button:not(.info-btn)').first().click();
    const node = page.locator(".pop-fx .eq-node.is-low");
    await node.evaluate((e) => e.scrollIntoView({ block: "center" }));
    const bb = await node.boundingBox();
    await page.mouse.move(bb.x + bb.width / 2, bb.y + bb.height / 2);
    await page.mouse.down();
    await page.mouse.move(bb.x + bb.width / 2 + 30, bb.y + bb.height / 2 + 40, { steps: 6 });
    await page.mouse.up();
    const eq = await ev(() => window.synthkit.model.layout().eq);
    const lit = await ev(() => document.querySelector(".multi-tab .pop-toggle-fx").classList.contains("is-active"));
    const saved = await ev(() => window.synthkit.model.multiSave("x").eq);
    check(eq && eq.on && eq.bands[0].gain < -3 && eq.bands[0].freq > 120 && lit && saved && saved.bands[0].gain === eq.bands[0].gain,
      `the FX popover's EQ: On and a dragged Low point are in the layout (${eq && eq.bands[0].freq.toFixed(0)} Hz, ${eq && eq.bands[0].gain} dB), FX lights, it's saved`, { eq, lit, saved });
    await page.screenshot({ path: path.join(outDir, "fx-eq.png") });
    await ev(() => { const l = window.synthkit.model.layout(); delete l.eq; window.synthkit.model.setLayout(l); });
    check(!(await ev(() => document.querySelector(".multi-tab .pop-toggle-fx").classList.contains("is-active"))), "with the Room and EQ off, FX isn't lit");
    await page.click(".pop-fx .pop-close");
  }

  // ---- Linked controls (API.md §5b, links.js) ------------------------------------------------
  // Link on the multi's tab; the Linked bar's knobs, dots and ×; covers and
  // badges on a voice's own controls; undo; Add voice; saving; the audio thread.
  {
    await ev(() => window.synthkit.prefs.set({ warnUnsaved: false }));
    await page.selectOption(".sound-select", "m:factory:multis/bass-and-pad.json");
    await page.waitForTimeout(150);
    const st = () => ev(() => {
      const m = window.synthkit.model, l = m.layout();
      return { links: l.links || null, unlinked: l.parts.map((p) => p.unlinked || []), parts: l.parts.length,
        depth: [0, 1, 2].map((p) => m.getIn(p, "lfo1.depth")), rate: [0, 1, 2].map((p) => m.getIn(p, "lfo1.rate")), undo: m.history.undoLabel };
    });
    const before = await st();
    check(!before.links && await ev(() => document.querySelector(".link-bar").hidden && !document.querySelector(".ctl.is-linked")),
      "a factory multi starts with Link off: no Linked bar, no covers");
    check(before.rate[0] !== before.rate[1], "the two voices start with different LFO 1 rates", before.rate);
    await select(1);   // the shared values start from the selected voice: the pad
    await page.click(".multi-tab .pop-toggle-link");
    let s1 = await st();
    check(s1.links && s1.links.on && Object.keys(s1.links.params).join() === "lfo1.depth,lfo1.rate,delay.mix" && s1.rate[0] === before.rate[1] && s1.rate[1] === before.rate[1],
      "Link on: synth.json's default controls are linked, from the selected voice's values, in every voice", s1);
    check(await ev(() => !document.querySelector(".link-bar").hidden && document.querySelectorAll(".link-item").length === 3 &&
      document.querySelector(".multi-tab .pop-toggle-link").getAttribute("aria-pressed") === "true"),
      "the Linked bar shows a knob per linked control, and Link is lit");
    check(await ev(() => document.querySelector('.panels .ctl[data-param="lfo1.rate"], .voice-page .ctl[data-param="lfo1.rate"]').classList.contains("is-linked") &&
      !!document.querySelector('.voice-page .ctl[data-param="lfo1.rate"] .link-cover') && !document.querySelector('.voice-page .ctl[data-param="filter.cutoff"] .link-cover')),
      "a linked control on the voice's page is under a cover; one that isn't linked has none");
    // A voice's own modulation of a linked control: its dot is ringed, and the
    // knob's live ring under the cover keeps its colour.
    const modSrc = await ev(() => { const m = window.synthkit.model; const s = m.mod.sources.find((x) => x.id === "lfo2") || m.mod.sources[0]; m.setRoutes([...m.routes(), { src: s.id, dst: "lfo1.depth", amt: 0.5 }]); return s.name; });
    const dotsMod = await ev(() => [...document.querySelectorAll('.link-item[data-link="lfo1.depth"] .link-dot')].map((d) => [d.classList.contains("is-mod"), d.title]));
    check(!dotsMod[0][0] && dotsMod[1][0] && dotsMod[1][1].includes(modSrc), "a voice that modulates a linked control has a ringed dot, naming the source", dotsMod);
    check(await ev(() => { const c = document.querySelector('.voice-page .ctl.is-linked[data-param="lfo1.depth"]'); return c && getComputedStyle(c.querySelector(".knob-mod")).opacity === "0.9" && getComputedStyle(c.querySelector(".knob-dial")).opacity === "1"; }),
      "under the cover, the knob's modulation ring isn't greyed");
    await ev(() => window.synthkit.model.history.undo());
    check(await ev(() => !document.querySelector('.link-item[data-link="lfo1.depth"] .link-dot.is-mod')), "taking the route away takes the ring away");
    await page.screenshot({ path: path.join(outDir, "links-on.png") });
    // The shared knob moves every voice.
    await page.focus('.link-item[data-link="lfo1.rate"] .knob-dial');
    for (let i = 0; i < 5; i++) await page.keyboard.press("ArrowUp");
    s1 = await st();
    check(s1.rate[0] === s1.rate[1] && s1.rate[0] > before.rate[1] && Math.abs(s1.links.params["lfo1.rate"] - s1.rate[0]) < 1e-5,
      "the shared knob sets the control in every voice", s1);
    check(await ev(() => window.synthkit.model.dirtyParts[0] && window.synthkit.model.dirtyParts[1]), "the voices it moved show as changed");
    // The cover: unlink this voice (it keeps its value); the badge links it again.
    await page.click('.voice-page .ctl[data-param="lfo1.rate"] .link-cover');
    s1 = await st();
    check(s1.unlinked[1].includes("lfo1.rate") && await ev(() => !!document.querySelector('.voice-page .ctl[data-param="lfo1.rate"] .link-badge') &&
      !document.querySelector('.voice-page .ctl[data-param="lfo1.rate"]').classList.contains("is-linked")),
      "clicking the cover unlinks this voice: its control is live, with a badge", s1.unlinked);
    await page.focus('.voice-page .ctl[data-param="lfo1.rate"] .knob-dial');
    await page.keyboard.press("ArrowDown");
    const own = (await st()).rate;
    check(own[1] < own[0], "an unlinked voice's control moves that voice alone", own);
    await page.focus('.link-item[data-link="lfo1.rate"] .knob-dial');
    await page.keyboard.press("ArrowUp");
    s1 = await st();
    check(s1.rate[1] === own[1] && s1.rate[0] > own[0], "the shared knob leaves an unlinked voice alone", s1.rate);
    check(await ev(() => !document.querySelectorAll('.link-item[data-link="lfo1.rate"] .link-dot')[1].classList.contains("is-on")), "its dot on the bar is hollow");
    await page.click('.voice-page .ctl[data-param="lfo1.rate"] .link-badge');
    s1 = await st();
    check(!s1.unlinked[1].length && s1.rate[1] === s1.rate[0] && s1.undo.startsWith("linking LFO 1 Rate"),
      "the badge links it again: it takes the shared value (one undo step)", s1);
    await ev(() => window.synthkit.model.history.undo());
    s1 = await st();
    check(s1.unlinked[1].includes("lfo1.rate") && s1.rate[1] === own[1], "undo unlinks it again, with its own value back", s1);
    await ev(() => window.synthkit.model.history.redo());
    // The dots toggle a voice from the bar.
    await page.locator('.link-item[data-link="lfo1.depth"] .link-dot').nth(0).click();
    s1 = await st();
    check(s1.unlinked[0].includes("lfo1.depth"), "a dot on the bar unlinks its voice", s1.unlinked);
    await page.locator('.link-item[data-link="lfo1.depth"] .link-dot').nth(0).click();
    // + Link a control, and ×.
    await page.selectOption(".link-add", "filter.reso");
    s1 = await st();
    check(s1.links.params["filter.reso"] !== undefined && await ev(() => !!document.querySelector('.link-item[data-link="filter.reso"]')),
      "+ Link a control adds one to the bar", s1.links);
    const resoBefore = await ev(() => [0, 1].map((p) => window.synthkit.model.getIn(p, "filter.reso")));
    await page.click('.link-item[data-link="filter.reso"] .link-remove');
    s1 = await st();
    check(!("filter.reso" in s1.links.params) && await ev((r) => [0, 1].every((p) => window.synthkit.model.getIn(p, "filter.reso") === r[p]), resoBefore),
      "× stops linking it, and every voice keeps its value", s1.links);
    // Controls that aren't knobs: a menu (LFO 1 Shape) and a switch (LFO 1 Sync).
    const both = (id) => ev((id) => [0, 1].map((p) => window.synthkit.model.getIn(p, id)), id);
    const overlap = (a, b) => ev(([a, b]) => {
      const r = document.querySelector(a).getBoundingClientRect(), q = document.querySelector(b).getBoundingClientRect();
      return r.left < q.right && q.left < r.right && r.top < q.bottom && q.top < r.bottom;
    }, [a, b]);
    await page.selectOption(".link-add", "lfo1.shape");
    await page.selectOption('.link-item[data-link="lfo1.shape"] select.menu-select', { index: 4 });
    check(JSON.stringify(await both("lfo1.shape")) === "[4,4]", "a linked menu on the bar sets every voice", await both("lfo1.shape"));
    check(!await overlap('.link-item[data-link="lfo1.shape"] .link-remove', '.link-item[data-link="lfo1.shape"] .ctl-label') &&
      await ev(() => { const s = document.querySelector('.link-item[data-link="lfo1.shape"] select'); return s.scrollWidth <= s.clientWidth + 1; }),
      "the bar's menu isn't covered by its × or cut short");
    check(await ev(() => !!document.querySelector('.voice-page .ctl-menu.is-linked[data-param="lfo1.shape"] .link-cover')), "a voice's linked menu is under a cover");
    await page.selectOption(".link-add", "lfo1.sync");
    const sync0 = await both("lfo1.sync");
    await page.click('.link-item[data-link="lfo1.sync"] .ctl .toggle');
    const sync1 = await both("lfo1.sync");
    check(sync1[0] === sync1[1] && sync1[0] !== sync0[0], "a linked switch on the bar sets every voice", { sync0, sync1 });
    const sw = '.voice-page .ctl[data-param="lfo1.sync"]';
    check(await ev((sw) => !!document.querySelector(sw + ".is-linked .link-cover"), sw) && !await overlap(sw + " .link-cover-icon", sw + " .toggle"),
      "a voice's linked switch is under a cover, its link mark clear of the switch");
    await page.click(sw + " .link-cover");
    check(await ev((sw) => !!document.querySelector(sw + " .link-badge"), sw) && !await overlap(sw + " .link-badge", sw + " .toggle"),
      "an unlinked switch's badge doesn't cover the switch");
    await page.click(sw + " .toggle");
    const own2 = await both("lfo1.sync");
    check(own2[0] !== own2[1], "the unlinked switch moves its voice alone", own2);
    await page.click(sw + " .link-badge");
    check(JSON.stringify(await both("lfo1.sync")) === JSON.stringify(sync1), "its badge links it again, with the shared value");
    await page.click('.link-item[data-link="lfo1.shape"] .link-remove');
    await page.click('.link-item[data-link="lfo1.sync"] .link-remove');
    await page.screenshot({ path: path.join(outDir, "links-kinds.png") });
    // Right-click on a voice's control.
    await page.click('.voice-page .ctl[data-param="filter.cutoff"] .knob-dial', { button: "right" });
    const items = await ev(() => [...document.querySelectorAll(".menu .menu-item")].map((b) => b.textContent));
    check(items.includes("Link across voices"), "a linkable control's menu can link it", items);
    await page.keyboard.press("Escape");
    await ev(() => window.synthkit.app.closeMenu && window.synthkit.app.closeMenu());
    // Add voice: the new voice joins the links, keeping the others' choices.
    await page.locator('.link-item[data-link="lfo1.rate"] .link-dot').nth(1).click();   // the pad doesn't follow the rate
    const shared = (await st()).links.params["lfo1.depth"];
    const pluck = await ev(() => [...document.querySelector(".add-voice-select").options].find((o) => o.textContent === "Pluck").value);
    await page.selectOption(".add-voice-select", pluck);
    s1 = await st();
    check(s1.parts === 3 && s1.depth[0] === shared && s1.depth[1] === shared && s1.unlinked[2].includes("lfo1.rate") && !s1.unlinked[0].length,
      "Add voice: the new voice takes the shared values, and the others keep who follows what", s1);
    // Saved and loaded again.
    const saved = await ev(() => window.synthkit.model.multiSave("Linked"));
    check(saved.links && saved.links.on && saved.parts[2].unlinked && saved.parts[2].unlinked[0] === "lfo1.rate", "a saved multi keeps its links", saved.links);
    // The audio thread renders the same values (its own Multi applies the links).
    const r = await ev(async (ms) => { const out = await window.synthkit.renderOffline({ multi: JSON.stringify(ms), seconds: 0.3, events: [{ t: 0, d: [0x90, 60, 100] }] }); return out.left.some((v) => v !== 0); }, saved);
    check(r, "the linked multi renders in the worklet");
    // Off: every voice keeps its values; on again remembers the bar.
    const vals = (await st()).depth;
    await page.click(".multi-tab .pop-toggle-link");
    s1 = await st();
    check(s1.links && !s1.links.on && JSON.stringify(s1.depth) === JSON.stringify(vals) && await ev(() => document.querySelector(".link-bar").hidden && !document.querySelector(".ctl.is-linked, .link-badge")),
      "Link off: the bar and covers go, every voice keeps its values, the list is remembered", s1);
    await page.selectOption(".add-voice-select", pluck);
    s1 = await st();
    const pluckRate = await ev(() => { const m = window.synthkit.model, e = m.info.presets.find((p) => p.patch && p.patch.name === "Pluck"); const v = e.patch.params["lfo1.rate"]; return v === undefined ? m.param("lfo1.rate").def : v; });
    check(Math.abs(s1.rate[0] - pluckRate) < 1e-4 && s1.rate[0] !== s1.rate[1], "with Link off, a new voice keeps its preset's values", { rate: s1.rate, pluckRate });
    await ev(() => { const m = window.synthkit.model; m.history.undo(); m.history.undo(); });
    check((await st()).links.on, "undo turns Link back on");
  }

  // The keyboard shows which voice plays each key (live, through the worklet's meters).
  {
    await ev(() => { const s = window.synthkit.app.sound; s.load(s.factoryMultis.find((m) => m.name === "Bass, pad and lead")); });
    await page.evaluate(() => { for (const n of [43, 55, 60, 64, 67]) window.synthkit.app.noteOn(n, 100); });
    const voices = () => ev(() => Object.fromEntries([...document.querySelectorAll(".key.is-down")].map((k) => [k.dataset.note, [...k.querySelectorAll(".key-voices i")].map((i) => i.textContent).join("+")])));
    await page.waitForTimeout(500);
    let v = await voices();
    check(v[43] === "1" && v[55] === "2" && v[60] === "2" && v[64] === "2" && v[67] === "3", "the keyboard shows the bass on the lowest key, the lead on the highest, the pad between", v);
    await page.screenshot({ path: path.join(outDir, "multi-by-note-keys.png"), fullPage: true });
    await page.evaluate(() => window.synthkit.app.noteOff(67));
    await page.waitForTimeout(400);
    v = await voices();
    check(v[64] === "3" && v[67] === undefined, "let the top key go and the lead moves to the next", v);
    await page.evaluate(() => { for (const n of [43, 55, 60, 64]) window.synthkit.app.noteOff(n); });
    await page.waitForTimeout(200);
    check(Object.keys(await voices()).length === 0 && await ev(() => !document.querySelector(".key-voices")), "and the keys are plain again when they're up");
  }

  // A multi scenario (the render tool's format) through the worklet, written
  // for comparison with the native renderer.
  for (const [si, scenarioPath] of scenarioPaths.entries()) {
    const sc = JSON.parse(fs.readFileSync(scenarioPath, "utf8"));
    if (typeof sc.multi === "string" && sc.multi.includes("/")) sc.multi = JSON.parse(fs.readFileSync(path.join(path.dirname(scenarioPath), "..", `${sc.multi}.json`), "utf8"));
    const out = await ev(async (sc) => {
      const sk = window.synthkit;
      // A factory multi by name, or the multi itself (as the render tool takes either).
      const multi = typeof sc.multi === "object" ? sc.multi : sk.model.info.multis.find((m) => m.path.endsWith("/" + sc.multi + ".json")).multi;
      const events = sc.events.map((e) => ({ t: e.t, d: e.on !== undefined ? [0x90 | (e.ch || 0), e.on, e.vel ?? 100] : [0x80 | (e.ch || 0), e.off, 64] }));
      const r = await sk.renderOffline({ multi: JSON.stringify(multi), events, seconds: sc.length, sampleRate: 48000, transport: { bpm: 120, playing: false, num: 4, den: 4 } });
      return { left: Array.from(r.left), right: Array.from(r.right) };
    }, sc);
    const n = out.left.length, buf = Buffer.alloc(n * 8);
    for (let i = 0; i < n; i++) { buf.writeFloatLE(out.left[i], i * 8); buf.writeFloatLE(out.right[i], i * 8 + 4); }
    const file = si === 0 ? "web-render.f32" : `web-render-${path.basename(scenarioPath, ".json")}.f32`;
    fs.writeFileSync(path.join(outDir, file), buf);
    pass(`multi scenario ${path.basename(scenarioPath)} rendered through the worklet: ${(n / 48000).toFixed(2)} s`);
  }

  // ---- Pan and Tune are mod destinations, from the voice row's own knobs ------------------------
  {
    const ctx2 = await browser.newContext({ viewport: { width: 1440, height: 1000 } });
    const p2 = await ctx2.newPage();
    p2.on("pageerror", (e) => errors.push(String(e)));
    await p2.goto(url);
    await p2.waitForFunction(() => window.synthkit && window.synthkit.model, null, { timeout: 15000 });
    for (const [id, name] of [["sk.pan", "Pan"], ["sk.a4", "Tune"]]) {
      await p2.click(`.single-tab [data-param="${id}"] .knob-dial`, { button: "right" });
      await p2.click('.menu-item:has-text("Modulate")');
      await p2.click('.pick-pop .pick-cat:text-is("LFOs")');
      await p2.click('.pick-pop .pick-item:has-text("LFO 1")');
      const last = await p2.evaluate(() => window.synthkit.model.routes().pop());
      const shown = await p2.evaluate(() => [...document.querySelectorAll(".route .pick-btn")].map((b) => b.textContent));
      check(last && last.dst === id && last.src === "lfo1" && shown.some((t) => t.startsWith(name)), `right-click ${name} → Modulate routes to it`, { last, shown });
    }
    await p2.keyboard.down("a");
    const ringed = await p2.waitForFunction(() => ["sk.pan", "sk.a4"].every((id) => document.querySelector(`.single-tab [data-param="${id}"] .knob-mod`).getAttribute("d")), null, { timeout: 8000 }).then(() => true, () => false);
    check(ringed, "Pan and Tune show their modulation rings while a note plays");
    await p2.screenshot({ path: path.join(outDir, "pan-tune-rings.png") });
    await p2.keyboard.up("a");
    await ctx2.close();
  }

  check(errors.length === 0, "no console errors", errors);
  await browser.close();
  console.log(failures.length ? `FAILED: ${failures.length}` : "OK");
  process.exit(failures.length ? 1 : 0);
}

main().catch((e) => { console.error(e); process.exit(1); });
