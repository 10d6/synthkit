# synthkit — notes for Claude

synthkit is a shared foundation for software synths. Each synth lives in its
own repo, pulls synthkit in as a pinned submodule, and ships as a web app
(for quick iteration) and as VST3/AU plugins (for use in a DAW).

The owner plays synths and gives feedback; Claude writes the code and opens
PRs. The owner tests via the GitHub Pages build of each PR, and installs plugin
builds from CI artifacts at milestones.

## Ground rules

1. **`API.md` is the contract.** Synth work should only need `API.md` plus the
   synth's own repo. Any PR that changes the public API updates `API.md` in the
   same PR. If you catch yourself reading kit source to build a synth, the doc
   is missing something — fix the doc. What the page does for a player (menus,
   tabs, editors, dialogs) goes in `PAGE.md`, and a PR that changes it updates
   `PAGE.md`; API.md links to it rather than repeating it.
2. **`core/` has no dependencies on JUCE or the browser.** Plain C++20 and the
   standard library only. Platform code lives in `web/` and `plugin/`. The
   plugin window is the web page, so UI work happens once, in `web/shell/`.
3. **Real-time safety.** No allocation, locks, I/O or exceptions on the audio
   thread (`start`, `release`, `render`, `processGlobal`, `processEvents`,
   `tune`, `allocateVoice`). Allocate in `prepare`. Core and synth code never
   `throw`/`catch` at all (the browser build has no exceptions); use `sk::fail(msg)` for definition errors and
   `Json::tryParse` for input that may be malformed.
4. **Stable identifiers.** Parameter IDs, `synth.json` `id`, `pluginCode`,
   `vendorCode` and `bundleId`, and the order of `links`, never change once
   released. Patches store real units, not normalised values.
5. **Build for synths that exist.** A feature goes into the kit when a second
   synth needs it. Until then it lives in the synth repo. Gaps a synth repo
   finds in `API.md` get fixed here, in the doc or the kit.
6. **Expect unusual synths.** The owner's synths often have very custom
   behaviour (per-note detune tables, self-generating note sequences,
   note-triggered tempo-locked modulation). Musical time — beats, bars, time
   signature — is a first-class input alongside velocity and pitch. Kit
   defaults must always be overridable through the escape hatches and custom
   state in `API.md` — never design a kit feature that forces one way of doing
   things without a way out.
7. **Verify by rendering.** Every DSP or engine change is checked with the
   offline render tool (`tools/render`) before a PR: no NaN/inf, no clipping,
   no unexpected silence, presets round-trip. Attach rendered WAVs or the web
   preview link when the change is audible.

## Layout

