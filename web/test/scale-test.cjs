// The Scale control, picker, editor and Scala files (PAGE.md *Scales*), in
// headless Chromium, and that what's picked is what's heard.
//
//   node web/test/scale-test.cjs <page.html> <out-dir>
const fs = require("fs"), path = require("path");
const { chromium } = require("playwright");

(async () => {
  const [html, outDir] = process.argv.slice(2);
  fs.mkdirSync(outDir, { recursive: true });
  let failed = 0;
  const check = (ok, what, got) => { console.log(`${ok ? "PASS" : "FAIL"}  ${what}${ok || got === undefined ? "" : `: ${JSON.stringify(got)}`}`); if (!ok) failed++; };
  const browser = await chromium.launch();
  const page = await browser.newPage({ viewport: { width: 1280, height: 860 }, acceptDownloads: true });
  page.on("pageerror", (e) => check(false, `page error: ${e.message}`));
  await page.goto("file://" + path.resolve(html));
  await page.waitForFunction(() => window.synthkit && document.querySelector(".scale-field"));
  const ev = (f, a) => page.evaluate(f, a);
  const F = ".single-tab .scale-field", row = (n) => `.scale-pop .scale-row:text-is("${n}")`;
  const slots = () => ev(() => window.synthkit.model.custom("sk.scale").slots.map((s) => s && { name: s.scale.name, root: s.root, cents: s.scale.notes.map((n) => n[1]) }));
  const name = () => ev((f) => document.querySelector(f + " .scale-name").textContent, F);
  const cents = (note) => ev((n) => { const e = document.querySelector(`.key[data-note="${n}"] .key-cents`); return e ? e.textContent : ""; }, note);
  // The pitch of a key, measured from the worklet's own sound: a sine, by its zero crossings.
  const heard = (note) => ev(async (n) => {
    const sk = window.synthkit, patch = sk.model.savePatch();
    Object.assign(patch.params, { "osc1.wave": 3, "osc2.level": 0, "sub.level": 0, "noise.level": 0, drift: 0, "delay.mix": 0, "reverb.mix": 0, "filter.cutoff": 20000, "filter.env": 0, "filter.reso": 0, "filter.drive": 0 });
    const spec = sk.model.param("osc1.wave").choices || [];
    if (spec.includes("Sine")) patch.params["osc1.wave"] = spec.indexOf("Sine");
    const r = await sk.renderOffline({ multi: JSON.stringify({ format: "sk.multi", version: 1, synth: sk.model.info.synth.id, parts: [{ patch }] }), seconds: 1.4, sampleRate: 48000, events: [{ t: 0, d: [0x90, n, 100] }] });
    const x = r.left, at = [];
    for (let i = 14400; i < 62400; i++) if (x[i - 1] < 0 && x[i] >= 0) at.push(i - 1 + x[i - 1] / (x[i - 1] - x[i]));
    return 69 + 12 * Math.log2(48000 * (at.length - 1) / (at[at.length - 1] - at[0]) / 440);
  }, note);
  const near = (a, b) => Math.abs(a - b) < 0.01;   // one cent

  // Choosing.
  check(await name() === "Chromatic" && await ev((f) => document.querySelector(f + " .scale-root").hidden && document.querySelector(f + " .scale-edit").hidden, F),
    "a new sound is chromatic, with nothing else to see");
  check(near(await heard(64), 64), "…and E is E", await heard(64));
  await page.click(`${F} .scale-name`);
  check(await ev(() => { const p = document.querySelector(".scale-pop").getBoundingClientRect(); return p.bottom <= innerHeight && p.top >= 0 && p.right <= innerWidth; }),
    "the picker opens over the page, inside the window");
  check(await ev(() => { const b = document.querySelector(".scale-pop-body"), n = document.querySelectorAll(".scale-row").length; return n === window.synthkit.model.info.scales.length && b.scrollHeight <= b.clientHeight; }), "every scale shows at once, with nothing to scroll");
  await page.screenshot({ path: path.join(outDir, "scale-picker.png") });
  await page.click(".scale-pop .sound-filter");
  await page.click('.menu-item:has-text("Arab maqam (5)")');
  check(await ev(() => [...document.querySelectorAll(".scale-row")].map((e) => e.textContent).join()) === "Rast,Bayati,Sikah,Saba,Hijaz", "the filter shows one tradition");
  await page.click(".scale-pop .sound-filter");
  await page.click('.menu-item:has-text("All (")');
  await page.click(row("Bayati"));
  check(await name() === "Bayati" && await ev(() => document.querySelector(".scale-pop").hidden), "a click picks the scale and closes the picker");
  await page.selectOption(`${F} .scale-root`, { label: "D" });
  check(JSON.stringify(await slots()) === JSON.stringify([{ name: "Bayati", root: 2, cents: [0, 150, 300, 500, 700, 800, 1000] }]), "Root moves it", await slots());
  check(await cents(64) === "−50" && await cents(65) === "" && await ev(() => document.querySelector('.key[data-note="62"]').classList.contains("is-root") && document.querySelector('.key[data-note="71"]').classList.contains("is-out")),
    "the keyboard shows the root, the retuned keys and the keys outside", await cents(64));
  check(near(await heard(64), 63.5) && near(await heard(62), 62), "E is heard a quarter tone flat, D as it was", await heard(64));
  check(near(await heard(71), 70), "B isn't in it: it plays B flat", await heard(71));
  await page.click(`${F} .scale-lock`);
  check(near(await heard(71), 71), "Lock keys off: B plays B", await heard(71));
  await page.click(`${F} .scale-lock`);

  // Editing.
  await page.click(`${F} .scale-edit`);
  await page.locator(".scale-note input").nth(1).focus();
  for (let i = 0; i < 10; i++) await page.keyboard.press("ArrowDown");
  check((await slots())[0].cents[1] === 140 && await name() === "Bayati *" && await cents(64) === "−60" && near(await heard(64), 63.4), "a note's slider shades it, and the name says so", await slots());
  check(await ev(() => document.querySelector(".scale-pop").getBoundingClientRect().bottom <= document.querySelector(".keyboard .keys").getBoundingClientRect().top && document.querySelector(".scale-pop .scale-ruler").getAttribute("aria-label").includes("140")),
    "the editor leaves the keys clear, and its ruler follows");
  await page.screenshot({ path: path.join(outDir, "scale-editor.png") });
  await page.fill(".scale-depth", "50");
  check(near(await heard(64), 63.7) && await cents(64) === "−30", "Depth 50% is half way from the piano", await heard(64));
  await page.fill(".scale-depth", "100");
  await page.click(".scale-pop .scale-add");
  await page.keyboard.press("Escape");
  check((await slots()).length === 1 && await ev(() => window.synthkit.model.get("sk.scaleSlot")) === 0, "closing the picker without choosing a second scale adds none", await slots());
  await page.click(`${F} .scale-edit`);
  await page.click(".scale-pop .scale-add");
  await page.click(row("19 equal steps"));
  const two = await slots();
  check(two.length === 2 && two[0].cents[1] === 140 && two[1].name === "19 equal steps", "a second scale goes in slot B; A keeps its shading", two);
  check(await ev((f) => document.querySelectorAll(f + " .scale-slot").length, F) === 2, "with two, the slots show");
  check(near(await heard(81), 74), "19 equal steps: nineteen keys up is an octave", await heard(81));
  check(await ev(() => document.querySelector(".single-tab .voice-counter").disabled), "Counter is off for a scale far from the piano's");
  await page.click(`${F} .scale-slot >> text=A`);
  check(near(await heard(64), 63.4), "slot A brings Bayati back", await heard(64));
  await page.click(`${F} .scale-edit`);
  await page.click(".scale-pop .scale-reset");
  check((await slots())[0].cents[1] === 150 && await name() === "Bayati", "Reset notes goes back to the library's");
  const [dl] = await Promise.all([page.waitForEvent("download"), page.click(".scale-pop .scale-export")]);
  const scl = path.join(outDir, "Bayati.scl");
  await dl.saveAs(scl);
  await page.keyboard.press("Escape");
  check(await ev(() => document.querySelector(".scale-pop").hidden), "Escape closes it");

  // Scala files.
  fs.writeFileSync(path.join(outDir, "ptolemy.scl"), "! ptolemy.scl\r\n!\r\nIntense diatonic\r\n 7\r\n!\r\n 9/8\r\n 5/4\r\n 4/3\r\n 3/2\r\n 5/3\r\n 15/8\r\n 2/1\r\n");
  fs.writeFileSync(path.join(outDir, "broken.scl"), "hello\nworld\n");
  await page.click(`${F} .scale-name`);
  await page.setInputFiles(".scale-pop input[type=file]", path.join(outDir, "ptolemy.scl"));
  await page.waitForFunction(() => window.synthkit.model.custom("sk.scale").slots[0].scale.name === "ptolemy");
  check(await ev(() => document.querySelector(".scale-pop").hidden), "importing one picks it");
  check(near(await heard(66), 65.863), "a Scala file plays: a pure major third above D", await heard(66));
  await page.setInputFiles(".scale-pop input[type=file]", scl);
  await page.waitForFunction(() => /^Bayati/.test(window.synthkit.model.custom("sk.scale").slots[0].scale.name));
  const again = (await slots())[0];
  check(again.name === "Bayati 2" && JSON.stringify(again.cents) === "[0,150,300,500,700,800,1000]", "an exported scale imports as it was, under a name of its own", again);
  await page.setInputFiles(".scale-pop input[type=file]", path.join(outDir, "broken.scl"));
  await page.waitForFunction(() => /Couldn't read broken/.test(document.querySelector(".toasts").textContent));
  check((await slots())[0].name === "Bayati 2", "a file that isn't one says so and changes nothing");

  // Undo, and a saved sound.
  await ev(() => { const hi = window.synthkit.model.history; while (hi.canUndo) hi.undo(); });
  check(await name() === "Chromatic" && await cents(64) === "", "undo goes all the way back, and the page follows");
  await ev(() => window.synthkit.model.setCustom("sk.scale", { slots: [{ root: 0, scale: "Slendro" }] }));
  const back = await ev(() => { const m = window.synthkit.model, p = m.savePatch(); m.setCustom("sk.scale", { slots: [] }); m.loadPatch(p); const s = m.custom("sk.scale").slots[0].scale; return [s.name, s.period, s.notes.length]; });
  check(JSON.stringify(back) === '["Slendro",1208,5]', "a sound saves its scale whole", back);
  // Phone width.
  await page.setViewportSize({ width: 390, height: 800 });
  await page.click(`${F} .scale-name`);
  check(await ev(() => { const r = document.querySelector(".scale-pop").getBoundingClientRect(); return r.left >= 0 && r.right <= innerWidth && r.top >= 0 && r.bottom <= innerHeight && document.querySelector(".scale-pop-body").scrollHeight <= r.height; }), "the picker fits a phone");
  await page.screenshot({ path: path.join(outDir, "scale-phone.png") });
  await browser.close();
  console.log(failed ? `${failed} failed` : "OK");
  process.exit(failed ? 1 : 0);
})();
