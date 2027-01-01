// A synth's sample pack in the page (API.md §5c): found beside the page, and
// at the site's root from a preview in pr/<number>/; a pack that isn't there
// says so, and the next click tries again.
//
//   node web/test/pack-test.cjs <synth.html> <out-dir>
//
// Needs <synth>-pack/ beside the page, and a synth that plays middle C.
const fs = require("fs");
const path = require("path");
const { chromium } = require("playwright");

let failures = 0;
const pass = (m) => console.log("  PASS  " + m);
const fail = (m) => { failures++; console.log("  FAIL  " + m); };

(async () => {
  const [html, outDir] = process.argv.slice(2);
  if (!html || !outDir) { console.error("usage: node pack-test.cjs <synth.html> <out-dir>"); process.exit(2); }
  const packDir = path.basename(html, ".html") + "-pack", from = path.join(path.dirname(html), packDir);
  const site = path.join(outDir, "site"), pr = path.join(site, "pr", "7");
  fs.rmSync(site, { recursive: true, force: true });
  fs.mkdirSync(pr, { recursive: true });
  fs.copyFileSync(html, path.join(site, "index.html"));
  fs.copyFileSync(html, path.join(pr, "index.html"));
  fs.cpSync(from, path.join(site, packDir), { recursive: true });
  const browser = await chromium.launch();

  const open = async (file) => {
    const page = await browser.newPage();
    await page.goto("file://" + path.resolve(file));
    await page.waitForFunction(() => window.synthkit);
    return page;
  };
  const play = async (page) => {
    await page.mouse.click(5, 5);
    await page.evaluate(() => window.synthkit.app.noteOn(60, 110));
    return page.waitForFunction(() => /^[1-9]/.test(window.synthkit.app.voices.textContent), null, { timeout: 5000, polling: 15 }).then(() => true, () => false);
  };
  for (const [what, file] of [["beside the page", path.join(site, "index.html")], ["at the site's root, from pr/<number>/", path.join(pr, "index.html")]]) {
    const page = await open(file);
    if (await play(page)) pass("the samples play: " + what); else fail("no sound with the samples " + what);
    await page.close();
  }

  // Gone: the click says why; back again: the next click starts the sound.
  fs.renameSync(path.join(site, packDir), path.join(site, "away"));
  const page = await open(path.join(site, "index.html"));
  await page.mouse.click(5, 5);
  const said = await page.waitForFunction(() => (document.querySelector(".toasts").textContent.match(/samples didn't load/) || [])[0], null, { timeout: 5000 }).then(() => true, () => false);
  if (said) pass("a missing pack says so"); else fail("a missing pack says nothing");
  if (await page.evaluate(() => window.synthkit.app.audio.running)) fail("the sound started without its samples");
  fs.renameSync(path.join(site, "away"), path.join(site, packDir));
  if (await play(page)) pass("once it's there, the next click starts the sound"); else fail("the sound doesn't start once the pack is back");
  await browser.close();
  console.log(failures ? `FAILED: ${failures}` : "OK");
  process.exit(failures ? 1 : 0);
})();