```
API.md                   the contract for synth repos (rule 1)
PAGE.md                  what a player sees and does on the kit's page

core/include/synthkit/   public headers
  synth.h                  what synths use (voices, contexts, Synth)
  engine.h                 what adapters use (Engine, SynthInfo)
  multi.h                  Multi: parts, zones, bus, links (API.md §5b)
  params.h, patch.h, custom.h, json.h, messages.h (page <-> engine, §9b),
  midi.h, transport.h, metronome.h (§7), error.h (sk::fail),
  pack.h (sk::pack, the sample pack, §5c)
  dsp/…                    sk::dsp blocks (§8); dsp/eq.h is the EQ (§8c)
  reverb.h                 dsp::Reverb (§8b, from 10d6/piano)
  webaudio/…               sk::wa: Web Audio's nodes (§8a)
core/src/
  scale.cpp                scales: pitches, steps, the library (§4c)
  engine.cpp               voices, events, transport, echo, interval, counter
  multi.cpp                a Multi: parts, zones, router, mix
  modulation.cpp           sources, matrix, LFOs, shapes
  arp.cpp, seq.cpp         arpeggiator (pattern banks); step sequencer (a lane per key)
  automation.cpp           the automation curves (§4b): the data, and how they're saved
  autoplay.cpp             plays and records them, for the arpeggiator and the sequencer
  take.h                   recording a curve: what the page and the audio thread tell each other
  arpgen.cpp               pattern generator, Evolve
  eventlog.h               the diagnostics log (§10a)
  metronome.h              the metronome's sounds and timing
  params.cpp, json.cpp, error.cpp, make_engine.cpp

web/wasm/                C API exported to JavaScript
web/shell/               the page: template.html, style.css, worklet.js,
                         recorder-worklet.js (stamps a take's audio and MIDI), js/:
  app.js                   boot, header, the bridge for a synth's own page (§9a)
  model.js, audio.js, host.js (plugin bridge), wasi.js, pack.js (loads the sample pack)
  controls.js, panels.js, modulation.js, reset.js, history.js (undo), dialog.js
  scales.js                the Scale control, picker, editor, Scala files, the keyboard's marks
  arp.js                   the piano roll and pattern generator
  sidekeys.js              the piano down the side of the piano roll and pitch curves
  automation.js            the automation curves, under the piano roll
  autorecord.js            recording those curves from a control or a wheel
  presets.js, sound.js     the preset menu; the sound menu (single/multi, Make Multi)
  rack.js                  the rack: a voice's row and strip, voice tabs, Add voice, popovers, meters
  multi.js, bus.js, eq.js, links.js   Layers and splits; the Room; the EQ; Link and the Linked bar
  keyboard.js, controllers.js, midi.js, clock.js, metronome.js
  recorder.js              Record and its takes (WAV, MIDI, sound)
  spectrum.js, diagnostics.js
web/pack.py              inlines everything into one <synth>.html (and joins a
                         synth's ui/page.js modules into one scope); writes a
                         sample pack's parts beside it
web/test/                headless Chromium: browser-test.cjs (the page),
                         plugin-ui-test.cjs (the page in plugin mode),
                         multi-test.cjs (sound menu, rack, zones), page-test.cjs
                         (a synth's own page), record-test.cjs (recording),
                         pack-test.cjs (a sample pack), webaudio-parity.cjs,
                         bench-web.cjs (browser speed); compare.py (browser vs native)

plugin/                  JUCE adapter: Processor (engine, params, state,
                         transport), Editor (web view + page bridge), Settings
                         (shared store), test/PluginCheck (DAW-style check)
cmake/                   synthkit_add_synth() + preset and sample-pack embedding
                         (pack-coff.py: for Visual Studio); plugin.cmake
                         (JUCE, pinned, and the <name>_plugin targets)

tools/render/            <synth>_render: scenarios, generic checks, WAV output
tools/stress.py          random playing through <synth>_render: every note must stop
tools/wa_parity/         synthkit_wa_parity: renders tests/webaudio with sk::wa
tools/new-synth.py       a new synth repo from template/
tools/ci/                deps.sh, plugin.sh: CI steps shared by synthkit and
                         every synth repo (pinned with the submodule);
                         random-playing.sh: synthkit's stress runs
tests/core_tests.cpp     kit unit tests (no framework; TEST/CHECK macros)
tests/webaudio/          sk::wa parity scenarios

examples/basic/          subtractive synth exercising the whole API; a few sounds to try
                         multis with (what only tests play is in tests/sounds, tests/multis)
examples/reed/           pump organ with its own page (ui/page.*), messages
                         (treadles) and sk::wa blocks
examples/hits/           three drum sounds from a sample pack (make-pack.py makes it)
template/                a new synth repo ({{PLACEHOLDERS}}), filled in by
                         tools/new-synth.py
```

## Fresh workspace

A new session's workspace has none of the toolchains. Install them first
(Ubuntu; the same script CI uses, safe to re-run):

```
tools/ci/deps.sh native && tools/ci/deps.sh web && tools/ci/deps.sh plugin
```

Chromium and Playwright are usually preinstalled in the cloud workspace
(`NODE_PATH=$(npm root -g) node …` if `require("playwright")` fails); if not,
`npm install --no-save playwright@1.48.2 && npx playwright install --with-deps chromium`.
pluginval: download `pluginval_Linux.zip` from
https://github.com/Tracktion/pluginval/releases. JUCE is fetched by CMake (or
`git clone --depth 1 --branch 9.0.4 https://github.com/juce-framework/JUCE
/tmp/juce9` once and pass `-DFETCHCONTENT_SOURCE_DIR_JUCE=/tmp/juce9` to save
time). The browser build is Linux-only (Ubuntu's wasm32 packages).

## Starting a new synth (in a new conversation)

The owner creates an empty GitHub repo and gives the session access to it and
to synthkit, plus the synth's design (an earlier chat, a sketch, a description).
Then:

1. Clone synthkit and the new repo; set up the workspace (above).
2. `python3 synthkit/tools/new-synth.py <new repo> --name "…" --plugin-code Xxxx`
   (run `--help`; the codes are permanent, so choose them with the owner if
   unsure). Commit the untouched scaffold to `main` so PRs have a base.
3. Build the synth on a branch, working from `API.md` only, and open a PR.
   Anything API.md lacks goes into a synthkit PR (doc fix or kit change), and
   the synth's submodule moves to it.
4. Remind the owner to turn on Pages (Settings → Pages → `gh-pages` / root)
   for the preview link.

## Commands

```
cmake -S . -B build -G Ninja && cmake --build build
./build/synthkit_tests                                        # kit unit tests
./build/examples/basic/basic_render --check examples/basic --out build/renders
./build/examples/basic/basic_render examples/basic/tests/chord.json --out x.wav
python3 tools/stress.py build/examples/basic/basic_render 100 delay.mix=0   # random playing; --mode overlap too
```

Browser build (`tools/ci/deps.sh web`):

```
cmake -S . -B build-web -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/wasm32-wasi.cmake && cmake --build build-web
node web/test/browser-test.cjs build-web/web/basic.html build-web/test examples/basic/tests/demo-pump.json --kit-ui
./build/examples/basic/basic_render examples/basic/tests/demo-pump.json --block 128 --out build-web/test/native.wav
python3 web/test/compare.py build-web/test/web-render.f32 build-web/test/native.wav
node web/test/plugin-ui-test.cjs build-web/web/basic.html build-web/test   # the page in plugin mode
node web/test/multi-test.cjs build-web/web/basic.html build-web/test/multi examples/basic/tests/multi-split.json   # sound menu, rack, zones
./build/examples/basic/basic_render examples/basic/tests/multi-split.json --block 128 --out build-web/test/multi/native.wav
python3 web/test/compare.py build-web/test/multi/web-render.f32 build-web/test/multi/native.wav
node web/test/record-test.cjs build-web/web/basic.html build-web/test/record   # recording: the WAV and MIDI files
node web/test/scale-test.cjs build-web/web/basic.html build-web/test/scale   # scales: the controls, Scala files, the pitch heard
node web/test/bench-web.cjs build-web/web/basic.html examples/basic/tests/demo-pump.json   # browser speed
```

The opt-in SIMD browser build (`-DSYNTHKIT_WASM_SIMD=ON`, API.md §11) goes in
its own build directory, say `build-web-simd`; CI checks it renders exactly
what the plain build does.

Web Audio blocks (`sk::wa`, API.md §8a) against Chromium's own nodes:

```
cmake --build build --target synthkit_wa_parity && mkdir -p build/wa
./build/synthkit_wa_parity tests/webaudio/parity.json build/wa
node web/test/webaudio-parity.cjs tests/webaudio/parity.json build/wa
```

Changing an `sk::wa` block means it must still match the browser: run these,
and add a case to `tests/webaudio/parity.json` for anything new. The blocks
follow Chromium's code (BSD; notice in `core/include/synthkit/webaudio.h`), so
when they disagree, read Chromium's `third_party/blink/renderer/platform/audio`
and `modules/webaudio` rather than tuning numbers.

A synth's own page (API.md §9a) and messages (§9b), with examples/reed:

```
./build/examples/reed/reed_render --check examples/reed
node web/test/page-test.cjs build-web/web/reed.html build-web/test-reed
node web/test/browser-test.cjs build-web/web/reed.html build-web/test-reed examples/reed/tests/pump.json
./build/examples/reed/reed_render examples/reed/tests/pump.json --block 128 --out build-web/test-reed/native.wav
python3 web/test/compare.py build-web/test-reed/web-render.f32 build-web/test-reed/native.wav
```

A sample pack (API.md §5c), with examples/hits:

```
./build/examples/hits/hits_render --check examples/hits
node web/test/browser-test.cjs build-web/web/hits.html build-web/test-hits examples/hits/tests/beat.json
node web/test/pack-test.cjs build-web/web/hits.html build-web/test-hits
```

Plugins (needs the page built first; `tools/ci/deps.sh plugin`):

```
cmake -S . -B build-plugin -G Ninja -DSYNTHKIT_PLUGIN=ON -DSYNTHKIT_WEB_UI_DIR=$PWD/build-web/web \
  [-DFETCHCONTENT_SOURCE_DIR_JUCE=/tmp/juce9] && cmake --build build-plugin
xvfb-run -a build-plugin/examples/basic/basic_plugin_check_artefacts/Release/basic_plugin_check \
  "build-plugin/examples/basic/basic_plugin_artefacts/Release/VST3/synthkit Basic.vst3"
xvfb-run -a pluginval --strictness-level 10 --validate-in-process "<same .vst3>"
```

New synth repo from the template (`--link-synthkit` symlinks instead of a
submodule, for testing the template against this checkout):

```
python3 tools/new-synth.py /tmp/newsynth --name "Glass Rain" --link-synthkit .
```

The template is checked in CI (the "Template synth" job). Template changes are
API changes for synth repos: keep API.md §1 in step.

The standalone runs under Xvfb (`~/.asoundrc` with `pcm.!default { type null }`
gives it an audio device); screenshot with ImageMagick `import -window root`.

The browser test writes screenshots (desktop, phone, dark) to `build-web/test/`.
Look at them after any UI change. Emscripten can't be installed here (its
download host is blocked); the browser build uses plain clang + wasi-libc.

The browser test emulates a real browser's autoplay rule. Playwright's
`evaluate()` and `waitForFunction()` count as user gestures (for a few
seconds), so a test of "nothing may start before a click" must not touch the
page until it clicks.

Stress runs set the delay's mix to 0: a delay or reverb keeps sounding after the
last note, and a loud passage's echoes can still be above -80 dBFS 3 s later.
That is not a stuck note. To tell, render the saved `stuck_<seed>.json` with the
effect's mix at 0: if the tail is gone, it was the effect; anything still
ringing then is a voice.

Run the native checks before every PR. For DSP changes, also look at the renders
(spectrograms show clicks as vertical lines) and run a sanitizer build:
`-DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS="-O1 -fsanitize=address,undefined"`
(use GCC; clang's ASan runtime isn't installed in the workspace).

## Targets

- Owner's main setup: **Windows + Ableton Live 11** → VST3 is the primary
  plugin target; Windows CI matters most. (Live 11 has no CLAP support.)
- Occasional **macOS + GarageBand** → AU (GarageBand loads AU only).
- Reaper may be used later (loads VST3/AU; CLAP optional).

## Licensing

JUCE is used only in `plugin/` (under JUCE's Starter or AGPLv3 terms).
Everything else must stay JUCE-free so it can be
licensed independently. It's our own code, except that the `sk::wa` blocks
(`core/include/synthkit/webaudio/`) follow Chromium's Web Audio code, which is
BSD-licensed: keep its notice in `webaudio.h`, and when a license is chosen
the plugin zips and release notes need that notice too. No license chosen yet.

## CI

The repo is public, with GitHub Pages serving the `gh-pages` branch: CI
publishes `main` at https://10d6.github.io/synthkit/ and each PR at
`/pr/<number>/` (with examples/reed at `…/reed.html` and examples/hits at `…/hits.html`), and comments the link
on the PR. On every PR: Linux build + tests (release and sanitizers, both
examples' `--check` and `tools/ci/random-playing.sh`; the sanitizers run as two
jobs side by side), the browser build (the "Page" job, whose files every later job uses), the kit's page,
plugin-mode, multi and recording tests, the reed's own-page test, browser-vs-native
comparisons for both examples and several multis, the
opt-in SIMD browser build (matches native and the plain build bit for bit), and
the `sk::wa` parity check against Chromium. Plugin
builds run on every PR too: Windows, macOS (universal + AU) and Linux, each
with `<name>_plugin_check` and pluginval (auval on macOS), uploading a zip per
OS (`synthkit-basic-<os>`) for the owner to install. A `v*` tag makes a
GitHub release from those zips. The Windows job gets the WebView2 SDK from
NuGet. The plugin steps live in `tools/ci/` so synth repos run the same ones.
On Linux, pluginval can crash in its own event loop as it unloads a plugin;
`plugin.sh` recognises that crash by its backtrace and validates again, and any
other crash fails. A release waits for every test job, not just the plugins.
The plugin builds start as soon as the page is built, beside its browser tests. On macOS and Linux
they reuse JUCE's compiled files from the last build on `main` (ccache, `tools/ci/deps.sh ccache`);
Windows and releases always build from scratch. When GitHub has no macOS machine free, a job is given up
before it starts; `retry-unstarted.yml` starts those again (a run where a job
really failed is left alone).
A PR labelled `windows-only` skips the macOS and Linux jobs: run their checks here instead.
A "Template synth" job scaffolds a synth from `template/` and runs its native,
browser and Linux plugin checks.
