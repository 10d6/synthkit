# synthkit API

This page is everything you need to build a synth on synthkit. A synth should
not need to read synthkit's source; if it does, this page is missing something.
[examples/basic](examples/basic) uses most of it, and
[examples/reed](examples/reed) is a synth with its own page, messages and
Web Audio blocks.

Include `<synthkit/synth.h>`; everything is in namespace `sk` (DSP blocks in
`sk::dsp`, and Web Audio's nodes in `sk::wa`, §8a).

What a player sees and does on the kit's page (menus, tabs, editors, dialogs)
is in [`PAGE.md`](PAGE.md). This page covers what a synth declares and writes,
and how the kit behaves around it.

| | |
|---|---|
| Setting up | §1 the synth repo · §2 `synth.json` · §3 parameters |
| The engine | §4 voices and global processing · §4a events in musical time · §4b arpeggiator and step sequencer |
| Sounds | §5 patches and categories · §5a custom state · §5b multis · §5c sample packs |
| Modulation and time | §6 modulation · §6a shapes · §7 tempo and metronome |
| DSP | §8 building blocks and effects · §8a Web Audio blocks · §8b reverb · §8c EQ |
| The page | §9 layout · §9a a synth's own page · §9b messages |
| Checking and shipping | §10 testing · §10a diagnostics · §11 browser build · §12 plugins · §13 targets |

---

## 1. What a synth repo contains

Start one with the scaffold, in an empty folder or a freshly cloned empty repo:

```
git clone https://github.com/10d6/synthkit /tmp/synthkit
python3 /tmp/synthkit/tools/new-synth.py my-synth --name "Glass Rain" [--plugin-code Glra] [--id glass-rain]
```

It copies `template/` (a small working synth: one oscillator, a filter that
CC 74 moves, the kit's envelope, LFO, mod matrix and voice modes, with its
tempo saved in patches), fills in the identity, checks
the permanent codes (§2), and adds synthkit as a submodule pinned to the
commit it came from. The result builds, passes every check, and has CI ready
(below). Run it with `--help` for the options.

```
my-synth/
  synthkit/            git submodule, pinned to a commit
  synth.json           identity + feature flags
  src/Synth.cpp        params, voice, optional hooks
  ui/layout.json       which controls go where (§9)
  ui/custom.js         optional: custom widgets (§9)
  ui/style.css         optional: the synth's own styles, after the kit's (§9)
  ui/page.html,        optional: the synth's own page instead of the kit's
  ui/page.js, ui/page/ (§9a)
  presets/*.json       factory patches (embedded into the build); a
  presets/<cat>/*.json subfolder is a category (§5)
  multis/*.json        optional: factory multis (§5b)
  <file>               optional: a sample pack, named in CMakeLists.txt (§5c)
  tests/*.json         render scenarios run in CI
  CMakeLists.txt
  .github/workflows/ci.yml
  README.md, CLAUDE.md
```

```cmake
cmake_minimum_required(VERSION 3.22)
project(my-synth LANGUAGES C CXX)   # C (and OBJC/OBJCXX on macOS) for the plugin build
if(APPLE)
  enable_language(OBJC OBJCXX)
endif()
add_subdirectory(synthkit)
include(CTest)
synthkit_add_synth(mysynth SOURCES src/Synth.cpp)
```

`synthkit_add_synth` builds `mysynth_synth` (a library with the synth, its
`synth.json` and presets embedded), `mysynth_render` (the render/check tool,
§10) and a CTest test that runs every check. With the browser toolchain the
same call builds `<name>.html` instead (§11), and with `-DSYNTHKIT_PLUGIN=ON` it
also builds the plugins (§12).

Everything else (MIDI, voices, patches, mod matrix, UI binding, automation,
messages between page and engine, web build, plugin builds) comes from
synthkit. A synth that keeps the kit's page needs only `layout.json`; one with
a look of its own adds `ui/page.js` (§9a).

**CI** (the template's `ci.yml`) runs on every PR: native checks (§10), the
browser page in Chromium compared with the native render (the scenario in the
workflow's `SCENARIO`), a GitHub Pages preview linked on the PR, and plugin
builds for Windows, macOS and Linux with a zip per OS (§12). A `v*` tag
publishes a release. The steps are scripts in `synthkit/tools/ci/`, so they
move with the submodule.

**Updating synthkit** in a synth repo: `git -C synthkit fetch && git -C
synthkit checkout <commit>`, commit the new submodule pointer, and let CI
check the synth against it.

## 2. `synth.json`: identity

```json
{
  "id": "glass-rain",
  "name": "Glass Rain",
  "vendor": "10d6",
  "version": "0.1.0",
  "pluginCode": "Glra",
  "vendorCode": "Tend",
  "patchVersion": 1,
  "features": {
    "voices": 16,
    "voiceModes": ["poly", "mono", "legato"],
    "unison": true,
    "standardEnvelopes": 2,
    "ampEnv": true,
    "eventQueue": 256,
    "standardLfos": 2,
    "modSlots": 8,
    "shapes": 4
  }
}
```

- `id`, `pluginCode`, `vendorCode` are **permanent**. Hosts use them to find the
  plugin in saved projects. Changing them breaks every project that uses it.
  `id` uses letters, digits, `-` and `_`.
- `pluginCode` / `vendorCode`: exactly 4 ASCII characters. `vendorCode` needs
  at least one uppercase letter. `pluginCode` should be one uppercase letter
  followed by three lowercase (`Glra`), which GarageBand requires.
- `patchVersion`: bump when a change needs migration (§5).
- Text is UTF-8: names, keyswitch names, parameter choices and preset text can
  use any characters as they are (`"Martelé"`); a JSON escape
  (`"Martel\u00e9"`) means the same.
- `name`, `vendor` and `version` are what DAWs show. `version` should go up
  with each release you install.
- `bundleId` (optional, default `com.<vendor>.<id>`): the macOS bundle
  identifier. Also **permanent** once released.
- `categories` (optional): preset categories in the order the preset bar
  shows them, e.g. `["Piano", "Organ", "Strings"]`. When given, the render
  check fails on a factory preset whose category isn't one of them (catching
  typos). Categories are display names, not identifiers: renaming one only
  means moving or editing its presets. See *Categories* in §5.
- `keyswitches` (optional): keys that switch something (an articulation, a
  string) instead of playing, `{ "lo": 24, "hi": 35, "names": { "25": "G
  string", … } }` (MIDI notes, inclusive; `names` are optional labels for the
  page's keyboard). See *Keyswitches* in §4.
- `defaultZone` (optional): the keys a voice covers when it's added to a
  multi, `{ "key": [55, 103] }` (with `vel`, `keyFade`, `velFade` too, as a
  multi's zone). A preset's own `"zone"` comes first (§5, §5b).
- `links` (optional, needs `features.multi`): the controls a multi can link
  across its voices, one knob for all of them, `{ "params": ["lfo1.depth",
  "filter.cutoff", …], "default": ["lfo1.depth"] }` (parameter IDs, at most
  64; `default` is on the Linked bar when Link is first turned on). The list's
  order is the bar's, and each entry is a host parameter in the plugin, so
  add to the end and don't remove one once released. See *Linked controls*
  in §5b.

| Feature | Default | Meaning |
|---|---|---|
| `voices` | 8 | voice slots; **each unison layer uses one** (8 voices × unison 4 = 2 notes) |
| `voiceModes` | `["poly"]` | any of `poly`, `mono`, `legato`; more than one adds a `voiceMode` param |
| `unison` | false | adds `unison` (1–8), `unisonDetune`, `unisonSpread` |
| `standardEnvelopes` | 1 | ADSRs the kit runs per voice (`env1`, `env2`, …) |
| `ampEnv` | true | `env1` shapes every voice's output (see §4) |
| `eventQueue` | 256 | capacity for scheduled events (§4a) |
| `tempoInPatch` | false | the browser's tempo and time signature are saved in patches and restored with them (§7) |
| `standardLfos` | 0 | standard LFOs (§6) |
| `modSlots` | 0 | matrix routes; also adds `sk.pitch`, `sk.level` (§6) |
| `shapes` | 0 | drawn, tempo-locked curves (§6a) |
| `arp` | false | the kit's arpeggiator and step sequencer, with their note and phrase envelopes (§4b) |
| `fxBypass` | false | the synth's effects follow the A/B bypass (§8, *Effects*) though its layout has no `power` panels (a synth with its own page, say): the page shows *Bypass FX*. A layout with a `power` panel, or a multi, shows it anyway |
| `transpose`, `scale`, `interval`, `counter`, `echo` | true (`counter` and `echo` false in the template) | the kit's key settings (§4): `sk.transpose`; the patch's scales (§4c: `sk.scaleSlot`, `sk.scaleLock`, `sk.scaleDepth` and custom state `sk.scale`); `sk.interval`; `sk.counter`; `sk.echo…` (`sk.echoClimb` only with `interval`). `false` leaves those parameters out altogether: not in the host's list, patches or the page. Turning one on later is safe; turning one off once released isn't (patches and projects lose those settings) |
| `scale` as text | `"simple"` (what `true` means) | how much of §4c a player sees: `"none"` (as `false`: no scale of its own, though it still follows a multi's), `"simple"` (the *Scale* control, with its editor behind *Edit*) or `"full"` (the editor is always on the page too) |
| `sustainPedal` | true | `false`: an instrument without one (a bowed string, a wind). CC 64 holds no notes (§4) |
| `tuning` | true | `false`: never tuned by a scale, its own or a multi's (drums, sound effects) |
| `multi` | false (`true` in the template) | the synth can be played as a Multi: parts, each one patch of the synth, with zones that split, layer and velocity-layer them (§5b). On the page, each part is a voice with its own tab (PAGE.md §5) |

## 3. Parameters

Declared once, in code. The UI, patches, host automation, MIDI learn and the
mod matrix are all generated from this list.

```cpp
#include <synthkit/synth.h>
using namespace sk;

struct MySynth : Synth {
  Param cutoff, reso, wave, drive;

  void defineParams(ParamBuilder& b) override {
    cutoff = b.add("cutoff").name("Cutoff").range(20, 20000).log()
              .def(2000).unit("Hz").modulatable();
    reso   = b.add("reso").name("Resonance").range(0, 1).def(0.2).modulatable();
    wave   = b.add("wave").name("Wave").choices({"Saw", "Square", "Tri"});
    drive  = b.add("drive").name("Drive").range(0, 24).def(0).unit("dB")
              .smoothing(20);
  }
};
```

| Builder call | Meaning |
|---|---|
| `add(id)` | Stable string ID. **Never rename or reuse an ID.** Deleting one is fine. |
| `name(s)` | Display name; free to change. |
| `range(min, max)` | Real-world units. Call before `def`. |
| `log()` / `exp(k)` / *(default linear)* | Knob travel curve. `log` needs a positive range. |
| `def(v)` | Default, in real units. |
| `unit(s)` | Shown in UI and host. `Hz` and `s` auto-scale (`2.4 kHz`, `250 ms`). |
| `step(s)` / `integer()` | Quantise. |
| `choices({...})` | Enum parameter; value is the index. |
| `toggle()` | Boolean. |
| `modulatable()` | Appears as a mod matrix destination (§6). |
| `smoothing(ms)` | Default 10 ms for floats, 0 for choices/toggles/integers. |
| `group(s)` | Groups params in the host's list. |
| `hidden()` | Saved in patches, not shown to the host. |
| `cc(n)` / `cc(n, lo, hi)` | MIDI controller `n` (0–119) moves this parameter: 0…127 across the whole range, or across `lo`…`hi` (real units, spaced by knob travel). Call it again for more controllers. |

**MIDI controllers** declared with `cc()` work the same in the browser and in
a DAW: the engine moves the parameter at the CC's own sample, not at the
start of the host's audio block, so a mapped controller sounds the same at
any block size and can drive something fast like tremolo depth directly. The
page's control and the host's (its automation lane, a learned DAW controller)
follow. The synth still sees the CC in `processEvents`; there, `ctx.get` still
reads the block-start value, because the move hasn't happened yet. A mapping
that depends on something else (CC 7 moves one setting or another) goes in
`processEvents` with `ctx.setParam(p, value)` (§4a), which moves the
parameter from the start of the block, with the page and host following. In
the browser, a control MIDI-learned on the page (PAGE.md §1) takes its CC instead.

```cpp
swell = b.add("swell").range(0, 100).unit("%").cc(11).cc(4);   // expression or foot pedal
level = b.add("level").range(0, 150).def(100).unit("%").cc(7, 0, 100);
```

Mistakes (duplicate IDs, reserved IDs, `log()` on a range through zero) are
reported when the synth is created (`sk::fail`), so they show up in the first
test run. `b.count()` is how many parameters have been added so far (the
next one's index) and `b.idAt(i)` the ID of the `i`th, for code that builds
parameters in loops or checks what's already there.

**Repeated parameters.** For sets like per-key or per-step controls:

```cpp
ParamArray detune;
detune = b.addArray("detune", 12).name("Detune {note}").range(-50, 50)
          .def(0).unit("ct").modulatable();     // detune.0 … detune.11
// later: ctx.get(synth.detune[pitchClass])
```

`{i}` (0-based index) and `{note}` (C, C#, …) in names are filled in per
element.

**Kit-provided parameters**, added after the synth's own, according to
`features`:

| ID | When | Range | Default |
|---|---|---|---|
| `master` | always | −60…+6 dB | 0 |
| `voiceMode` | more than one voice mode | choices: the `voiceModes` in the order listed (`["poly", "mono", "legato"]` → 0 Poly, 1 Mono, 2 Legato) | 0 |
| `glide` | a mono or legato mode exists | 0…5 s | 0 |
| `bendRange` | always | 0…24 st, integer | 2 |
| `unison` | `unison: true` | 1…8, integer | 1 |
| `unisonDetune` | `unison: true` | 0…100 ct | 12 |
| `unisonSpread` | `unison: true` | 0…1 | 0.5 |
| `sk.a4` | always | 400…480 Hz; a mod destination (§6) | 440 |
| `sk.pan` | always | −1…1: a balance after `master` (§4); a mod destination (§6) | 0 |
| `sk.transpose` | `transpose` (default on) | −48…+48 st, integer: moves every key (below) | 0 |
| `sk.scaleSlot` | `scale` (default on) | choices A, B, C, D: which of the patch's scales plays (§4c); an empty one is piano tuning, or the multi's scale | 0 (A) |
| `sk.scaleLock` | `scale` | toggle: a key outside the patch's scale plays the nearest note in it | 1 |
| `sk.scaleDepth` | `scale` | 0…100 %: from piano tuning to the scale's, read as each note starts (piano layout only) | 100 |
| `sk.echo` | `echo` (default on) | choices: Off, 1/32, 1/16T, 1/16, 1/8T, 1/16., 1/8, 1/4T, 1/8., 1/4, 1/2T, 1/4., 1/2, 1/2., 1 bar, 2 bars: the keys again this long after (below) | 0 (Off) |
| `sk.echoRepeats` | `echo` | 1…8, integer: how many echoes | 1 |
| `sk.echoDecay` | `echo` | −24…0 dB: each one this much quieter than the one before | −6 |
| `sk.echoDry` | `echo` | toggle: the key plays at once too | off |
| `sk.echoClimb` | `echo` and `interval` | toggle: each echo `sk.interval` steps further than the one before | off |
| `sk.interval` | `interval` (default on) | −14…+14 steps, integer: moves every key that many steps along the scale being played (§4c), else semitones (below) | 0 |
| `sk.counter` | `counter` (default on) | choices: Off, Above, Below, Melody: plays a counter-voice to the keys, above or below them, or a melody over them as a bass, in place of `sk.interval` (below) | 0 (Off) |
| `envN.attack` | per standard envelope | 0.0005…10 s | 0.005 (amp env), 0.01 |
| `envN.decay` | | 0.001…20 s | 0.3 (amp env), 0.5 |
| `envN.sustain` | | 0…1 | 0.8 (amp env), 0.3 |
| `envN.release` | | 0.002…20 s | 0.25 (amp env), 0.4 |
| `envN.velocity` | | 0…1: how much velocity scales the envelope | 0.5 (amp env), 0 |
| `envN.relVel` | | −1…1: how much key-up velocity changes the release time (below) | 0 |
| `sk.halfPedal` | always | toggle: a continuous sustain pedal half down lets notes fade (§4) | on |

"Amp env" is `env1` when `ampEnv` is on; other envelopes get the second
default.

The modulation parameters (`sk.pitch`, `sk.level`, `sk.ageSpan`, `lfoN.*`,
`shapeN.*`) are listed in §6 and §6a. Choice parameters are stored as 0-based
indices (in patches, `ctx.choice`, scenarios' `params`), so the choice lists
in this page are given in index order.

Those IDs, and any ID starting with `sk.`, `env<n>.`, `lfo<n>.` or
`shape<n>.`, are reserved, and so is `arp.` when `features.arp` is on (§4b). Otherwise `.` is fine for grouping (`osc2.level`).

**Using kit parameters.** A synth can give a kit parameter its own default,
and read any kit parameter like its own:

```cpp
void defineParams(ParamBuilder& b) override {
  // …
  b.kitDefault("env1.attack", 0.08);   // this synth's Init starts here
  b.kitDefault("env1.velocity", 0);
}
Param envDecay;
void prepare(const PrepareInfo& info) override {
  envDecay = info.param("env1.decay");  // any ID, kit or own; then ctx.get(envDecay)
}
```

`kitDefault` matters because patches only store values that differ from the
defaults: a synth that wants a different starting point must change the
default, not just its Init preset. Unknown IDs are reported (`sk::fail`).

**Parameter or custom setting?** If the host should automate it, or the mod
matrix should reach it, make it a parameter. If it's bulk data (a 128-key
table, a step sequence, a sample map) or structure rather than a value, use
custom state (§5a).

## 4. Engine: voices and global processing

```cpp
struct MySynth;

struct MyVoice : Voice {
  explicit MyVoice(MySynth& s) : synth(s) {}
  MySynth& synth;
  dsp::Osc osc;
  dsp::Svf filter;

  void prepare(const PrepareInfo& info) override;        // sampleRate, maxBlock
  void start(const NoteOn& n, const StartInfo& s) override;
  void release() override;                                // optional: key up (after sustain)
  void render(VoiceContext& ctx, Buffer& out) override;   // ADD into out
  bool active() const override;                           // optional: false = finished
};

struct MySynth : Synth {
  void defineParams(ParamBuilder&) override;
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<MyVoice>(*this); }

  // all optional
  void defineCustom(CustomBuilder&) override;                // §5a
  void defineModSources(ModSourceBuilder&) override;         // §6
  void defineMessages(MessageBuilder&) override;             // §9b, §10a
  void prepare(const PrepareInfo&) override;
  void processEvents(EventContext&) override;                // §4a
  void processGlobal(GlobalContext&, Buffer& io) override;   // effects after the voices
  double tune(const NoteContext&) override;                  // this synth's own tuning, in semitones (§4c)
  int allocateVoice(const NoteOn&, VoicePool&) override;     // voice allocation
  void migratePatch(int fromVersion, PatchData&) override;   // §5
};

SK_SYNTH(MySynth)   // once, in one .cpp
```

**Starting a voice.** `NoteOn` has `note`, `vel` (0…1) and `channel`.
`StartInfo` says how the voice is being started:

- `s.legato`: a legato transition. The kit isn't retriggering envelopes, and
  the voice shouldn't reset anything either.
- `s.sounding`: the voice was still making sound (a mono retrigger, or a stolen
  voice). Don't reset oscillator phases or filter state, or it will click.
- `s.arp`: the kit's arpeggiator played this note (§4b).

Inside `start`, `rng()` gives the voice's random stream. It's reseeded per
note, deterministically, so renders repeat exactly.

**Rendering.** `render` is called once per control block of **at most 32
samples** (`kControlBlock`), and ADDS into `out` (`out.left[i]`,
`out.right[i]`, or `out.add(i, mono)`).

```cpp
void MyVoice::render(VoiceContext& ctx, Buffer& out) {
  float fc = ctx.get(synth.cutoff);    // smoothed, plus this voice's modulation
  osc.setFreq(ctx.pitchHz());          // tuning + bend + glide + unison detune
  filter.set(fc, ctx.get(synth.reso));
  for (int i = 0; i < out.frames; ++i) out.add(i, filter.process(osc.next()));
}
```

| `VoiceContext` | |
|---|---|
| `get(p)`, `choice(p)`, `on(p)` | parameter value (float, choice index, toggle), including this voice's modulation |
| `ramp(p)` | `.at(i)` gives a per-sample ramp across this block, for zipper-free gain |
| `pitchHz()`, `pitch()` | current pitch in Hz / as a fractional MIDI note |
| `key()`, `velocity()`, `channel()` | the note that started the voice |
| `releaseVelocity()` | the key-up velocity, 0…1, once the key is up (0 while it's down) |
| `pedal()` | the sustain pedal's depth, 0…1, after the half-pedal mapping below |
| `sostenuto()` | the sostenuto pedal (CC 66) is down |
| `released()`, `legato()` | key is up; last start was legato |
| `arpNote()`, `arpEnv()` | the arpeggiator played this note; its note envelope (block start, 0 for other notes) (§4b) |
| `env(n)`, `envSamples(n)` | standard envelope n (1-based): block-start value / per-sample array |
| `unisonIndex()`, `unisonCount()` | this voice's unison layer |
| `rng()` | per-voice random stream (same as `rng()` in `start`) |
| `lfo(n)`, `shape(n)`, `source(s)`, `setSource(s, v)` | modulation sources (§6) |
| `modwheel()`, `aftertouch()`, `bend()`, `cc(n)` | controller state (aftertouch = max of channel and poly). An automation curve can stand in for the mod wheel (also as `cc(1)`) or the bend, for the notes it moves (§4b) |
| `bendOffset()` | how far such a curve has `bend()` from the player's wheel, in the same units; 0 without one (§4b) |
| `noteAge()` | beats since the note started |
| `transport()`, `sampleRate()`, `frames()` | |

Randomness that runs every block should step on the voice's own sample count,
not once per `render` call, so the result doesn't depend on the host's block
size (the kit checks this, §10).

**What the kit does for every voice:**

- **Amplitude.** With `ampEnv` on, the kit multiplies the voice's output by
  `env1` (scaled by velocity per `env1.velocity`). The voice doesn't apply it.
- **Freeing.** A voice is freed when `env1` finishes (with `ampEnv`), when
  `active()` returns false, or when it's released and has been silent for
  50 ms.
- **Allocation and stealing.** When `voices` slots are busy, the kit steals the
  oldest released voice, otherwise the quietest held one, and fades it out over
  12 ms (stolen voices get spare slots for the fade, so the new note starts
  immediately).
- **Voice modes.** Mono and legato use last-note priority. Releasing a key
  returns to the previous held note. Mono retriggers envelopes. Legato
  retriggers only when no other key was held. `glide` applies in mono and
  legato, at a constant time per glide.
- **A key pressed again while held.** A real key can't go down twice without
  coming up, so in Poly a note-on for a key that came in (`MidiEvent::input`:
  from the host, the page or a MIDI keyboard) whose voice is still held (same
  note and channel, not held by a pedal) means its note-off never
  arrived (lost by the keyboard, the OS or the browser) or the same press
  came twice (a keyboard the browser sees as two MIDI inputs). Within 30 ms
  it's the same press: ignored, and either note-off ends the note. Later, the
  earlier voice is released first, so pressing a stuck key again clears it.
  Other channels, keys held by the sustain or sostenuto pedal, the
  arpeggiator's and sequencer's notes (which may overlap, §4b) and a synth's
  own notes (`ctx.schedule`, a new event through `ctx.out`) still stack.
  Mono and legato already restrike their one voice. Both cases are counted
  and logged for diagnostics (§10a).
- **Two keys on one note.** A scale that locks its keys (§4c), or two zones of
  a multi, can bring two keys to the same note. The synth sees one note: the
  second key sends its note-off, then its note-on, at the same sample, and
  the note ends with the last of the keys let go. So in `ctx.in()` a second
  note-on with no note-off before it is always one key pressed again (above),
  never two keys. The reverse doesn't hold: a multi (§5b) deals with a key
  pressed again before its parts see it, sending the lost note-off just before
  the new note-on, which looks the same as two keys. With
  `features.multi` on, the page and the plugins play every sound through a
  multi, a single one too, so there a synth can't tell the two apart; the
  diagnostics report can (`engine.router`, §10a). (Per channel: the same note
  on two channels is two notes.)
- **Unison** voices are spread across `±unisonDetune` cents and panned across
  `unisonSpread`, each at 1/√n gain.
- **Release velocity.** A note-off's velocity is how quickly the key came
  up. Keyboards that don't measure it send 64, and a note-on with velocity 0
  (or a note-off with 0) counts as 64 too. With `envN.relVel` above 0, a
  quick key-up shortens that envelope's release (to ¼ at +1 and full
  velocity) and a gentle one lengthens it (up to 4×); below 0 turns that
  round; key-up velocity 64 never changes anything. A voice reads it with
  `ctx.releaseVelocity()`, and the matrix as `release.vel` (§6).
- **Half pedal.** With `sk.halfPedal` on (the default), CC64 is read as a
  pedal depth: below 10% the pedal is up, above 85% it's down, and in
  between keys you let go fade with the kit envelopes' release stretched by
  1 ÷ (1 − depth)² (about 4× half way), following the pedal as it moves, like
  a piano's dampers touching the strings. Easing a fully-down pedal back to
  half way lets the notes it held start fading; lifting it lets them finish
  at the normal release. On/off pedals (0 or 127) are simply up or down.
  With `sk.halfPedal` off, the pedal is down from half way. A synth without
  the amp envelope reads `ctx.pedal()` and `ctx.released()` to do the same
  in its own release.
- **An instrument without a sustain pedal** says so in `synth.json`:
  `"features": { "sustainPedal": false }`. CC64 then holds no notes, neither
  the voices' (`ctx.pedal()` stays 0) nor those of a multi's *Highest* and
  *Lowest* zones (§5b). It still holds the arpeggiator's and sequencer's keys
  (§4b), and still arrives as an event, `ctx.cc(64)` and `cc.64`, for a synth
  that has another use for it. The sostenuto pedal isn't affected.
- **Sostenuto pedal.** CC66, down from half way (it has no depth). Pressing it
  catches the notes sounding at that moment (keys down, or already held by
  the sustain pedal) and holds them when their keys come up; notes played
  after it goes down are not held. Lifting it lets the caught notes go, or
  hands them to the sustain pedal if that is down. It works alongside the
  sustain pedal, in Poly, Mono and Legato, and the arpeggiator's and
  sequencer's own notes ignore it. Held notes stay `released() == false`, as
  with sustain. *All notes off* (CC123) and *Stop all sound* lift it; a
  synth reads `ctx.sostenuto()`, or CC 66 as the matrix source `cc.66`.
- **MIDI.** Velocity 0 counts as note-off. CC64 is sustain and CC66 sostenuto (above). CC120 cuts all
  voices. CC123 releases all notes. The kit's own *Stop all sound* and all
  notes off reach `processEvents` as CC120 and CC123 too, so a synth keeping
  its own note state (a coupler, a held phrase) can let go. Pitch bend is smoothed over ~4 ms. Every
  CC's last value is readable with `cc(n)`.
- **Keys in.** `sk.transpose` and the scale (§4c) act on keys and their note-offs and
  poly pressure as they arrive, before `processEvents` and the arpeggiator, as
  if the keyboard itself were transposed: the synth, the arp and the sequencer
  only ever see the note a key now plays. A key is transposed first, then moved
  to the nearest note of the scale if its keys are locked to it (ties go down:
  in C major, C♯ plays C and F♯ plays F; `sk::scaleSnap()` computes it). Each key remembers the note it
  started, so its note-off finds that note whatever the settings are by then. A key
  struck again before it's let go (as a sequencer can), each press with its
  own note-off, sends every note-off to its note too.
  When two keys land on one note the second retriggers it and it stops with the
  last of them released, so the synth sees a single note. At their defaults
  nothing changes. A synth that wants the keys as played turns these off in `synth.json`
  (`"transpose": false`, `"scale": false`, §2), and then they don't exist.
  The same goes for the interval, counter and echo below: each is a feature,
  on by default, and a synth that has no use for one leaves it out.
- **Interval.** `sk.interval` then moves the note that many **steps along a
  scale**: the one being played (§4c: the patch's own, else a Multi's), else
  every key, where a step is a semitone. So in C major 2 steps is a third,
  major from C (E) and minor from D (F); 7 is an octave, −2 a third below. A
  key outside the scale goes as far as the scale note nearest it (ties down),
  so it stays as far outside: C♯ in C major goes up 4, like C, to F.
  `sk::scaleStep(key, steps, scale, root)` computes it, for a page to name the
  interval. Like transpose, it acts on keys as they arrive, and a key's
  note-off finds the note it started. At 0 nothing changes.
- **Counter.** With `sk.counter` on (Above, Below or Melody), each key plays a
  counter-voice instead: a second line chosen note by note against the keys.
  It counts in the same scale as `sk.interval` and replaces the interval, which it ignores. Against
  each key, after its transpose and scale, it plays a consonance on its side:
  a 3rd, 5th, 6th, octave or 10th, never further than a 10th, and in the
  scale. Its rules are about semitones, so it's off in a scale with a note
  more than 25 cents from the piano's (`Scale::nearPiano()`), which plays
  without it. It never moves in parallel 5ths or octaves. Among the rest it weighs
  its motion (against the keys, holding, or with them), its own steps and
  leaps (stepping back after a leap; no tritone or 7th leaps, and rarely an
  octave), runs of parallel 3rds or 6ths, and, in a scale of seven notes, the
  key's degrees:
  - **Below** plays as a bass: the tonic under the tonic (so phrases close
    on I, approached from V under the 2nd or 7th degree), I, IV or V on
    strong beats, not the degree whose chord is diminished, and the tonic
    to start. A bass's leaps of a 4th or 5th need no stepping back.
  - **Above** plays as a voice over the tune, mostly in 3rds and 6ths, and
    takes the tonic over the tonic.
  - **Melody** turns it round: the keys are a bass and it plays a tune over
    them, above like Above but weighed as a tune: more 5ths and octaves
    over the bass, holding while the bass moves, runs of steps the same way
    to a high point, rarely back to the note before last, and the tonic over
    a bass that goes from the 5th to the tonic. It aims about a 5th over
    what it hears, so give the voice `sk.transpose` +12 to put it where a
    melody sits over a bass (Bach's soprano is about a 12th over his bass).
    It plays one note per key, so a repeated bass note gets the tune's note
    again.

  A strong beat is a key within a 32nd note of the bar's downbeat, or of
  its middle in an even meter, on the host's clock or the page's (§7). The
  weights were tuned against Bach's four-part chorales: Below against his
  bass under each tune, Above against his soprano over the alto, Melody
  against his soprano over his bass, with guardrails on the shape of a tune.
  (Tuned on half of them and checked on the other half, Below ends a phrase
  where Bach does 59% of the time, and closes on the tonic 91%. Melody closes
  on the tonic 72% (Bach 79%), goes back to the note before last on 8% of its
  moves (Bach 12%) and moves in runs as often as he does.) The research, and
  the Python it must match note for note, is in 10d6/instrument-research
  (`docs/accompaniment/`). It remembers the last key, its own last two notes
  and its last move, so it follows one line best: every key of
  a chord counts as the next note. It can't see ahead, so it chooses one note
  at a time. The same keys from the same start always give the same line,
  and *All notes off* (CC123), CC120 and *Stop all sound* start a new one. In
  a multi, layer it over another voice (§5b) to hear both lines; with
  `sk.echo` it answers the keys later.
  `sk::counterStep(note, mode, scale, root, state, strong)` computes it
  (`sk::CounterMode::Above`, `Below` or `Melody`, numbered as the choices; the
  older form takes a side, +1 Above or −1 Below). The basic example's *Melody
  over bass* multi plays it: a bass on the keys, a pluck an octave up playing
  the melody.
  Like the interval, a key's note-off finds the note it started. Off,
  nothing changes.
- **Echo.** With `sk.echo` set to a time, the patch plays each key again that
  long after, `sk.echoRepeats` times, as if the key had been pressed again
  then: each echo is a note of its own, as long as the key was held, and
  reaches `processEvents`, the arpeggiator and the voices like a key (it's
  `input`, at the key's velocity). The times are note lengths at the tempo
  (the host's, or the page's clock: §7), and a bar follows the time
  signature. Without `sk.echoDry` only the echoes play, so in a multi a voice
  layered over another (§5b) with an echo and an `sk.interval` echoes it at
  that interval. With it the key plays at once too. Each echo is
  `sk.echoDecay` dB quieter than the note before it, on `MidiEvent::gain`
  (§5b: the level, not the timbre); the first note that sounds is at the
  key's level. `sk.echoClimb` moves each echo `sk.interval` steps further than
  the one before, along the same scale (with an interval of 2 in C major, C
  echoes E, G, B: §4 *Interval*). Echo comes after the transpose, scale and
  interval: an echo plays the note its key did, worked out when the key went
  down, and the key's note-off ends each one as long after as it started, so
  changing the settings or turning echo off while a key is held still ends its
  echoes. A note that starts where one is still sounding (the same note
  echoed while the key is still held, say) lets that one go first, so every
  note ends. *All notes off* (CC123), CC120, *Stop all sound* and a part
  leaving a multi drop the echoes still to come. Echo of the arpeggiator's
  notes isn't this: the arpeggiator plays the echoes as keys. Off, nothing
  changes.
- **Keyswitches.** Keys in `synth.json`'s `keyswitches` range (§2) arrive
  marked `MidiEvent::keyswitch`, with their note-offs and poly pressure. They
  skip `sk.transpose` and the scale (they're the keys as played, at piano pitch), the
  arpeggiator and the sequencer never take them as notes, and in a multi they
  skip the zones (§5b). The mark is set once, where the key comes in, so a
  key that a transpose or a zone moves *into* the range is an ordinary note:
  check `e.keyswitch`, not the note number. What a switch does is the synth's:
  `processEvents` usually acts on it (`ctx.setParam`, §4a) and drops it; one
  passed on with `ctx.out(e)` reaches the voices as a note, as any key does.
  ```cpp
  for (auto& e : ctx.in()) {
    if (e.keyswitch) { if (e.isNoteOn()) ctx.setParam(articulation, e.note - 29); continue; }
    ctx.out(e);
  }
  ```
- **Output.** `master` gain, then `sk.pan` (a balance: −1 is the left side
  only, centre leaves both sides as they are, and a side turns down by
  cos(|pan|·90°)), then a safety limiter (−0.3 dBFS ceiling). NaN or
  infinite samples are replaced with silence. Denormals are flushed.

**Tuning.** A4 is `sk.a4`; how high each key is comes from the scale being
played (§4c), and a synth's own tuning goes on top in `tune()`. Take
frequencies from `ctx.pitchHz()` (or `StartInfo::pitch` as a voice starts, and
`MidiEvent::pitch` in the event stage), never from the note number.

**Global processing.** `processGlobal(GlobalContext& ctx, Buffer& io)` runs once
per control block after the voices are mixed, and edits `io` in place (reverb,
delay, chorus…). `GlobalContext` has `get/choice/on/ramp`, `modwheel()`,
`cc(n)`, `activeVoices()`, `lfo(n)`, `shape(n)`, `setSource(src, v)` (§6),
`events()` (what the voices were just given, §4a),
`post(message, {values})` (§9b), `bus()` and `send()` (a multi's shared
effects bus, §5b), `scalePitch(key)` and `retuned()` (the scale being played,
§4c), `fxBypassed()` (the A/B bypass, §8),
`diag(finding, note, value, channel)` (§10a), `transport()`, `sampleRate()`,
`frames()`.

**Escape hatches.** The kit's defaults are meant to be overridden when a synth
needs something unusual:

- `processEvents` (§4a) → reshape, swallow or generate MIDI before voices.
- `allocateVoice(n, pool)` → return the slot index for a new note (or −1 to
  drop it). `VoicePool` has `size()`, `limit()`, `activeCount()`,
  `state(i)`, `note(i)`, `age(i)`, `level(i)`, `findFree()`, `fadeOut(i)` and
  `defaultAllocate(n)` (the policy above). Example: a fixed voice per key,
  like a piano emulation.
  - `state(i)` is a `VoicePool::State`: `Free`, `Held` (key or pedal down),
    `Released` (let go, still sounding) or `Fading` (being stolen).
  - Returning a slot that's in use restarts that voice with the new note:
    its `start` gets `StartInfo::sounding` set (and no glide, since this is
    Poly), so the voice decides how to move from what it was playing. A
    `Fading` slot is cut off first.
  - It's called for every note (and unison layer) in Poly, and in Mono and
    Legato only when no voice is sounding; otherwise the sounding voice moves
    to the new note.
  - It gets no parameter access. A policy that depends on a parameter reads it
    in `processEvents` (§4a), which runs first in the same block, and keeps it
    in the synth.
- `processGlobal` → anything that happens after the voices are mixed (a
  reservoir that playing drains, a whole-instrument effect chain).
- Messages (§9b) → input from the page that isn't a parameter (a held treadle,
  a "new reeds" button), and news back to it.
- A synth's own page (§9a) → when the kit's panels aren't the instrument.

If an escape hatch is used in a second synth for the same reason, that's the
signal to turn it into a kit feature.

## 4a. Event processing in musical time

An optional stage that sits between incoming MIDI and the voices. It sees
every event with its position in beats, and can pass it on, change it, drop it,
or schedule new events in the future, sample-accurately and locked to tempo.
The default passes everything through.

```cpp
void processEvents(EventContext& ctx) override {
  for (auto& e : ctx.in()) {
    ctx.out(e);                                            // play the key itself
    if (e.isNoteOn()) {
      Beats next = ctx.quantize(e.beat, Division::Eighth); // next 1/8 on the grid
      ctx.schedule(next + 0.5, NoteOn{e.note + 7, e.vel * 0.6f}, /*tag*/ e.note);
      ctx.schedule(next + 0.75, NoteOff{e.note + 7}, e.note);
    }
    if (e.isNoteOff()) ctx.cancel(e.note);                  // key up: drop the rest
  }
}
```

| Call | Meaning |
|---|---|
| `ctx.in()` | this block's incoming events, each with `.beat` and `.sample` |
| `ctx.out(e)` | send to the voice stage at `e.sample` (new events without one go at the block start; use `schedule(e.beat, …)` to place them exactly) |
| `ctx.schedule(beat, e, tag)` | send at a position in beats. Returns false if the queue is full. |
| `ctx.cancel(tag)` | drop pending events with that tag. Pending note-offs fire immediately, so nothing sticks. |
| `ctx.quantize(beat, div)` | next grid point at or after `beat`; `div` is a `Division`, including `Division::Bar` |
| `ctx.now()`, `ctx.blockEnd()` | beat range of this block |
| `ctx.seconds(s)` | a duration in seconds, as beats at the current tempo |
| `ctx.rng(e, perKey)` | a `dsp::Rng` (by value) for this event; `perKey = true` gives the same stream for that key every time |
| `ctx.get(p)`, `ctx.choice(p)`, `ctx.on(p)` | parameter values (global modulation, §6) |
| `ctx.transport()`, `ctx.sampleRate()`, `ctx.pending()` | |
| `ctx.trigger(n)` | restart shape n now (§6a) |
| `ctx.setSource(src, v)` | set a custom mod source's global value (§6) |
| `ctx.setParam(p, value)` | move a parameter: in effect from the start of this block (unlike a `cc()` mapping, which moves at the CC's own sample, §3); the page and the host follow |
| `ctx.messages()`, `ctx.post(m, {values})` | messages from the page since the last block, and sending one back (§9b) |
| `ctx.bus()` | a multi's shared effects bus, as this part sees it (§5b) |
| `ctx.scalePitch(key)`, `ctx.retuned()` | the scale being played (§4c) |
| `ctx.diag(finding, note, value, channel)` | logs a finding of the synth's own into its diagnostics report (§10a) |

Events are `MidiEvent`s (`type`, `note`, `vel`, `gain` and `moved` (§5b), `cc`, `value`, `channel`,
`sample`, `beat`, `tag`, `arp` and `arpLane` (§4b), `input`, `keyswitch` (§4), plus `isNoteOn()`, `isNoteOff()`, `isCC(n)`). Build
them with `NoteOn{note, vel, ch}`, `NoteOff{note, ch}`, `CC{number, value, ch}`.
`input` is true for an event that came in from outside (the host, the page, a
MIDI keyboard): `ctx.in()`'s events have it, and `ctx.out(e)` keeps it; events
a synth builds or schedules don't. The voice stage treats only these as keys
(a key pressed again while held, §4).

- **Beats are quarter notes**, like a host's PPQ position.
- **The clock always runs.** When the host is stopped, the kit keeps counting
  beats at the current tempo, so tempo-locked behaviour works while you're just
  playing the keyboard.
- Scheduled notes go through the normal voice stage: tuning, voice allocation
  and modulation all apply. Note-offs match the oldest held note with the same
  number and channel. Use a different channel for generated notes if they
  must not collide with played keys.
- Pending events live in a fixed-size queue (`features.eventQueue`). If it
  fills, new events are dropped, except note-offs, which replace a pending
  non-note-off. Drops are counted, and the checks fail on any.
- **Transport jumps.** When the host's position jumps (looping, scrubbing,
  starting playback somewhere new), the kit calls
  `void onTransportJump(EventContext& ctx) override` before the block's
  `processEvents`. By default it drops pending events and fires pending
  note-offs; an override that keeps its own schedule (a phrase in progress)
  should move it to `ctx.now()` and then call `Synth::onTransportJump(ctx)`.
- MIDI output to the host is not planned (Live 11 handles MIDI out from
  instruments poorly).

### A synth that sounds in `processGlobal`

A physical model whose strings share a bridge can't be one voice per note: it
keeps silent voices as key trackers and plays in `processGlobal`. It takes its
notes from **`ctx.events()`** there: the events the voices were just given, in
order, starting at this block's first sample.

```cpp
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  for (auto& e : ctx.events()) {
    if (e.isNoteOn()) strings.pluck(e.note, e.vel, e.gain);
    else if (e.isNoteOff()) strings.damp(e.note);
    else if (e.isCC(123)) strings.dampAll();
  }
  strings.render(io);
}
```

- It comes **after** `processEvents` and the arpeggiator and sequencer (§4b),
  so it has their notes (`e.arp`, `e.arpLane`), scheduled ones and played ones.
  `processEvents` sees only the keys: a synth that plays from there holds the
  chord while the arpeggiator runs through it unheard. What `processEvents`
  keeps to itself isn't here, and in Arp mode neither are the held keys.
- Blocks are cut at events, so an event is heard at exactly its own sample.
  Each is in one block only. `e.sample` counts from the start of the audio
  block, not this one: don't use it as an offset into `io`. `e.beat` is the
  event's position in beats.
- **Notes of the same pitch can overlap.** With `arp.gate` over 100 %, or two
  sequencer lanes on one pitch, a note starts before the last one's note-off.
  Count the `e.arp` note-ons of each pitch and let it go when as many
  note-offs have come, or the late note-off cuts the new note short.
- Controllers are here too, so all notes off and stop all sound (CC 123, 120)
  come in order with the notes. The voice stage's own handling isn't applied:
  a doubled key press (§4) is still two note-ons, a note-off comes as the key
  goes up even while a pedal holds the voice, and the arpeggiator's note and
  phrase envelopes shape only voices.

### Real-time rules (checked by the render tool)

In `start`, `release`, `render`, `processGlobal`, `processEvents`, `tune` and
`allocateVoice`: no memory allocation, no locks, no file or console I/O, no
exceptions. (Synth code never uses exceptions at all, because the browser
build doesn't have them: §11.) Allocate in `prepare`. Use `dsp::Rng` for randomness (seedable,
allocation-free). The render tool counts every allocation made while the
engine is processing audio, and fails on any.

The setup calls of the Web Audio blocks allocate, so they belong in
`prepare` too: `wa::Convolver::setImpulse`, `wa::PeriodicWave::build`,
`wa::WaveShaper::setCurve`, `wa::Delay::prepare` and `wa::Param::reserve`
(§8a). Messages (`ctx.messages()`, `ctx.post`) never allocate.

## 4b. The arpeggiator and step sequencer

`"arp": true` in `synth.json`'s features adds the kit's arpeggiator and step
sequencer, two ways of playing notes from the keys you hold. `arp.on` picks
one: **Off** (the default, so a synth can offer them without changing any of
its sounds), **Arp** or **Sequencer**. They share a step clock (rate, swing,
gate), drawn patterns, the generator, Evolve and the two envelopes; what
differs is what they do with the keys:

- **Arp** plays the held keys one after another (the keys themselves don't
  sound). Its pattern rows are chord tones.
- **Sequencer** lets each key sound as usual and gives it its own copy of a
  pattern of notes at intervals from that key (§ Sequencer, below).

```
MIDI in → synth's processEvents (§4a) → arpeggiator / sequencer → voices
```

It runs **after** the synth's `processEvents`, so a synth can reshape the keys
first (couplers, splits, its own generated notes) and the arpeggiator or
sequencer plays the result. The arpeggiator keeps the note-ons and note-offs
it receives and plays its own notes instead; the sequencer passes them on (the
keys sound) and adds its own. Everything else (controllers, bend, the synth's
messages) passes through. Their notes go through the normal voice stage:
tuning, voice allocation, unison and modulation all apply, and the
arpeggiator's notes follow the voice mode too: in Mono or Legato, a gate over
100% makes overlapping notes, so Legato glides between steps. (The
sequencer's notes get voices of their own: below.)

A synth that makes its sound in `processGlobal` must take its notes from
`ctx.events()` there (§4a), not from `processEvents`, or it won't hear the
arpeggiator or sequencer at all.

**Parameters** (choices in index order):

| Param | Values | Default |
|---|---|---|
| `arp.on` | 0 Off, 1 Arp, 2 Sequencer | Off |
| `arp.mode` | 0 Up, 1 Down, 2 Up/Down, 3 Down/Up, 4 As Played, 5 Random (never the same note twice in a row), 6 Chord (every held note, each step), 7 **Pattern** (a drawn pattern, below) | Up |
| `arp.pattern` | 1–8: which drawn pattern plays, in the arpeggiator's Pattern mode or the sequencer (each has its own bank), so pattern changes can be automated or modulated | 1 |
| `arp.evolve` | 0–100 %: the arpeggiator's Pattern mode and the sequencer vary the pattern as it repeats (below) | 0 |
| `arp.octaves` | 1–4: the held notes repeat this many octaves up (Chord moves the whole chord up an octave each step; Pattern ignores it, since its rows reach any octave) | 1 |
| `arp.rate` | 0 1/1, 1 1/2, 2 1/4., 3 1/4, 4 1/4T, 5 1/8., 6 1/8, 7 1/8T, 8 1/16., 9 1/16, 10 1/16T, 11 1/32 | 1/16 |
| `arp.gate` | 5–200 %: each note's length, as a share of a step | 50 % |
| `arp.swing` | 0–100 %: delays every other step; 100 % is a third of a step late (a triplet feel) | 0 |
| `arp.latch` | toggle: the chord keeps playing after the keys are up; the next key pressed with none held starts a new chord | off |
| `arp.sync` | 0 **Grid** (steps fall on the song's grid: a key waits for the next step, or plays at once if it's no more than 40 ms late for one), 1 **Key** (steps count from the first key of a phrase) | Grid |
| `arp.velMode`, `arp.velFixed` | 0 Played (each note's own velocity), 1 Fixed (`arp.velFixed`, 1–127) | Played, 100 |
| `arp.envMode` | the note envelope: 0 **Off**, 1 **Multiply**, 2 **Replace**, 3 **Crossfade** (below) | Multiply |
| `arp.xfade` | 1–100 %: Crossfade's fade time, as a share of a step | 30 % |
| `arp.attack`, `arp.decay`, `arp.sustain`, `arp.release` | the note envelope (same ranges as `envN.*`) | 2 ms, 0.3 s, 1, 50 ms |
| `arp.phraseAttack`, `…Decay`, `…Sustain`, `…Release` | the phrase envelope | 2 ms, 0.5 s, 1, 50 ms |
| `arp.rows` | Sequencer: 0 **Semitones**, 1 **Scale steps** (of the scale being played, §4c): what a row counts from each key | Semitones |
| `arp.seqSync` | Sequencer: 0 **Grid**, 1 **Key** (below) | Key |
| `arp.quantize`, `arp.quantizeTo` | Sequencer, with Key sync: lock each key's sequence to the nearest increment of `arp.quantizeTo` (the `arp.rate` values, 0 1/1 … 11 1/32) | off, 1/4 |
| `arp.keyOn` | Sequencer: whether the keys you play sound. Off, a key only runs its sequence; switched while held, it fades in or out | on |
| `arp.keyLevel`, `arp.seqLevel` | Sequencer: −60 (silent) … +6 dB: the keys you play, and the notes the sequencer adds. The master level applies to both | 0 dB, 0 dB |

`arp.mode`, `arp.octaves` and `arp.sync` are the arpeggiator's; the
`arp.rows`, `arp.seqSync`, `arp.quantize…` and level parameters are the
sequencer's. The kit's panel shows only the ones for the type that's on (and
Quantize only with Key sync). In a DAW's parameter list they're grouped as
**Arp / Sequencer**, **Arp / Seq Note Envelope** and **Arp / Seq Phrase
Envelope**. Gate, swing, evolve, pattern, crossfade and the two levels are
also mod destinations (**Modulation**, below).

**Drawn patterns** (`arp.mode` Pattern). Eight patterns, each up to 64
steps long, drawn in the piano roll (`{ "kit": "arpPattern" }`). A
pattern's **rows are chord tones**, not pitches, so one pattern plays over
any chord: row 1 is the lowest held note, row 2 the next, and rows past the
held notes carry on an octave up (holding C E G, rows 1–6 are C E G C' E'
G'); rows below 1 go down the same way. Each note has a step, a row, a
length in steps (it lasts `length − 1 + gate` steps), a velocity (scaled by
the key's velocity, or by `arp.velFixed` with Fixed) and a chance of playing
(0–100 %, from the phrase's own random stream, so renders repeat). A step can
hold several notes (a chord), or none (a rest). The pattern starts with the
phrase and loops; `arp.rate`, `arp.swing` and `arp.sync` apply as in the
other modes.

The patterns are saved in the patch as custom state (§5a) under `"sk.arp"`,
which the kit reserves when `features.arp` is on:

```json
"custom": { "sk.arp": { "patterns": [
  { "steps": 8, "notes": [[0, 0, 1, 112], [1, 2, 1, 88], [2, 1, 2, 88, 50]] }, …
] } }
```

Each note is `[step, row, length, velocity, chance]` with rows 0-based (row 1
in the editor is `0`; −24…47) and `chance` optional (100). The sequencer's
patterns are the same format under `"sk.seq"`, with rows as intervals (row 0
the key; negative rows below it); both names are the kit's when
`features.arp` is on. Patterns a patch
leaves out are empty; a patch without `"sk.arp"` gets the default bank, whose
pattern 1 is a broken chord. Automation curves are saved here too, as `auto`,
on the bank and on each pattern (**Automation**, below): code that replaces a
pattern keeps its curves by copying its `auto`. A synth can read or change it like its own
custom state: `ctx.custom("sk.arp")` in a custom widget or page,
`Engine::customState("sk.arp")` from code.

The piano roll's editing, **Edit…** and **Generate…** are in PAGE.md §10.

**Generating patterns.** The generator (**Generate…** in the piano roll) draws
a pattern that is random but shaped like a played line, from a seed (so an
idea can be found again):

- **Rhythm** leans on the strong steps: downbeats almost always play, and
  **Density** decides how far it fills in between (sixteenths last).
- **Motifs and form:** the pattern is built from short motifs (4 steps, or 8
  in patterns of 32 or more) arranged in a form: AABA or AAAB with high
  **Repetition**, ABAB or ABAC in the middle, ABCB or ABCD with low. Repeats
  come back slightly changed (shifted a chord tone, a new last note, an
  offbeat added or dropped) more often with less repetition.
- **Melody:** each motif follows a contour (rising, falling, arch or valley)
  over chord tones within **Range**, mostly by step; **Leaps** makes jumps,
  and a leap is followed by a step back. The first motif starts on the
  lowest chord tone, on the downbeat; later ones start at a contrasting
  height; the last note leans back towards the start so the loop joins up.
- **Accents** follow the beat (with a little humanising), **Ties** hold notes
  into the rests after them, and **Chords** adds a second chord tone on
  strong steps.

The result is an ordinary pattern. For the sequencer it writes intervals: with Semitones rows, from a ladder that sits well over any key (0, 3,
5, 7, 10, 12, 15… semitones, so a step is never a clash), with Scale steps, in
those; its lines start mid-range, above the key that's already
sounding.

A synth's own page or custom widget can use the same generator:
`sk.arpGenerate(settings)` (`ctx.arpGenerate` in a widget) takes
`{ steps, density, range, leaps, repetition, ties, chords, seed, kind }`
(`kind` 0 chord tones, 1 semitones, 2 scale steps; the others default to the
Generate… panel's starting values) and returns one pattern
(`{ steps, notes }`); put it into `"sk.arp"` or `"sk.seq"` with
`setCustom`. Engine-side code (tests, tools) calls
`sk::arpGeneratePattern(const Json&)` in `engine.h`, which is the same
function.

**Evolve** (`arp.evolve`) changes the pattern as it plays: each time it comes
round, there's a chance (rising with the amount) that a note or two moves a
chord tone, a step earlier or later, drops out (or comes back), or gets
louder or softer. Changes accumulate, but at most about half the notes (at
100 %) differ from the drawn pattern at once, so it stays recognisable. The
drawn pattern itself doesn't change, and each phrase starts from it again.
It's deterministic per phrase, like everything else here.

**Sequencer** (`arp.on` Sequencer). Each key you press sounds as usual (it's
passed on to the voices like any note) and also starts its own **lane**: a
copy of the selected pattern whose rows are intervals from that key. Hold C
with a pattern of +12, +7, +10 and you hear C, plus C', G and B♭ on their
steps; hold F as well and its own lane plays F', C', E♭. Up to 16 keys have
lanes at once (a 17th reuses the oldest released lane, else the oldest).

- **Rows:** with `arp.rows` at Semitones, a row is a number of semitones from
  the key (row 0 is the key itself, ±12 its octaves). At Scale steps, a row is
  a number of steps along the scale being played (§4c), so every key's lane
  stays in it: in C major, +2 from E is G, from F it's A. A key that isn't in
  the scale counts from the scale note below it, and row 0 is always the key.
  Changing the scale keeps the pattern's shape and moves its pitches.
- **Timing:** with `arp.seqSync` **Key** (the default), each lane starts at
  step 1 when its key goes down, so keys pressed at different times run
  their own phase. With **Grid**, a lane joins the pattern where the song's
  grid is (a key on beat 2 starts on the pattern's step 5 at 1/16), so all
  lanes line up; a key no more than 40 ms late for a step plays it at once.
- **Quantize** (`arp.quantize`, with Key sync): each lane locks to the
  nearest increment of `arp.quantizeTo` (a 1/4 note is one beat). A key
  pressed before the increment waits for it: step 1 falls on it. A key
  pressed after it plays step 1 at once (so it's never lost), and the steps
  after it fall on the timeline counted from the increment; one pressed more
  than a step late skips the slots already gone rather than shifting the
  pattern. The key itself always sounds when it's pressed.
- **Each lane has its own phrase envelope:** it starts with its key and
  releases when that key is let go (or pedal-released); the lane keeps
  playing through the release and stops at silence. Pressing the same key
  again picks its lane back up (from step 1 with Key sync). Latch keeps
  lanes going after their keys are up; the next key pressed with none held
  lets them all go, and so does turning Latch off (but for lanes whose key is
  still down or held by the pedal).
- **Voice modes:** the keys follow `voiceMode` as usual (in Mono or Legato
  they share one voice and glide); the lanes' notes always get voices of
  their own, so they play over the key instead of taking its voice. (The
  arpeggiator's notes do use the single voice: they're the melody.)
- **Levels:** `arp.keyOn` silences the keys, `arp.keyLevel` scales the keys and `arp.seqLevel` the lanes'
  notes, only while the sequencer is on.
- The pattern bank is the sequencer's own (`"sk.seq"`, below), separate from
  the arpeggiator's; `arp.pattern` picks from whichever is in use. Its
  default pattern 1 is +12, +7, +10, +7, +5 over 8 steps.
- `arp.velMode`, `arp.gate`, `arp.swing`, `arp.evolve` and the pattern's
  lengths, velocities and chances work as for the arpeggiator; `arp.mode`,
  `arp.octaves` and `arp.sync` don't apply.

The sequencer's notes are flagged `MidiEvent::arp` with `arpLane` set to their
lane (0–15); a voice sees them as `ctx.arpNote()`. The mod sources
`arp.phrase` and `arp.step` follow the most recently started lane.

**Automation.** Up to four curves, drawn under the piano roll, that move
something as the pattern plays: four for the sequencer and, apart from those,
four for the arpeggiator. In the sequencer every key's lane reads them from its
own place in the pattern, so two keys pressed at different times are at
different places along the same curve. The arpeggiator has one place, counted
in steps from the start of the phrase, in every `arp.mode`: the curves of the
pattern `arp.pattern` picks play even when its notes don't. Nothing is written
to a parameter: like the matrix, a curve applies while a voice plays, so knobs,
host automation and links (§5b) keep their values, and presets save them
unchanged. It comes with `features.arp`.

What each one moves is part of the sound, shared by its eight patterns; the
curves belong to the pattern, so `arp.pattern` changes them with the notes.

- **One control:** any `modulatable()` parameter, kit or own, except the
  `arp.` ones that are read as a step plays (`arp.gate`, `arp.swing`,
  `arp.evolve`, `arp.pattern`, `arp.xfade`, the phrase envelope). **Set**: the
  curve is the value, in the parameter's units, in place of the knob's.
  **Add**: it moves the control up or down from the knob, −1…1 of its travel.
  The matrix's routes then add to either.
- **A wheel:** `sk.modwheel` (0…1) or `sk.bend` (−1…1 of `bendRange`). Notes the
  curve moves see it in the wheel's place, in `ctx.modwheel()`, `ctx.cc(1)`,
  `ctx.bend()`, `ctx.pitch()` and the matrix's Mod Wheel and Pitch Bend; other
  notes keep the player's. **Set** replaces the wheel, **Add** moves it (−1…1),
  within its ends. No MIDI is sent: `processEvents` sees only what's played,
  and a parameter bound with `.cc(1)` doesn't move (automate it directly).
  A synth that sounds in `processGlobal` and takes the wheel from its events
  adds the curve's part: `ctx.bendOffset()` in its voice's `render`, kept by
  `ctx.key()`. Voices render before `processGlobal` in each control block, so
  it's there in time.
- **A mod source,** `arp.auto1`…`arp.auto4` (0…1), for the matrix (§6): one
  curve, any number of destinations, each with its own amount.

For pitch, automate `sk.pitch` (it needs `modSlots`). Its curve is in semitones
in either mode or, with `"snap": "scale"`, in steps of the scale being played
(§4c), worked out
for each note: +2 is a third above it that's in the scale.

Voices see it in `ctx.get()`. `processGlobal`, the master level and everything
else that's shared follow the newest key's lane (gliding over a few
milliseconds when another takes over), and go back to the knob when the last
lane ends; so do a Global LFO's Rate and Phase. The `arp.` settings read per
step can still be reached through a mod source, and then see the curve as it
was just before the step.

It's saved in `"sk.seq"` (the arpeggiator's, in the same way, in `"sk.arp"`):
`auto` beside `patterns` for what each one moves, and in each pattern for its curves, by `id`:

```json
"sk.seq": {
  "auto": [ { "id": 1, "target": "sk.pitch", "mode": "set", "snap": "semitones", "follow": "held", "glide": 0.25 },
            { "id": 3, "follow": "tail", "length": 12 } ],
  "patterns": [ { "steps": 16, "notes": [ … ],
    "auto": { "1": [[0, 0, 1], [4, -3, 0, -0.45], [5, 0, 1]], "3": [[0, 0], [9, 1, 2, 0.45], [12, 0]] } } ] }
```

| Field | Values | Default |
|---|---|---|
| `id` | 1–4 | |
| `target` | a parameter ID, `sk.modwheel` or `sk.bend`; left out, it's only a mod source. One this synth doesn't have is kept but does nothing | |
| `mode` | `"set"`, `"add"` | `"set"` |
| `snap` | for `sk.pitch`: `"semitones"`, `"scale"` (values are scale steps), `"off"`. Semitones and off differ only in the editor | `"semitones"` |
| `follow` | what a note does once it's let go but still ringing: `"tail"` keeps following, `"held"` keeps the value it had; `"start"` takes the value at its start throughout | `"tail"` |
| `glide` | 0–4 steps: each jump after a held level takes this long, easing in and out | 0 |
| `length` | 1–64 steps: a loop of its own, against the pattern's | the pattern's |
| `keys` | the sequencer: the key itself moves too, not only the sequence's notes | false |
| `on` | | true |

A curve is up to 256 points `[step, value, line, bend]`, in order; `line` is
how it goes on to the next point: 0 a line (`bend` −1…1: below 0 eases out,
above 0 eases in, 0 is straight), 1 a step (holds until the next point), 2 an
S-curve (`bend` 0…1, how sharply it eases in and out). `line` and `bend` can be
left out (0). The last point holds to the end of the loop. A pattern with no
curve for an automation leaves its control to the knob (and its mod source at
0). `"paused": true` appears on one whose knob was turned by hand on the page
(PAGE.md §10); patches are saved without it.

**Recording a curve.** The page can arm one (PAGE.md §10). While it's armed and
a key's sequence (or the arpeggio) plays, moving its control on the page, or the
bend wheel or CC 1, moves the curve instead: every voice hears the hand's
value, and neither
the parameter nor the sound gets the move (a synth's `processEvents` still sees
the wheels; a parameter bound to CC 1 with `.cc(1)` stays put). The engine
notes each move at the step it was heard, so timing doesn't depend on the page
or the block size. A take ends when the control is let go of, the bend wheel
is back at rest, the key comes up, or a hand holding still has gone once round
the loop. A synth has nothing to do for this. An adapter with its own page
uses `Engine::armAutomation`, `touchAutomation`, `releaseAutomation`,
`takeAutomationMove` and `automationWritten` (`engine.h`).

**Two envelopes.** Both are applied by the kit, like the amp envelope (§4):

- The **note envelope** shapes each note the arpeggiator or sequencer plays
  (not the keys), starting with the note and releasing when the gate ends. **Multiply** puts it on top of
  the voice's own sound (the kit's amp envelope included), so it works with
  any synth. **Replace** uses it *instead of* the kit's amp envelope (`env1`
  with `ampEnv`), so a slow pad's attack doesn't swallow short arpeggiated
  notes. Replace can only replace what the kit applies: a voice that shapes
  its own attack (samples, a custom attack stage) still does, unless it checks
  `ctx.arpNote()` (or `StartInfo::arp`) and skips it. With Multiply or
  Replace, a note ends when its note envelope does.
- **Crossfade** replaces both shapes with fades: each note fades in over
  `arp.xfade` of a step (equal-power, so two fading notes keep the level
  steady) and lasts until the next step, where it fades out as the next one
  fades in. Rests fade out to silence; a tied note fades out when it ends;
  in the sequencer, the same pitch on consecutive steps just carries on as
  one note rather than fading into itself. `arp.gate` doesn't apply. Like
  Replace, it takes the place of the kit's amp envelope. Each new note is
  still a new voice: a sound with its own attack (a sample, a filter
  envelope) keeps it, so crossfades soften the change rather than morph one
  pitch into the next (for that, use Legato with glide). A crossfade uses two
  voices at once per lane.
- The **phrase envelope** is the arpeggiator's overall volume (in the
  sequencer, each lane's: above). It starts with
  the first key of a phrase (a key pressed when none are held) and releases
  when the last key is let go (or when Latch is turned off with no keys
  held). The arpeggio **keeps playing through the release**, on the chord that
  was held (keys let go of within 60 ms of the last one count), so it fades
  out instead of stopping; it stops when the envelope reaches silence. It
  only affects the arpeggiator's or sequencer's notes, never the keys.

Both are also mod sources (`arp.env`, `arp.phrase`, §6), along with
`arp.step`, so they can drive a filter or anything else the matrix reaches.

**Details:**

- **Sustain pedal.** Keys let go of while the pedal is down stay in the
  chord (or keep their sequencer lane going) until it comes up. The
  arpeggiator's and sequencer's own notes ignore the pedal, and the sostenuto
  pedal (they'd pile up otherwise); in the sequencer the keys themselves are
  sustained as usual.
- **Turning it off** (or switching type): the arpeggiator hands keys still
  down back as ordinary notes until they're let go of; the sequencer's lanes
  stop stepping and their notes fade with the phrase envelope, while the keys
  (already sounding) carry on. Keys already sounding when it's turned on
  finish as ordinary notes.
- **Transport jumps** (a DAW looping): pending note-offs fire; with Grid sync
  the steps carry on from the next grid point, with Key sync from the jump.
- The kit's all notes off and panic stop it and forget latched chords and
  lanes, even if the synth's `processEvents` keeps CC 123 to itself.
- Its notes are flagged `MidiEvent::arp` (and `arpLane` for the sequencer's),
  and a note-off from it only ends a note it started.
- It doesn't use the event queue (`features.eventQueue`), and it runs
  sample-accurately: the result doesn't depend on the host's block size
  (unless modulation is routed to its step-time parameters, below).

**Modulation.** These are mod matrix destinations (§6):

| Param | How modulation applies |
|---|---|
| `arp.gate`, `arp.swing`, `arp.evolve`, `arp.pattern` | read when a step plays, with global modulation (per-voice sources such as velocity or a per-voice LFO count as 0, as in `processEvents`). `arp.pattern` rounds to a pattern, so a shape or LFO can switch between them (say, a different pattern each bar) |
| `arp.xfade` | read as each note starts, with global modulation |
| `arp.phraseAttack`, `…Decay`, `…Sustain`, `…Release` | the phrase envelope (each sequencer lane's too), with global modulation, updated once per host block. A phrase follows its settings as they move: a changed Sustain is reached at the Decay rate, and a stage in progress takes on its new rate |
| `arp.keyLevel`, `arp.seqLevel` | per voice, like `sk.level`: each key or sequenced note follows its own sources (velocity, key, a per-voice LFO, `arp.env`), ramped across each control block |

The step-time ones see the sources as of the last control block before the
audio block (a few milliseconds behind at most), so with modulation routed to
them the timing can differ slightly with the host's block size.

**Escape hatches.** A synth that needs a different arpeggiator leaves
`features.arp` off and writes its own in `processEvents` (§4a). One that wants
the kit's, but differently fed, reshapes the keys in `processEvents`; one that
wants arp notes to sound different reads `ctx.arpNote()` in its voice.

## 4c. Scales and tunings

One thing covers both: a **scale** says which keys belong to it and exactly
how high each sounds. Major, Bayati and 19 equal steps are the same type,
`sk::Scale` (`scale.h`), and a player picks them from one list.

**Keys and pitches.** Everything musical is counted in *keys*: transpose, the
lock, `sk.interval`, the arpeggiator's octaves, the sequencer's rows. A key
becomes a pitch once, as its note starts. So a note is always known by its
key (`note`, `ctx.key()`, note-offs, zones), and a synth asks for its pitch:

| Where | What |
|---|---|
| `VoiceContext::pitch()`, `pitchHz()` | with bend, glide, unison and `tune()`: use this to sound |
| `StartInfo::pitch` | as a voice starts: the scale's pitch and `tune()`, for what depends on how high a note is |
| `MidiEvent::pitch` | in `ctx.in()` (§4a) and `ctx.events()`: the scale's pitch, for a synth that sounds in `processGlobal`; add `tune()`'s offset yourself if you have one |
| `NoteContext::pitch` | in `tune()`: the scale's pitch |
| `scalePitch(key)` | in `EventContext` and `GlobalContext`: the scale's pitch for any key, played or not |

All are fractional MIDI notes (63.5 is E half-flat). A table indexed by how
high a note is (string gauges, hammer hardness) should use the pitch, rounded:
in 19 equal steps, key 98 sounds an octave above key 79.

`retuned()`, in the same two contexts, says whether the scale being played (the
patch's or the multi's, at its depth) puts any of its notes off the piano's
pitch: true in Bayati, false in Major. One note can't tell, as a scale's root
is at the piano's pitch. It's for a player that shades its own intonation,
which should stop when the scale says exactly where each note goes. Both are
as the block began, and leave out `tune()`, `sk.a4` and a multi's tuning.

`e.setPitch(p)` in `processEvents` gives a note a pitch of its own, which it
keeps. An event you make, or move to another `note`, gets the scale's.

**A synth's own tuning.** `tune()` returns **semitones on top of** the scale's
pitch, once per note start:

```cpp
double tune(const NoteContext& n) override {
  return stretch.read().cents[n.note] / 100.0;   // 0 by default
}
```

`n` has `note`, `pitch`, `velocity`, `channel`, `rng` (seeded per note) and
`transport`; `n.get(p)`, `n.choice(p)` and `n.on(p)` read parameters as the
note starts (smoothed, plus global modulation, §6; per-voice modulation hasn't
started yet). So it can use parameters, custom state or randomness: stretched
octaves, a worn instrument's drift. Everything downstream uses the result.

**Which scale plays.** The patch's, in the slot `sk.scaleSlot` picks; if that's
empty, the multi's (§5b); else piano tuning. A patch has four slots, so a DAW
can switch between them mid-piece without depending on the library's order. A
change is heard from the next note; held notes stay where they are.

**A scale** has `keys` to its `period`:

- **`keys` 12, the piano layout:** up to twelve notes, each on a key near it.
  With `sk.scaleLock` a key outside the scale plays the nearest one in it;
  without, its normal piano pitch. `sk.scaleDepth` moves every note from the
  piano's pitch to the scale's.
- **any other number, every step:** a key for each note, so nineteen equal
  steps repeat every 19 keys. Depth does nothing there.

The root above middle C keeps its piano pitch, and the rest is measured from
it. The period needn't be an octave: slendro here repeats at 1208 cents,
Bohlen-Pierce at 1901.955.

**In a patch** scales are custom state `"sk.scale"`, saved whole, so a sound
never changes when the library does:

```json
"custom": { "sk.scale": { "slots": [
  { "root": 2, "scale": { "name": "Bayati", "group": "Arab maqam", "kind": "theory", "source": "…",
    "keys": 12, "period": 1200, "notes": [[0, 0], [2, 150], [3, 300], [5, 500], [7, 700], [8, 800], [10, 1000]] } },
  { "root": 0, "scale": "19 equal steps" }
] } }
```

`root` is 0 = C … 11 = B; `notes` are `[key, cents]` above the root, rising,
the first `[0, 0]`. In a file written by hand `scale` can be a library name.
A scale that can't be read is left empty, with a warning. `original` holds the
cents before the player shaded any notes. A preset for the piano's own tuning
in a multi with a scale names `"Chromatic"`; an empty slot follows the multi.

**The library** is `sk::scaleLibrary()` (`core/src/scale.cpp`), and the page's
`info.scales`. Each entry says what its numbers are: `"theory"` (as written),
`"measured"` (from instruments) or `"composed"` (its inventor's), and where
they're from. Add only scales with a source. `synth.json` can offer fewer, by
name or group: `"scales": ["Western", "Bayati"]` (beside `features`).

`--check` (§10) plays the first preset with a scale's pitches and fails if
nothing changes: a synth that works from note numbers. Functions for pages and
tools: `scalePitch`, `scaleSnap`, `scaleStep`, `scaleRow`, `scaleFromJson`,
`scaleToJson`, `findScale`.

## 5. Patches

A patch is JSON, stored in **real units** so changing a range doesn't corrupt
old patches.

```json
{
  "synthkit": 1,
  "synth": "glass-rain",
  "patchVersion": 1,
  "name": "Glass Rain",
  "author": "",
  "tags": ["pad", "bright"],
  "category": "Pads",
  "params": { "cutoff": 3200, "reso": 0.35, "wave": 1, "env1.attack": 0.02 },
  "custom": { "keys": { "keyDetune": [0, 3.5, -2] } },
  "mod": [
    { "src": "lfo1", "dst": "cutoff", "amt": 0.25 },
    { "src": "velocity", "dst": "reso", "amt": -0.1, "via": "modwheel" }
  ]
}
```

- On load: missing params → default; unknown params → ignored, with a warning;
  values clamped. A patch for a different `synth` is refused.
- Presets only need the params that differ from the defaults.
- When a change needs more than that (e.g. splitting one param into two), bump
  `patchVersion` in `synth.json` and implement:
  ```cpp
  void migratePatch(int fromVersion, PatchData& p) override {
    if (fromVersion < 2) p.renameParam("volume", "level");
  }
  ```
  `PatchData` has `param(id)`, `setParam`, `hasParam`, `removeParam`,
  `renameParam`, `custom(id)` and `json()` for anything else.
- Factory presets live in `presets/` and are embedded into the build. User
  presets are saved by the host shell (browser storage, or the plugin's user
  folder) and can be exported as files.
- The same JSON is what the plugin stores inside your DAW project.
- MIDI-learn mappings are **not** part of a patch; they're per-installation.
  Neither are messages (§9b) or a page's own settings (`sk.store`, §9a): a
  sound that depends on something must keep it in a parameter or custom state.
- `"tempo"`, with `features.tempoInPatch`: `{ "bpm": 74, "timeSig": [4, 4] }`,
  the browser's tempo when the patch was saved (§7). A patch without one
  leaves the tempo as it was.
- `"mod"` holds the matrix routes (§6) and `"shapes"` the shape curves (§6a).
  A synth without those features keeps them unchanged through load and save.
- `"zone"`, optional: the keys this sound covers when it's added to a multi
  (§5b), as `synth.json`'s `defaultZone` (§2), which it overrides: a cello
  preset `{ "key": [36, 88] }`, a violin one `{ "key": [55, 103] }`. It's kept
  through load and save, so a voice saved as a preset keeps it. `--check`
  fails on a zone that isn't one, or a preset that's silent in its middle.

### Categories

For a synth with many kinds of sound (several instruments in one synth, say),
presets can be grouped by category. `"category"` is optional, and a patch
without one is saved without one.

- **Factory presets** get their category from `"category"`, or else from the
  folder they're in: `presets/Organ/full.json` is in *Organ*. Folders keep a
  big set tidy; the field suits a preset that stays at the top level. The
  folder name is the category's display name, so name folders as they should
  read. A preset loaded from a folder carries its category into the sound, so
  a copy you save keeps it.
- **Order**: `categories` in `synth.json` (§2), then any others by name, then
  *Other* (presets with none). With `categories` listed, `--check` fails on
  a factory preset outside them, and on two presets with the same name in
  the same category (the picker couldn't tell them apart). The same name in
  two categories is fine (an *Init* per instrument).
- **On the page** the preset menu gets a category filter, and a player can
  file their own presets in categories (PAGE.md §3).
- **Init per category**: *Start from Init* with a category picked starts from
  that category's own Init (`presets/<category>/init.json`, or a factory
  preset named *Init* in it), else `presets/init.json`. A new instance starts
  on `presets/init.json` (or the first `init.json` in a folder, when there's
  no top-level one).
- Tags (`"tags"`) are separate and free-form; the bar doesn't use them yet.

## 5a. Custom state

For synth-specific settings that aren't parameters. Stored in the patch under
`"custom": { "<id>": … }` and saved with the DAW project like everything else.

```cpp
struct KeyTable { std::array<float, 128> cents{}; std::string temperament; };
Custom<KeyTable> keys;   // member of the synth

void defineCustom(CustomBuilder& b) override {
  keys = b.add<KeyTable>("keys", {
    .save = [](const KeyTable& k, Json& j) { j["keyDetune"] = k.cents; j["temperament"] = k.temperament; },
    .load = [](const Json& j, KeyTable& k) { j["keyDetune"].to(k.cents); k.temperament = j["temperament"].string(); },
    .initial = {},   // optional: value for patches that don't have it
  });
}

double tune(const NoteContext& n) override {
  return keys.read().cents[n.note] / 100.0;   // audio-thread safe (§4c)
}
```

- `read()` is lock-free and safe on the audio thread. `write(value)` and
  `modify([](KeyTable& k) { … })` are for other threads (UI, patch load). They
  build a new copy and swap it in whole, so the audio thread never sees half a
  table.
- `sk::Json` is a small JSON value:
  - reading: `j["key"]`, `j[i]`, `number(fallback = 0)`, `string()` /
    `string(fallback)`, `boolean(fallback = false)`, `items()` (an array's
    elements), `members()` (an object's key/value pairs), `size()`,
    `contains(key)`, `isNull()`, `isNumber()`, `isString()`, `isBool()`,
    `isArray()`, `isObject()`, and `to(array)` / `to(vector)` for a list of
    numbers. Through a `const Json&` (as in `load`), missing keys and wrong
    types read as null or the fallback, never fail.
  - writing: assign numbers, bools, strings, `std::array` and `std::vector`;
    `Json::object()`, `Json::array()`, `push(value)`, `erase(key)`. On a
    non-const value, `j["key"]` and `j[i]` create what's missing and turn a
    null into an object or array; used on a value of another type they (and
    `push`) are an error (`sk::fail`).
  - text: `Json::tryParse(text, out, &error)` for input that may be malformed,
    and `dump(indent = 2)`.
- Custom state isn't automatable or modulatable. If one element needs that,
  promote it to a parameter (`ParamArray` covers per-pitch-class cases).
- The UI edits it through custom widgets (§9): `ctx.custom("keys")`,
  `ctx.setCustom("keys", value)`, `ctx.onCustom("keys", fn)`.
- `migratePatch` (above) can rewrite `"custom"` too.

## 5b. Multis: splits, layers and velocity layers

A **Multi** plays several **parts** at once. Each part is a whole engine of
the same synth running one patch, and a set of **zones** decides which notes
reach which part. Splits, layers, velocity layers and a part per MIDI channel
are all zones, which are modelled on SFZ regions and Ableton rack zones:
ranges of key and velocity, with crossfades at the edges.

Turn it on with `"multi": true` in `synth.json`'s features (§2). Nothing else
changes for a synth that does: its patches, parameters and page stay the
same, and a multi of one part with the default zone sounds exactly like the
engine (`--check` compares them sample for sample, for every preset). On the
page, each part is a **voice** (PAGE.md §5).

```cpp
#include <synthkit/multi.h>
auto multi = sk::makeMulti();             // the embedded synth; its presets can be named in a multi
multi->prepare(sampleRate, maxBlock);
multi->process(outs, 2, frames, events, nEvents, transport);   // as Engine::process (§4)
```

**Parts.** Up to 8 (`kMaxParts`), each with its own patch, effects, voices,
arpeggiator and clock, reached with `multi->part(i)` (an `Engine`: load a
patch, set parameters, custom state). Voices aren't shared, so a part's
`voices` is its own limit and a busy part never steals from another. The
parts in use are `layout().parts`. The others have their parameters, patch and
state from the start (a plugin host sees them, and a part can be set up before
it's used), but no voices or buffers: a part's `makeVoice` and `prepare` calls
wait for the first layout with it in, and it then joins in time with the rest.
Once made, a part stays until the multi goes, idle at almost no cost.
The Room's reverb (below) waits in the same way for the first layout with the
Room on. `setLayout` and `load` therefore allocate when they bring in a new part
or first turn the Room on: call them off the audio thread. In the browser they
run between two blocks, so the first use of a part can interrupt what's playing
for as long as one instance takes to prepare (and the Room for as long as its
spaces take to build, unless a part's own `dsp::Reverb` with the same `weightHz`,
800, has built them already: §8b): work the parts can share belongs in a table made
once per process, not in each `prepare`. Each part has mute and solo. Its level, pan, transpose and scale are
its patch's (`master`, `sk.pan`, `sk.transpose`, its scales:
§3, §4, §4c), so they go with the patch: a preset brings them into the multi, and
a part saved as a preset keeps them. Zones still match the key played, not the
note it moves to; a zone's own `transpose` comes first, then the part's.
The mix goes through one limiter, as an engine's own does; the parts' limiters
are off. All parts follow the same transport.

**Zones** (`sk::Zone`), at most 64 (`kMaxZones`). A note-on is tested against
every zone and plays every zone it falls in, so overlapping zones are layers.

| Field | Default | Meaning |
|---|---|---|
| `part` | 0 | the part it plays |
| `keyLo`, `keyHi` | 0, 127 | key range, inclusive |
| `velLo`, `velHi` | 1, 127 | velocity range, inclusive (MIDI velocity 1–127) |
| `keyFadeIn`, `keyFadeOut` | 0 | crossfade widths in notes, inside the range (below) |
| `velFadeIn`, `velFadeOut` | 0 | the same for velocity |
| `linearFade` | false | false: equal power (the squares of two crossfading zones add to 1); true: linear |
| `channel` | −1 | only this input MIDI channel (0…15); −1 is any |
| `transpose` | 0 | semitones, applied to the note the part plays (±48) |
| `gainDb` | 0 | level of the zone (−120…+12) |
| `notes` | `All` | which of the keys held in it the zone plays: `All`, `Highest`, `Lowest` or `Rest` (*By note*, below) |
| `stay` | false | `Highest` and `Lowest`: with its key let go, the zone waits for a new key, rather than moving to one still held |

A part's **default zone**, where *Add voice* puts it, is its preset's
`"zone"` (§5), else `synth.json`'s `defaultZone` (§2), else the whole
keyboard.

**Fades.** A fade of `n` rises from just above silence at the range's edge to
full level `n` steps in: with `keyLo = 58` and `keyFadeIn = 3`, notes 58, 59,
60 play at ¼, ½, ¾ and 61 at full level (`sk::zoneFade()` computes it, for a
zone editor to draw). To crossfade two zones, give the lower zone a
`keyFadeOut` of `n` and the upper a `keyFadeIn` of `n`, with the upper zone
starting `n` notes below the lower one's top (`[0, 60]` out 3 and `[58, 127]`
in 3): the two levels are complementary at every note. A zone's level is the
product of its key fade, velocity fade and `gainDb`, and it multiplies the
note's `MidiEvent::gain` (below); a zone under −80 dB doesn't play at all.
Velocity layers are the same thing on the velocity axis: `[1, 90]` with
`velFadeOut` 30 under `[60, 127]` with `velFadeIn` 30.

**By note.** A zone usually plays every key in its ranges. One with
`notes` (`sk::ZoneNotes`) goes by the other keys held as well: `Highest` and
`Lowest` play only the highest or lowest key down **within the zone's own
ranges**, and `Rest` plays the keys down in its ranges that no `Highest` or
`Lowest` zone is playing. So *lowest* on a bass, *rest* on a pad and *highest*
on a lead share a chord out between them; the outer two over a plain (`All`)
zone double its outer notes instead, like an organ's bass and melody couplers. A
key on its own is both the highest and the lowest: the ranges decide (a bass up
to B3 and a lead from C4 never play the same key).

- **One note at a time.** A `Highest` or `Lowest` zone is monophonic, whatever
  its part's voice mode: a new highest (lowest) key takes it, and the note it had
  ends there, even if its key or the pedal still holds it. If that key is still
  down, it joins the `Rest` zones. (The old note's release still rings, as
  the patch has it. For one that's cut or glides, set the part's voice mode to
  mono or legato.)
- **Following** (`stay` false): when the zone's key is let go it moves to the
  highest (lowest) one still held. The part gets the new note's note-on, with the
  velocity its key was played at, before the old one's note-off, so a mono or
  legato part goes between them as if they were played legato. When the zone's
  key is let go while others are held, its note goes on for up to 30 ms before
  the zone moves, so a chord let go a finger at a time ends on its own notes.
- **Staying** (`stay` true): when its key is let go the zone is silent until a
  new key is the highest (lowest). For plucks and pianos, where striking a held
  key again sounds like a wrong note.
- **The pedal.** While the sustain pedal is down a zone goes to new keys only,
  and holds the note of a key let go until its next one. When the pedal comes
  up, a following zone moves to what's still held. The note-off of a note that moved has
  `MidiEvent::moved` set: its key is still down, but the note is over here, so
  the kit's voices, arpeggiator and sequencer don't let the pedal hold it. A
  synth that sounds in `processGlobal` with a pedal of its own does the same.
  With `features.sustainPedal` off (§4) these zones ignore the pedal, except on
  a part whose arpeggiator or sequencer is on: there it holds the keys. Turn
  that off with the pedal down, and the note only the pedal held ends.
- **Chords.** Keys at the same sample are decided together. A chord played by
  hand arrives over some milliseconds, and by default (`MultiLayout::chordWaitMs`
  0) each key sounds at once and notes move as the rest arrive. With a wait
  (up to 50 ms) the zones that go by note decide once, that long after
  its first key: later, but with no notes on the way. `All` zones never wait. A
  key let go before then is decided at once, so a short note still plays.
- Two zones of one part can both want a key (*highest* and *lowest* on one
  voice): it plays once. All notes off (CC 120, 123) frees the zones of its
  channel's keys.

`multi->keyParts(out)` gives the parts playing each key that's down (128
values, bit *p* for part *p*), for a keyboard to show; the page's meter
message has them as `keys` (`[key, bits, …]`).

**Notes follow their note-on.** Each note-on is remembered with the parts and
notes it started, and its note-off goes to the same ones, whatever the zones,
the layout or a transpose are by then. Editing zones while keys are held is
safe: held notes finish where they began and new ones use the new layout. A
key struck again before it's let go lets its earlier routes go first, as an
engine lets a held key's earlier voice go (§4): a real key can't go down twice,
so its note-off was lost (or, within 30 ms, the same press arrived twice, which
is ignored). One note-off then ends it, so pressing a stuck key again clears
it; the router counts and logs both for diagnostics (§10a).
Taking a part out of use (`layout().parts` goes down) stops its notes at
once. Poly pressure follows the key; CCs, pitch bend and channel pressure go
to every part with a zone that listens to the event's channel (all, for a
zone with `channel` −1), so a controller reaches each part like a keyboard
connected to it directly. **Keyswitches** (§4) do the same: a keyswitch key
skips the zones (their ranges, velocities, fades and `transpose`) and reaches
every part listening on its channel, at full level, and its note-off follows
it there like any note's, whatever the layout is by then. So a switch below a
split changes both sides. (A part added while a switch is held doesn't get it:
switches that set a parameter, as usual, are in its patch already.)

**`MidiEvent::gain`.** A note-on level from 0 to 1 on top of velocity (default
1). Velocity keeps shaping the sound through the synth's own velocity paths;
gain only scales the voice's output, so a zone fade changes loudness without
changing the timbre. The engine applies it to the whole voice. It stays with
the note through the arpeggiator and the sequencer, so an arpeggiated or
sequenced note keeps the level of the key that started it. A synth's
`processEvents` can read it or set it on events it creates.

**A synth that sounds in `processGlobal`** (its voices silent, as key
trackers for a physical model) gets no zone level from the engine: the voices
it would scale make no sound. It reads `e.gain` on each note-on in
`ctx.events()` (§4a) and applies it itself, **as a level, not a velocity**, so a
crossfade keeps the timbre: scale what that note puts out (a string's output,
say) by its gain, ramped if it can change while the note sounds. `--check`
(§10) plays every preset through a zone at −12 dB and fails unless it's at
least 9 dB quieter than at 0 dB, so a synth that forgets is caught.

```cpp
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  for (auto& e : ctx.events())
    if (e.isNoteOn()) strings[stringFor(e)].noteLevel = e.gain;
  // …
}
```

**Changing the layout.** `setLayout()` can be called while playing from one
control thread; the audio thread picks it up at the next block (a triple
buffer, nothing locks), and level, pan, mute and solo changes ramp over the
block. It corrects what it can and returns a warning for each zone it had to
drop: more than 64, or on a part that isn't in use. Zones are never
reordered. `layoutJson()` and `setLayoutJson()` do the same in the saved
form (below), for a page or plugin that edits it.

**The shared bus.** A multi has one shared effects bus, a `dsp::Reverb`
(§8b) that every part sends to, so a quartet has one room (and one room's
cost) instead of four. It's **off by default**, so a multi without one, and a
multi of one part, sound exactly like the engine. `MultiLayout::bus`
(`BusSettings`) holds `on`, `space` (a `kReverbSpaces` index, Hall by
default), `levelDb` (−120…+6, default −6; 0 dB is a wet gain of `kBusWet`,
0.25: a clear room, about 10 dB under the dry sound for held notes), `decay`
(×, 0.25…4, default 1), `size` (×, 0.5…2, default 1), `damping` (0…100,
default 50), `predelayMs` (0…200, default 0), `lowCutHz` (default 20) and
`highCutHz` (default 20000). At these the wet gain is about 0.125. Each part's `PartSettings` has `sendDb` (−120…+6, default 0:
everything) and `ownFx`. Level, send, mute and solo changes ramp over a block.
After the last note the room rings out and stops, costing nothing. The A/B
bypass (§8, *Effects*) takes the Room out too: its return fades out over a
chunk and nothing feeds it, while the parts stay on the bus (so their own
reverbs stay off) and the whole multi is dry.

- **A part's send is post-fader.** The kit sends the part's output (after
  `processGlobal`) through the part's `master` and `sk.pan`, then its mute or
  solo, at `sendDb`. So a kit synth needs nothing: its own effects (Basic's
  delay) stay, and their output goes to the room too.
- **A part on its own effects** (`ownFx`, or any part while the bus is off)
  sends nothing and plays exactly as it would without a bus.
- **A synth that makes its own room** reads `ctx.bus()` (`BusInfo`) in
  `processGlobal` or `processEvents`. `bus().shared` is true when this part
  plays into the bus: then it skips its own reverb and, if what should reach
  the room isn't its output (a body's radiated power, say), writes that into
  `ctx.send()`, a zeroed buffer of the block's frames to ADD into. A synth
  that calls `send()` replaces the kit's send for that block; the kit still
  applies `master`, `sk.pan`, mute, solo and `sendDb` to it. When `shared` is
  false, it runs its own room and `send()` is ignored (it's always safe to
  call). `bus()` also gives `space`, `levelDb`, `wetGain` (the gain on the
  reverb's output), `decay` and `size`, for things like a distance trim. One
  room for every part, never two.

```cpp
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  if (ctx.bus().shared) {
    Buffer s = ctx.send();
    for (int i = 0; i < s.frames; ++i) s.add(i, roomFeedL[i], roomFeedR[i]);
  } else {
    runOwnRoom(io);                     // a plain engine, or the part's own effects
  }
}
```

**The EQ.** `MultiLayout::eq` (`MasterEqSettings`: `on`, and `eq`, a
`dsp::Eq::Settings`, §8c) is one EQ on the mix of every part and the Room,
before the master's level and the limiter. It's **off by default**. Its power
and the A/B bypass fade it in and out (an insert); off and faded, it costs
nothing.

**The master.** `MultiLayout::master` (`MasterSettings`) is the multi as a
whole, applied to the mix of the parts and the bus, before the limiter:
`levelDb` (−120…+12, default 0; −120 is silent), `pan` (a balance, −1…+1:
past the centre the far side fades out and the near side stays as it is) and
`tuneCents` (−100…+100), which moves every part's pitch on top of its own
tuning (`sk.a4`, a synth's `tune()`): it's in `VoiceContext::pitch()` and
`pitchHz()`, so a synth that takes its frequencies from those needs nothing.
(An adapter sets it on a plain `Engine` with `setTuneOffset(cents)`; a Multi
does that for its parts.) Level and balance changes ramp over a block. At the
defaults the master changes nothing, so a multi of one part still sounds
exactly like the engine.

**The scale.** `MasterSettings::scale` is the multi's (§4c; none by default).
A part whose own slot is empty is tuned to it, and counts its `sk.interval`
and scale steps in it: two parts layered over the same keys, one with an
interval of 2, play in thirds, and changing the scale changes them all. A part
with a scale of its own plays in that instead. With `scaleLock` off (the
default) the multi's scale never moves a key to another; on, the parts that
follow it keep their keys in it. A synth with `"scale": "none"` follows it
too; one with `"tuning": false` doesn't. (An adapter sets it on a plain
`Engine` with `setMultiScale(scale, root, lock)`; a Multi does that for its
parts.)

**Linked controls.** One knob for a control in every part: LFO 1's depth on
all of them at once, say. Linking is **absolute**: a part that follows a
linked control has its value, the same as every other part that follows it
(like linked faders on a desk, or Kontakt editing all groups; not a macro
with a range per target). It's **off by default** and per multi. The controls
that can be linked are the synth's choice, `synth.json`'s `links` (§2), so a
synth lists the ones that make sense across patches and leaves out the ones
that don't (a filter type, an oscillator's wave). Every part is the same
synth, so a control means the same in every part.

`MultiLayout::links` (`LinkSettings`) holds `on`, `active` (bit k: the k-th
entry of `info().links.params` is on the Linked bar) and `value` (each one's
shared value, real units); `PartSettings::unlinked` has a bit per control the
part doesn't follow. While `on`, `setLayout()` sets each active control's
value in every part in use that follows it, **only when something about the
link changed**: its value, whether it's on the bar, whether that part
follows it, linking turning on, the part coming into use. So the last change
wins: a part's own value set afterwards (a mapped MIDI controller, host
automation of that part's parameter, a synth's `ctx.setParam`) stays until the
link itself changes; editing zones doesn't put it back. Unlinking a part
keeps the value it has; linking it again sets the shared value; turning
linking off, or taking a control off the bar, leaves every part as it is (the
bar and who follows what are kept for when it's turned on again). `load()`
sets every following part, whatever its patch says, and after loading a
patch into one part (`Engine::loadPatch`) an adapter calls
`multi->applyLinks(part)` so it keeps the shared values (the kit's page and
plugin do). `linkCount()` and `linkParam(k)` give the parameters. Patches still
store each part's real value, so a part saved as a preset is what it sounds
like.

**Modulation is not a link change.** A link sets a control's value, as a knob
or host automation would; the mod matrix (§6) never does: each part's own
routes still add to that value as it plays. So a linked cutoff moves every
part's cutoff, and the pad's LFO and the bass's filter envelope still sweep
it from there. A route's amount isn't a parameter, so it can't be linked:
link the source's depth instead (`lfoN.depth`, `shapeN.depth`), which scales
every route from it.

**Meters.** `takePartPeaks(peaks, count)` gives each part's loudest sample
since the last call (linear, 1 is 0 dBFS), after its mute and solo, before
the master and the limiter: what a page needs to show which parts are
sounding and which are clipping. Parts not in use read 0. The page's meter
message has them as `parts` (eight values), and `clip`: the mix went past
0 dBFS before the limiter.

**Saving.** `save(name)` returns the multi as JSON, with every part's patch as
it is now, and `load()` sets everything from it (parts it doesn't use go back
to the synth's default patch; tempo follows part 1's patch). Fields left out
take the defaults above.

```json
{
  "format": "sk.multi", "version": 1, "synth": "my-synth", "name": "Bass and pad",
  "parts": [
    { "preset": "Bass/mono-bass", "level": 0, "pan": 0 },
    { "patch": { "…": "a full patch (§5)" }, "mute": false, "solo": false,
      "send": -4, "fx": "own", "unlinked": ["lfo1.rate"] }
  ],
  "zones": [
    { "part": 0, "key": [0, 62], "keyFade": [0, 4] },
    { "part": 1, "key": [59, 127], "keyFade": [4, 0], "vel": [1, 127],
      "curve": "linear", "channel": 1, "transpose": -12, "gain": -3 }
  ],
  "bus": { "on": true, "space": "Hall", "level": 0, "decay": 1.2, "size": 1, "damping": 55,
           "predelay": 12, "lowCut": 20, "highCut": 20000 },
  "eq": { "on": true, "hp": 80, "hpSlope": 24, "lp": 20000, "lpSlope": 24,
          "bands": [ { "freq": 250, "gain": -4, "q": 1.4 }, { "freq": 1000, "gain": 0, "q": 0.7 }, { "freq": 6000, "gain": 2, "q": 0.7 } ] },
  "master": { "level": -3, "pan": 0.2, "tune": -5, "scale": "Dorian", "key": 2, "lock": true },
  "links": { "on": true, "params": { "lfo1.depth": 0.6, "lfo1.rate": "2 Hz" } },
  "ui": { "layersOpen": true }
}
```

- **`parts`**: each is a `patch` (what `save()` writes) or a `preset` named as
  the factory presets are (`"Bass/mono-bass"`, the path under `presets/`
  without `.json`) for a hand-written multi. `mute`, `solo`; `send` (dB, left
  out at 0) and `"fx": "own"` for the bus; `unlinked` for the controls it
  doesn't follow.
- **Adjusting a preset in a hand-written multi**: a part may also give `level`
  (dB, added to the patch's `master`), `pan` (added to `sk.pan`), `transpose`
  (semitones, added to `sk.transpose`), `interval` (steps, added to
  `sk.interval`), `scale` (a scale's name, into slot A) with `key` (0 = C … 11 = B),
  and `params` (any of the patch's parameters by ID: a number in real units,
  or text as the parameter shows it, so a choice by its name, `{"sk.echo":
  "1/8.", "sk.echoRepeats": 3}`). They're applied to the part's patch as the
  multi loads. `save()` writes them into the patches instead. An
  unknown ID, value or scale name warns (a scale it can't read is left out); a level that takes `master` past its range warns and stops at the
  end of it.
- **`zones`**: the table above as `part`, `key` and `vel` (`[lo, hi]`),
  `keyFade` and `velFade` (`[in, out]`), `curve` (`"linear"`, else equal
  power), `channel`, `transpose` and `gain` (dB); `notes` (`"highest"`,
  `"lowest"` or `"rest"`; left out for all) and `"held": "stay"` for `stay`. A multi with no `zones`
  plays every part from every key.
- **`chordWait`** (ms, left out at 0), beside `zones`: `chordWaitMs`.
- **`bus`** (left out when every setting is at its default, on/off too; else
  all of them are written, and one missing from a file takes its default): `space` is a space's name
  (`kReverbSpaces[i].name`; an unknown one warns and plays the Hall).
- **`eq`** (left out while it's off at its defaults): slopes in dB/oct (12, 24
  or 48; another number warns and takes 24).
- **`master`** (left out at its defaults): level (dB), pan (−1…+1), tune
  (cents), and the scale: `"scale"` is `{"root", "scale"}` as a patch's slots
  have it (§4c), or by hand a name with its root as `"key"`; `"lock"` is
  `scaleLock`. An unknown name warns and leaves none.
- **`links`** (left out until linking is first used): `params` are the
  controls on the bar with their shared values (a number in real units, or
  text as the parameter shows it); an ID that isn't in `links`, or a value it
  can't read, warns.
- **`ui`**: the page's own state for the multi (any object: the kit's page
  keeps `layersOpen`, `layersPinned` and `fxPinned`); the engine keeps it as
  it is, and a multi without one starts without one.

`load()` fails for another synth's multi or a file that isn't a multi, and
warns about a missing preset or a patch problem.

**Factory multis** live in `multis/*.json` beside `presets/`, and `--check`
(§10) loads each one, checks it round-trips, plays every zone, and plays
across the keyboard to see that it ends in silence. One with the bus on must
be heard: its render minus the same render with the bus off, against the dry
sound.

**On the page.** A synth with `features.multi` has a sound menu in place of
the preset menu, and each part is a voice with its own tab; the page edits
the selected part, so a synth's panels need no change for multis (PAGE.md
§3, §5). A synth's own page (§9a) mounts the sound menu with
`sk.mount(el, "presets")` and the rack with `sk.mount(el, "rack")`;
`sk.presets` works on the selected part's patch, and `sk.part`,
`sk.onPart(fn)` and `sk.selectPart(i)` say which part its own controls edit.
With links, the kit's controls it mounts get the Linked covers too.
The page's info has the scales on offer (`scales`, §4c), the bus's spaces (`spaces`), and
`synth.keyswitches` and `synth.defaultZone`.

**In the plugin** a synth with `"multi": true` is a multi with nothing to
change in it. The project stores the whole multi, and every part's
parameters, its mute, solo and send, the bus, the EQ, the master and each
linkable control are host parameters (§12).

**Not here yet.** Program change, round-robin and per-part outputs.

## 5c. Sample packs

A synth that plays recordings ships them as one file, its **pack**, in a
format of its own (whatever its voices read best). Name it in
`CMakeLists.txt`, relative to that file; it may be made by the build:

```cmake
synthkit_add_synth(drums SOURCES src/Synth.cpp PACK samples/drums.pack)
```

and read it from `prepare` on:

```cpp
void prepare(const PrepareInfo&) override {
  const sk::Pack p = sk::pack();             // data (16-byte aligned) and size
  if (p.empty() || !index.read(p)) return;   // no samples: voices stay silent
}
```

- **One copy, read-only, shared.** Every part of a multi (and every instance of
  a plugin) reads the same bytes, which never move: keep pointers into the
  pack rather than copies. Reading it is real-time safe. A compressed pack is
  best decoded as the voice plays: decoded in `prepare`, each part would hold
  its own.
- **`pack()` is empty before `prepare`**, and in the page's silent copies of the
  synth (its parameters, presets and resets), which are never prepared. So
  parameters, presets and custom state can't depend on what's in the pack, and
  a synth without its samples must be silent, not fail.
- **Check what you read.** Sizes and offsets in the file are input: a pack from
  another version should give silence, not a crash. Numbers in it are
  little-endian on every target.
- **Native and plugin builds** have it inside the binary. Nothing else to
  install.
- **The browser page** has it beside it, in `<name>-pack/`: parts of
  `SYNTHKIT_PACK_PART_BYTES` (12 MB) that load as the page opens, so usually
  before the first click; a click before then shows how far along it is
  (PAGE.md §1). It still works from a double-click, as long as the folder
  stays beside the page. The names carry the pack's hash, and a page in
  `pr/<number>/` also looks at the site's root, so the template's CI keeps one
  copy of each pack for all its previews. (GitHub takes no file over 100 MB,
  and asks for sites under 1 GB.)
- **Size.** About 60 MB is comfortable: measured in Chromium, the sound starts
  0.4 s after the click once the pack is there, and the page takes about
  0.4 GB more memory.

[examples/hits](examples/hits) is the smallest synth with one: three drum
sounds, one-shot voices, hats that end each other, and the quietest voice
stolen first.

**One-shot sounds** (drums) need no kit feature, only settings: `"ampEnv":
false` and `"standardEnvelopes": 0` so that a key let go changes nothing,
`active()` to end the voice with its sample, and an `allocateVoice` (§4) of
their own, because the kit's steals the oldest note let go: for drums, the
cymbal still ringing. `tools/stress.py` (§10) needs a `--tail` longer than the
longest sample.

## 6. Modulation

Turned on by `features`: `modSlots` (matrix routes), `standardLfos` and
`shapes` (§6a). A synth makes a parameter a destination with
`.modulatable()`.

**Sources.** Unipolar sources run 0…1; bipolar ones run −1…1.

| Source id | Value | Per voice |
|---|---|---|
| `env1`… | standard envelopes (after their velocity scaling) | ✓ |
| `lfo1`… | standard LFOs × depth, bipolar | in Per Voice mode, or with a fade-in |
| `shape1`… | shapes × depth (§6a) | when triggered by Note |
| `velocity` | note velocity | ✓ |
| `key` | (note − 60) / 60, bipolar: 0 at C4 | ✓ |
| `random` | a new value for each note, bipolar | ✓ |
| `aftertouch` | the larger of channel and poly pressure | ✓ |
| `release.vel` | key-up velocity, from the moment the key goes up (0 while it's down) | ✓ |
| `modwheel`, `bend` | CC 1; pitch bend (bipolar); or the automation curve standing in for it (§4b) | when a curve stands in |
| `cc.0` … `cc.119` | any MIDI controller's last value (CC 1 is `modwheel`): `cc.2` breath, `cc.4` foot, `cc.11` expression, `cc.64` sustain pedal, `cc.66` sostenuto, …; a controller MIDI-learned on the page (PAGE.md §1) moves its control instead | |
| `const` | always 1, so a route adds a fixed offset (useful with `via`) | |
| `beat.phase` | 0→1 ramp over each quarter note | |
| `bar.phase` | 0→1 ramp over each bar (follows the time signature) | |
| `bar.beat` | which beat of the bar, as beat ÷ beats per bar, stepped | |
| `downbeat` | 1 during the bar's first beat, else 0 | |
| `note.age` | beats since the note started, 0→1 over `sk.ageSpan` beats (default 4) | ✓ |
| `note.offbeat` | how far the note started from the nearest beat, bipolar: ±1 is half a beat early or late | ✓ |
| `arp.env` | the arpeggiator's or sequencer's note envelope (or crossfade); 0 for notes it didn't play (§4b) | ✓ |
| `arp.phrase` | the phrase envelope (the sequencer's most recently started lane) (§4b) | |
| `arp.auto1`…`arp.auto4` | the automation curves of the sequencer or the arpeggiator, whichever is on (§4b); globally, the newest key's | ✓ |
| `arp.step` | where the arpeggio or sequence is in its cycle, 0→1, stepped (§4b) | |
| custom | the synth's own, below | if declared per voice |

**Matrix.** Up to `modSlots` routes, each `src → dst × amt`, with an optional
`via` (a second source that multiplies the amount). `amt` runs −1…1 of the
destination's full knob range, in normalised (knob) units, so an amount means
the same on a log cutoff as on a linear mix. Routes to the same destination
add, and the result is clamped to the parameter's range.

**Kit destinations:**

| ID | Range | Default | |
|---|---|---|---|
| `sk.pitch` | −12…+12 st | 0 | pitch offset (vibrato, pitch envelopes). Every voice's `pitch()`/`pitchHz()` includes it. |
| `sk.level` | 0…1 | 1 | voice level, applied by the kit after the amp envelope (tremolo, gates, pedal pumps) |
| `sk.a4` | 400…480 Hz | 440 | Tune on the page: `pitchHz()` follows it, each voice its own. The full range is −165…+151 cents, so an amount of 1% is about 3 cents. `pitch()` doesn't include it |
| `sk.pan` | −1…1 | 0 | pan (below) |
| `lfoN.rate`, `lfoN.phase`, `lfoN.depth` | | | LFOs modulating LFOs (below) |
| `shapeN.rate`, `shapeN.offset`, `shapeN.depth` | | | §6a |
| `arp.gate`, `arp.swing`, `arp.evolve`, `arp.pattern`, `arp.xfade`, `arp.keyLevel`, `arp.seqLevel` | | | with `features.arp` (§4b) |

`sk.pitch` and `sk.level` come with `modSlots`; `sk.a4` and `sk.pan` are always
there (§3).

**Pan** follows shared sources (a Global LFO, the mod wheel, a Bar shape) at
the output, so the synth's own effects move with the notes. What is a voice's
own (velocity, key, random, a Per Voice LFO, its automation) moves that voice
alone, before `processGlobal`: each note has its own place, and the effects
hear it there. The two add up with the knob. One limit: a side the knob or a
shared source has turned down can be raised again by at most 6 dB, so in a part
panned past about ±67% a voice can't come all the way back, and in one
panned hard over it stays on that side. A synth that makes its sound in
`processGlobal` gets only the shared part.

`sk.ageSpan` (1–32 beats, integer, default 4; not modulatable), also added
with `modSlots`, sets the span of `note.age`.

**Where modulation applies.** Voices see their own modulated values through
`ctx.get()`. `processGlobal`, `processEvents` (`ctx.get`) and the master level
see *global* modulation: routes are evaluated with per-voice sources counting
as 0, and aftertouch as channel pressure. Values update once per control block
(32 samples). Use `ctx.ramp(p)` for anything that would zipper, such as
amplitude.

**Modulating LFOs and shapes.** `lfoN.rate/phase/depth` and
`shapeN.rate/offset/depth` follow the matrix like any other destination. They
see the sources already computed this block (envelopes, velocity, mod wheel,
custom sources, and so on) and the previous block's value of any LFO or shape
computed later. LFOs are computed before shapes, in order, so an LFO driven by a
shape follows it a block (32 samples) behind; per voice, that's the voice's own
shape.

A Global LFO is one wave shared by every voice, so per-voice sources can't
move its Rate or Phase. They can set its **Depth**: when a route from a
per-voice source (velocity, key, random, a Note-triggered shape, a Per Voice
LFO, …) reaches `lfoN.depth`, each voice scales the shared wave by its own
Depth, and the LFO counts as per voice for routes from it. The same holds for
global shapes (triggered by First Note, Bar, Beat, Free or Manual): only
global sources move their Rate, Offset and Depth.

**Custom sources:**

```cpp
ModSource phraseStep;
void defineModSources(ModSourceBuilder& b) override {
  phraseStep = b.add("phrase.step").name("Phrase Step").perVoice();  // .bipolar() for -1…1
}
// in a voice:       ctx.setSource(synth.phraseStep, value);   (used from the next block)
// in processEvents / processGlobal:  ctx.setSource(synth.phraseStep, value);  (global value)
```

Custom source IDs can't reuse the kit's (including `release.vel` and `cc.N`). Custom sources show up in the matrix, in custom widgets (`ctx.onMeter`) and
on a synth's own page (`sk.onMeter`, §9a) like the built-in ones; a global
source set in `processGlobal` makes a good gauge, and its meter keeps moving
with nothing playing. A per-voice source that a voice hasn't set uses the
global value.

**Reading modulation directly.** In a voice, `ctx.lfo(n)`, `ctx.shape(n)` and
`ctx.source(src)` give this voice's values. In `processGlobal`, `ctx.lfo(n)`
and `ctx.shape(n)` give the global ones. This is for logic that doesn't fit the
matrix.

**Standard LFOs** (`standardLfos: 2` adds `lfo1`, `lfo2`):

| Param | Values (choices in index order) | Default | |
|---|---|---|---|
| `lfoN.shape` | 0 Sine, 1 Triangle, 2 Saw Up, 3 Saw Down, 4 Square, 5 S&H, 6 Drift (smooth random) | Sine | |
| `lfoN.rate` | 0.01–40 Hz, modulatable | 2 Hz | used when `sync` is off |
| `lfoN.sync` | toggle | off | lock to the beat, at `division` |
| `lfoN.division` | 0 8 bars, 1 4 bars, 2 2 bars, 3 1 bar, 4 1/2, 5 1/4., 6 1/4, 7 1/4T, 8 1/8., 9 1/8, 10 1/8T, 11 1/16, 12 1/16T, 13 1/32 | 6 (1/4) | one LFO cycle. A synced global LFO's phase comes from the song position, so it lines up with the bar whenever notes start. |
| `lfoN.mode` | 0 Global (one LFO shared by all voices), 1 Per Voice (restarts with each note) | Global | |
| `lfoN.phase` | 0…1, modulatable | 0 | phase offset / start phase |
| `lfoN.depth` | 0…1, modulatable | 1 | output scale |
| `lfoN.fade` | 0…10 s | 0 | per-voice fade-in after each note (classic delayed vibrato) |

Bar lengths follow the time signature; `.` is dotted and `T` triplet.

The patch stores routes as `"mod": [{ "src", "dst", "amt", "via"? }]`.
Unknown sources and non-modulatable destinations are dropped with a warning.

## 6a. Shapes: drawn, tempo-locked modulation

A shape is a curve you draw (points with adjustable curvature, or steps),
like an automation lane, that a note or the bar line plays back. It's a mod
source, so it can drive anything the matrix reaches. Example: an organ
"pedal pump" curve, one bar long, restarting with each new phrase and
pushing voice level and brightness (the example synth's *Pedal Pump* preset).

`features.shapes: 4` adds `shape1`…`shape4`. Raising the count later is safe
for existing patches and projects; lowering it isn't (patches using the
removed shapes lose them). Each shape has these parameters, so they're
automatable, and rate, offset and depth are modulatable too:

| Param | Values (choices in index order) | Default |
|---|---|---|
| `shapeN.length` | 0 16 bars, 1 8 bars, 2 4 bars, 3 2 bars, 4 1 bar, 5 1/2, 6 1/4., 7 1/4, 8 1/4T, 9 1/8, 10 1/8T, 11 1/16; used when `sync` is on | 4 (1 bar) |
| `shapeN.sync` | toggle; off: the length is `time` instead | on |
| `shapeN.time` | 0.01–30 s | 1 s |
| `shapeN.trigger` | 0 **Note** (per voice), 1 **First Note** (global, restarts when a note starts with no other key held), 2 **Bar**, 3 **Beat** (restarts every bar or beat), 4 **Free** (runs continuously, locked to song position), 5 **Manual** (only `ctx.trigger`) | Note |
| `shapeN.start` | 0 Immediately, 1 Next 1/16, 2 Next 1/8, 3 Next 1/4, 4 Next Bar (waits before starting; for Note, First Note and Manual) | Immediately |
| `shapeN.loop` | 0 **Once** (holds the end), 1 **Loop**, 2 **While Held** (loops while the key is down, then finishes the cycle), 3 **Ping-Pong**, 4 **Release** (plays to the curve's release point and holds there, then plays the tail on key up) | Once |
| `shapeN.rate` | playback speed, 0.25–4×, modulatable | 1 |
| `shapeN.offset` | phase offset 0…1, modulatable | 0 |
| `shapeN.depth` | output scale 0…1, modulatable | 1 |
| `shapeN.smooth` | slew 0…1, for softening steps | 0 |
| `shapeN.keyLow`, `shapeN.keyHigh` | 0–127: which keys may trigger it (Note and First Note) | 0, 127 |
| `shapeN.velLow`, `shapeN.velHigh` | 1–127: which velocities may trigger it | 1, 127 |
| `shapeN.curve` | 1–8: which stored curve plays (so curve changes can be automated) | 1 |

- The curves are stored in the patch under `"shapes"`, one entry per shape:
  ```json
  "shapes": [ { "curves": [ { "points": [[0, 0, 0, 0,  0.2, 0, 0, 0, 0], [0.5, 1, 0, 1], [1, 0, 0, 0,  0, 0, -0.1, 0.3, 1]], "release": 0.5 } ] } ]
  ```
  Each point is `[x 0…1, y 0…1, curvature, step, outX, outY, inX, inY, corner]`:
  - **Handles** (`outX, outY` / `inX, inY`) are offsets from the point. The out
    handle shapes the segment after the point, and the in handle the one
    before it. A segment with a handle at either end is a cubic Bezier. Each
    handle reaches at most half the segment's width, so a curve can never bend
    back in time. `corner` 1 means the two handles move independently in the
    editor. A handle that reaches outside heights 0…1 still plays as saved.
  - **Step** holds the point's level until the next point.
  - Points with only the first four entries use the older **curvature** model
    (−1…1 bends the segment that starts at the point). They still load and play
    unchanged; the editor converts a curve to handles, the closest fit, the
    first time it's edited.

  Curves always span 0…1 (missing ends are added) and hold up to 64 points.
- The editor is `{ "kit": "shape1" }` in the layout (how it's used: PAGE.md
  §10).
- `processEvents` can start a shape itself: `ctx.trigger(n)` restarts shape `n`
  (1-based) now, for its global instance and every held voice. This is the way
  to decide in code which notes fire it.

## 7. Tempo

`ctx.transport()` → `Transport { bpm, playing, beat, barStart, timeSigNum,
timeSigDen, source }`, plus `beatsPerBar()`, `secondsPerBeat()` and
`seconds(s)`. Every synth gets a tempo wherever it runs, so tempo-locked code
is written once:

| `source` (`sk::TempoSource`) | Where the tempo comes from |
|---|---|
| `Daw` | the plugin's host: its tempo, time signature and play position |
| `Browser` | the page's tempo controls (Play, BPM and time signature, in the host bar or wherever the page put them) |
| `MidiClock` | the page following incoming MIDI clock (choose *MIDI clock* next to the time signature): start, stop, continue and song position are followed, and tempo is measured from the clock |
| `Offline` | the render tool: the scenario's `transport`, else the patch's tempo |
| `Own` | nothing gives a tempo (a host without a play head): the kit's own clock, at the patch's tempo if it has one, else the last one it had |

`beat` keeps advancing when the transport is stopped (§4a). A synth that
behaves differently in a DAW (say, a pattern that should follow the song
there but keep its own pace in the browser) can check `source == Daw`.

**Tempo in patches.** With `"tempoInPatch": true` in `synth.json`'s
features, the browser's tempo and time signature are part of the sound: saved
in the patch (`"tempo"`, §5), restored when it loads, and changing them marks
the patch edited. In a DAW the song's tempo rules; the patch's tempo is kept
with it, and used only when the host gives none (`Own`).

**Metronome.** The kit has one, for playing in time: clicks on the meter's
beats while the transport plays (each quarter in x/4, each eighth in x/8),
the bar's first beat accented, made in the engine so they land on the beat to
the sample. It isn't part of any sound or synth: nothing in a patch, nothing
to write in a synth. `sk::MetronomeSettings { on, sound, volumeDb, accent }`
(`#include <synthkit/metronome.h>`; sounds `sk::kMetronomeSounds`: Click,
Woodblock, Beep, Hi-hat; volume −40…0 dB, default −6) is set by the adapter on
whatever makes the output, `Engine::setMetronome` or `Multi::setMetronome`
(any thread; a Multi's parts never click). The click is added after the
master and the level meters and before the safety limiter, so it can't clip
and the meters show the sound alone. The page's controls for it are in
PAGE.md §9. `setClickOutput(left, right)` on the same object keeps the click
out of the sound, in buffers of its own: the browser plays it that way, so a
recording doesn't have it (and it isn't limited with the sound there). A render scenario turns it on with `"metronome"` (§10).

Synced values use `sk::Division`: `Division::Whole`, `Half`, `Quarter`,
`Eighth`, `Sixteenth`, `ThirtySecond` and `Bar`, with `.triplet()` and
`.dotted()`. `d.length(transport)` gives beats. `Division::parse("1/8T", d)`
and `d.name()` convert to and from text: `"1/4"`, `"1/8T"` (triplet),
`"1/4."` (dotted), `"1 bar"` / `"2 bars"` (case and spaces ignored);
`parse` returns false for anything else. These are the same names the
`lfoN.division` and `shapeN.length` choices use.

## 8. DSP building blocks

All in `sk::dsp` (`#include <synthkit/synth.h>` brings them in), header-only,
allocation-free after `prepare`. A block that depends on the sample rate has
`prepare(sampleRate)` (call it from the voice's or synth's `prepare`), and
each processes one sample per call.

| Block | How to use it |
|---|---|
| `Osc` | `setWave(Osc::Wave::Sine / Saw / Square / Triangle)`, `setFreq(hz)` (per block is fine), `setPulseWidth(0.02…0.98)` for Square, `next()` per sample, `reset(phase)`, `phase()`. Band-limited (PolyBLEP/BLAMP): aliasing ≤ −46 dBc at 3 kHz. |
| `Noise` | `white()`, `pink()`; `seed(n)` it from `rng()` so voices differ |
| `Svf` | `setMode(Svf::Mode::LowPass / HighPass / BandPass / Notch)`, `set(hz, res 0…1)` (per sample is fine; res 1 ≈ Q 20), `process(x)`, `reset()`. Stable under fast modulation. |
| `Ladder` | 4-pole low-pass: `set(hz, res 0…1, drive = 1)`, `process(x)`, `reset()`; self-oscillates at res 1 |
| `OnePole` | `set(hz)`, then `lowpass(x)` or `highpass(x)`; `reset()`. Tone controls, DC blocking. |
| `Adsr` | `set(attack s, decay s, sustain 0…1, release s)`, `gate(true/false)`, `next()` per sample, `level()`, `idle()`, `stage()`, `reset()`. Linear attack from the current level (no clicks on retrigger); decay and release exponential (straight lines in dB). The kit's `envN` already cover the usual case. |
| `Lfo` | `setShape(Lfo::Shape::Sine / Triangle / Saw / Square / SampleHold)`, `setRate(hz)` + `advance(samples)`, or `syncTo(beat, periodBeats, offset)`; `value()` (or `value(rng)` for S&H), `phase()`, `reset(phase)` |
| `Smoother` | `prepare(sampleRate, ms)`, `setTime(ms)`, `setTarget(v)`, `next()` per sample or `advance(n)` per block, `reset(v)`, `value()`, `target()` |
| `FxSwitch` | an effect's on/off without a click (below): `prepare(sampleRate, fadeMs = 10)` (starts on), `set(on)` once per block, `active()` (run the effect: on, or still fading), `next()` per sample (the gain for what the effect adds: exactly 1 when on), `skip(frames)` (advance a block the effect didn't run), `stopped()` (true once, after it has faded out: clear the effect's memory), `on()`, `gain()`, `reset(on)` |
| `Delay` | `prepare(sampleRate, maxSeconds)`, `write(x)` once per sample, `read(samplesAgo)` or `readSeconds(s)` (fractional, cubic interpolation), `reset()` |
| `Rng` | `Rng(seed)` / `seed(n)`; `uniform()` [0, 1), `uniform(a, b)`, `bipolar()` [−1, 1), `integer(lo, hi)` inclusive, `chance(p)`, `normal()`, `pick({w0, w1, …})` → index by weight |
| `Limiter` | the kit already applies one before output |

Helpers: `mtof(note, a4 = 440)`, `ftom(hz)`, `dbToGain(db)`, `gainToDb(g)`,
`lerp(a, b, t)`, `clamp(x, lo, hi)`, `softclip(x)` (bounded to ±1),
`panGains(p −1…1, l, r)` (equal power), `hashSeed(a, b, c)` (mix numbers into
a seed for `Rng`), `flushDenormal(x)`, `kPi`, `kTwoPi`.

A reverb (`dsp::Reverb`) is in §8b and an EQ (`dsp::Eq`) in §8c. New blocks are added to the kit when a
second synth needs them; until then they live in the synth repo.

**Effects: power and the A/B bypass.** Two kinds of switch take a synth's
effects (delay, reverb, chorus: what's added to the sound, as opposed to the
sound itself) out:

- **Power, per effect, saved.** A toggle parameter of the synth's own
  (Basic's `delay.on`, `reverb.on`, default on), named as a panel's `power`
  in `layout.json` (§9): the panel gets a ⏻ before its title and its controls
  grey out while it's off. It's in the patch, undoable and automatable like
  any parameter.
- **The A/B bypass, everything, not saved.** *Bypass FX* in the page's header
  (and the plugin's window) turns every effect off while you listen, to
  compare the sound dry: `ctx.fxBypassed()` in `GlobalContext` is true while
  it's on. It isn't a parameter: not in patches, not an undo step, not
  automatable, and it starts off (the plugin also turns it off when its
  window closes, so a sound is never left dry by accident). In a multi it
  covers every part, the shared Room and the multi's EQ (§5b). Adapters set it with
  `Engine::setFxBypass(on)` / `Multi::setFxBypass(on)`; a render scenario
  with an `fxBypass` event (§10).

The kit can't tell which of a synth's processing is an effect (a reed
organ's bellows and lid are in `processGlobal` too, and they're its sound),
so the synth follows both: `dsp::FxSwitch` per effect, set from the two.
Off and faded out, skip the effect's processing; that's where the saving
is (Basic renders about six times faster with its delay and reverb off).

```cpp
dsp::FxSwitch delayFx;                       // prepare: delayFx.prepare(sr);
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  delayFx.set(ctx.on(delayOn) && !ctx.fxBypassed());
  if (delayFx.stopped()) { dl.reset(); dr.reset(); }   // faded out: turned on again, it starts clean
  if (delayFx.active())
    for (int i = 0; i < io.frames; ++i) {
      const float w = mix * delayFx.next();  // a send effect: fade what it adds
      …                                      // an insert: out = dry + (wet - dry) * next()
    }
}
```

At full on, `next()` is exactly 1, so adding a switch changes nothing in how
the effect sounds. A reverb (`dsp::Reverb`) that's switched off should stop
being fed and fade out (it then rings out unheard and goes idle by itself).

## 8a. Web Audio blocks

Synths often start as a browser sketch built from Web Audio nodes. The blocks
in `sk::wa` compute what those nodes compute, **sample for sample**, so a port
is a translation that can be checked against the sketch by comparing renders,
not a re-voicing by ear. They come with `<synthkit/synth.h>`.

| Block | Web Audio node | How to use it |
|---|---|---|
| `wa::BiquadFilter` | `BiquadFilterNode` | `prepare(sr)`, `setType(Type::Lowpass / Highpass / Bandpass / Lowshelf / Highshelf / Peaking / Notch / Allpass)`, `set(frequency, Q, gainDb = 0, detuneCents = 0)` (cheap to call every sample; recomputes only on change), `process(x)`, `flush()` once per block, `magnitude(hz)` / `phase(hz)` (`getFrequencyResponse`). Q is in dB for lowpass and highpass, as in Web Audio. One per channel. |
| `wa::DynamicsCompressor` | `DynamicsCompressorNode` | `prepare(sr)`, `set(thresholdDb, kneeDb, ratio, attack, release)` (defaults −24, 30, 12, 0.003, 0.25), `process(l, r)` in place (stereo, linked), `reduction()` (dB), `latency()` (the browsers' 6 ms look-ahead). |
| `wa::Convolver` | `ConvolverNode` | `setImpulse(channels, numChannels 1–2, length, irSampleRate, normalize = true)` (**allocates**: call it in `prepare` or before audio starts), then `process(l, r)` or `processMono(in, l, r)`. `shareImpulse(other)` uses another convolver's response, shared rather than copied (it's read-only), with state of its own: many convolvers of one response cost one `setImpulse` and one response's memory (also **allocates**). Zero latency, Web Audio's normalisation and channel routing. Costs a 64-tap direct head per sample plus FFT partitions (real FFTs, half spectra); the most work in one sample is one forward and one inverse 8192-point real FFT per channel. |
| `wa::PeriodicWave`, `wa::Oscillator` | `createPeriodicWave`, `OscillatorNode` | `wave.build(sr, real, imag, count, disableNormalization = false)` or `wave.build(sr, PeriodicWave::Basic::Sawtooth)` (**allocates**; one wave can feed many oscillators). `osc.prepare(sr)`, `osc.setWave(&wave)`, `osc.reset(phase0to1)`, `osc.next(hz)` per sample, with detune folded in: `hz * exp2(cents / 1200)`. |
| `wa::WaveShaper` | `WaveShaperNode` | `setCurve(curve, n)` (copies; **allocates**), `setOversample(Oversample::None / X2 / X4)`, `process(x)`. Oversampling uses the browsers' filters, so it has their latency (128 / 192 samples at 2× / 4×). |
| `wa::StereoPanner` | `StereoPannerNode` | `StereoPanner::process(pan, l, r)` (stereo input) or `processMono(pan, in, l, r)`. |
| `wa::Delay` | `DelayNode` | `prepare(sr, maxSeconds)`, `process(x, delaySeconds)` (write, then read; linear interpolation). |
| `wa::Param` | `AudioParam` | `Param p(default, min, max)`; `setValueAtTime`, `linearRampToValueAtTime`, `exponentialRampToValueAtTime`, `setTargetAtTime`, `setValueCurveAtTime(curve, n, t, duration)`, `cancelScheduledValues`, `cancelAndHoldAtTime`, `setValue(v)`; `valueAt(t)` per sample (times only move forward) or `fill(t0, dt, out, n)`. Times are seconds on the synth's own clock (keep a `double now` the way the sketch used `ctx.currentTime`). Room for 32 events and 256 curve points; `reserve(events, points)` in `prepare` for more. A full Param refuses an event (returns false) instead of allocating. |

Porting a node graph:

- **Gain, ConstantSource, connections into AudioParams** are just arithmetic:
  a gain node is a multiply, a `ConstantSourceNode` is a `wa::Param`, and a
  connection into a param adds to its value (`osc.next(freq * exp2((detune +
  wind) / 1200))`).
- **Per voice or global.** A node created per note becomes a member of the
  voice; one shared by all notes goes in the synth and runs in
  `processGlobal`. A node's channel count carries over: process each channel
  through its own block (biquads, shapers, delays), or use the stereo calls.
- **Where it can differ.** The browser renders in blocks of 128 and reads
  k-rate values once per block; these blocks read whatever you pass, when you
  pass it. Pass values per sample for a-rate behaviour, or hold them for 128
  samples where a sketch relied on k-rate timing. Chromium's x86 code steps
  ramps in single precision, so a *modulated* `DelayNode` agrees to about
  −58 dB rather than exactly.
- **Checking a port.** Render the sketch's graph in an `OfflineAudioContext`
  and the port with the same input, and compare. synthkit does this for every
  block (`tests/webaudio/parity.json`, checked in CI against Chromium):

  ```
  ./build/synthkit_wa_parity tests/webaudio/parity.json build/wa
  node web/test/webaudio-parity.cjs tests/webaudio/parity.json build/wa
  ```

  The two scripts are a template for a synth's own comparison with its sketch.

## 8b. Reverb

`sk::dsp::Reverb` (in `synthkit/reverb.h`, brought in by `synth.h`) is a
generated hybrid reverb, first built for 10d6/piano (its `docs/MODEL.md`,
Space, has the design and measurements). Each space's **early reflections**
are an impulse response (a shoebox room's image sources, built in `prepare`,
played by `wa::Convolver`); its **tail** is a 16-line feedback delay network,
so decay, size and damping are continuous.

| Space (`kReverbSpaces[i]`) | Shoebox | RT60 | Early part |
|---|---|---|---|
| 0 Room | 6 × 5 × 3 m | 0.6 s | 60 ms |
| 1 Chamber | 10 × 8 × 5 m | 1.3 s | 90 ms |
| 2 Hall | 32 × 20 × 14 m | 2.2 s | 140 ms |
| 3 Cathedral | 60 × 24 × 28 m | 5.0 s | 220 ms |
| 4 Plate | none | 2.4 s | a 12 ms bright burst |

```cpp
dsp::Reverb reverb;                       // in the synth: one, after the voices
float revL[32], revR[32], wetL[32], wetR[32];

void prepare(const PrepareInfo& info) override {
  reverb.prepare(info.sampleRate);        // allocates: here only (optional 2nd argument below)
}
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  Ramp mix = ctx.ramp(room);              // 0…100 %
  const int n = std::min(io.frames, 32);
  bool on = false;
  for (int i = 0; i < n; ++i) { revL[i] = io.left[i]; revR[i] = io.right[i]; on = on || mix.at(i) > 0; }
  dsp::Reverb::Settings st{ctx.choice(space), decay, size, damping, predelayMs,
                           earlyDb, lowCutHz, highCutHz, on};
  reverb.process(st, revL, revR, wetL, wetR, n);   // writes the wet signal, unscaled by the mix
  for (int i = 0; i < n; ++i) {
    io.left[i] += mix.at(i) * 0.01f * kWet * wetL[i];
    io.right[i] += mix.at(i) * 0.01f * kWet * wetR[i];
  }
}
```

- **`prepare(sampleRate, weightHz = 800)`** gets every space ready. The spaces are
  levelled to the same energy for an impulse weighted by a one-pole low-pass at
  `weightHz` (about the instrument's spectrum), so they sound about as loud as
  each other at the same mix. The level is yours to set (`kWet` above: the
  piano's is 0.1062).
- **The spaces are built once per process** for each (`sampleRate`,
  `weightHz`) and shared by every `Reverb` (natively behind a mutex, as hosts
  prepare plugin instances on their own threads): the early reflections'
  responses, the levelled tails and their gains are read-only once built, and
  each reverb keeps only its own delay lines and convolver state. The first
  prepare at a rate builds them (about 40 ms natively at 48 kHz); every later
  one takes about 1 ms. So a multi of eight parts that each have a reverb, plus
  the bus, costs one reverb's build, not nine. Builds stay for the life of the
  process (one per sample rate in use, a few MB). Renders are bit for bit what
  they were when each reverb built its own.
- **`Settings`**: `type` (the space), `decay` (× its RT60s), `size` (× its
  delays, 0.5-2, gliding over 150 ms; the RT60 stays), `damping` (0-100: the
  treble RT60 moves by 2^((50 − d)/30) from the space's own), `predelayMs`
  (0-200), `earlyDb` (the reflections' level), `lowCutHz` and `highCutHz`
  (Butterworth filters on the wet signal), and `on` (the mix is above 0
  somewhere in the block).
- **`process`** takes up to 32 frames (a control block). It returns false and
  writes silence once every space has rung out with `on` false, so a reverb at
  mix 0 costs nothing. Changing `type` fades the input over to the new space in
  10 ms while the old one rings out.
- **Cost**: about 2.6 % of a native core for one space; two while one rings out.
- **In a multi**, the kit has one of these as the shared bus, and a synth with
  its own room hands its feed to it instead (§5b, *The shared bus*).

## 8c. EQ

`sk::dsp::Eq` (in `synthkit/dsp/eq.h`, brought in by `synth.h`) is a stereo
parametric EQ: a **high-pass** and a **low-pass** (Butterworth, 12, 24 or
48 dB/oct) and three **bells** (frequency, gain ±18 dB, Q 0.3–12). Every
stage is a zero-delay-feedback state-variable filter, so it stays clean while
its settings move (turn it, automate it, modulate it); new settings glide over
about 20 ms. It doesn't allocate and is cheap (eleven filters at most, per
channel). The multi has one on its whole mix (§5b); Basic has one as a panel.

```cpp
dsp::Eq eq;                               // prepare: eq.prepare(sr);
dsp::FxSwitch eqFx;                       // its power and the A/B bypass (§8, Effects)
float dryL[kControlBlock], dryR[kControlBlock];
void processGlobal(GlobalContext& ctx, Buffer& io) override {
  eqFx.set(ctx.on(eqOn) && !ctx.fxBypassed());
  if (eqFx.stopped()) eq.reset();
  if (!eqFx.active()) return;
  dsp::Eq::Settings st;
  st.lowCutHz = ctx.get(eqHp);            st.lowCutSlope = ctx.choice(eqHpSlope);
  st.highCutHz = ctx.get(eqLp);           st.highCutSlope = ctx.choice(eqLpSlope);
  for (int k = 0; k < dsp::kEqBands; ++k) st.band[k] = {ctx.get(eqFreq[k]), ctx.get(eqGain[k]), ctx.get(eqQ[k])};
  std::copy(io.left, io.left + io.frames, dryL);   // an insert: fade between dry and EQ'd
  std::copy(io.right, io.right + io.frames, dryR);
  eq.process(st, io.left, io.right, io.frames);     // in place
  for (int i = 0; i < io.frames; ++i) {
    const float g = eqFx.next();
    io.left[i] = dryL[i] + (io.left[i] - dryL[i]) * g;
    io.right[i] = dryR[i] + (io.right[i] - dryR[i]) * g;
  }
}
```

- **`Settings`**: `lowCutHz` (the high-pass, 20–5000; at `kEqLowCutOff`, 20,
  it's off), `lowCutSlope`, `highCutHz` (the low-pass, 100–20000; at
  `kEqHighCutOff`, 20000, it's off), `highCutSlope` (0 = 12, 1 = 24, 2 = 48
  dB/oct; `kEqSlopeNames`), and `band[kEqBands]`, each `{freqHz, gainDb, q}`.
  A bell at 0 dB passes the sound exactly, so at its defaults the EQ changes
  nothing. Out-of-range or non-finite values are limited (`Eq::sanitize`).
- **`process(settings, left, right, frames)`** works in place, any number of
  frames. `reset()` clears the filters' memory; `current()` is where the
  settings have glided to.
- **`Eq::responseDb(settings, hz, sampleRate)`** is its response once settled:
  what the page's curve draws, and what a render measures.

**Its parameters and panel.** A synth declares its own parameters (they're
its patch's) and shows them with the kit's `eq` control (§9), which draws the
response curve with a point per band, over the output's spectrum (PAGE.md
§10). The control finds the parameters by a prefix
and these names: `<prefix>on` (the panel's `power`), `hp`, `hp.slope`
(choices: the three slopes), `lp`, `lp.slope`, and per band `low`, `mid`,
`high`: `.freq`, `.gain` (dB), `.q`. Any it leaves out aren't shown. Basic's:

```cpp
eqOn = b.add("eq.on").name("EQ On").toggle().def(0).group("EQ");   // off: old patches sound the same
eqHp = b.add("eq.hp").name("EQ High-pass").range(20, 5000).log().def(20).unit("Hz").group("EQ");
eqHpSlope = b.add("eq.hp.slope").name("EQ High-pass Slope").choices(slopes).def(1).group("EQ");
// … eq.lp, eq.lp.slope, eq.low.freq / .gain / .q, eq.mid.…, eq.high.…
```

```json
{ "title": "EQ", "power": "eq.on", "wide": true, "controls": [{ "type": "eq", "prefix": "eq." }] }
```

## 9. UI layout

`ui/layout.json` arranges the synth's panels on the kit's page (PAGE.md). It's
optional: without it, the kit builds one section per parameter `group`,
followed by the voicing, envelope and modulation panels (a synth with both
LFOs and shapes gets them in two tabs).

Above the panels the page has a row (the **rack**) with the voice's name,
meter, level, pan, tune, transpose, scale, interval, counter and echo; in a
multi, each voice has a tab with its own row (PAGE.md §4, §5). These are kit
parameters (§3), so a synth's layout leaves them out.

```json
{
  "theme": { "accent": "#2457d6" },
  "sections": [
    { "title": "Oscillator", "controls": [
      { "param": "wave", "label": "Wave" },
      { "param": "drive", "type": "slider" }
    ]},
    { "title": "Filter", "controls": [
      { "param": "cutoff", "size": "large" },
      { "param": "reso", "label": "Resonance" },
      { "type": "xy", "params": ["cutoff", "reso"] }
    ]},
    { "kit": "env1" }, { "kit": "env2", "title": "Filter envelope" },
    { "kit": "voices" }
  ],
  "keyboard": true
}
```

| Top-level field | |
|---|---|
| `sections` | the panels, in order (below) |
| `theme` | `{ "accent": "#rrggbb" }`: the controls' colour (dark mode derives a lighter shade) |
| `keyboard` | `false` leaves out the on-screen keyboard and computer-key playing (default `true`); `{ "controllers": false }` keeps the keyboard but leaves out its pedals and knobs (PAGE.md §8) |
| `paramInfo` | info text per parameter ID (below) |
| `enabledWhen` | when each parameter's controls are greyed out, per parameter ID (below) |
| `voiceStrip` | `false` leaves out the rack (above) and shows the Output panel instead; only for a synth without `features.multi` (default `true`) |

| Control field | |
|---|---|
| `param` | parameter ID |
| `type` | `knob` (floats, default), `slider`, `segmented` (choices with up to 4 options, default), `menu` (longer choices), `toggle` (toggles, default), `xy` (with `params: [x, y]`), `eq` (the EQ's curve and knobs, with `prefix`, default `"eq."`: §8c; no `param`), or a custom widget name |
| `label` | text under the control (default: the parameter's name) |
| `size` | `small` or `large` knob |
| `info` | text for an ⓘ icon beside the label (also on `xy`) |
| `enabledWhen` | when this control is greyed out (below); wins over the parameter's own rule |

| Section field | |
|---|---|
| `title`, `controls` | a panel of controls |
| `kit` | a ready-made panel: `env1`, `env2`, … (with a live envelope drawing), `lfo1`, … (with a live preview), `shape1`, … (the curve editor, §6a), `modMatrix`, `scale` (the scale editor, always open, §4c), `voices` ("Voicing": mode, glide, unison, bend range, half pedal), `master` (the Output panel: level, pan, transpose, scale, key, interval, counter, A4, echo; only with `"voiceStrip": false`, as the rack has them), and with `features.arp`: `arp` (type, then the arpeggiator's or sequencer's own controls), `arpPattern` (the piano roll, for whichever type is on), `arpEnv` and `arpPhrase` (the note and phrase envelopes, §4b) |
| `wide` | `true` makes the panel take a full row |
| `info` | text for an ⓘ icon beside the panel's title (kit panels too) |
| `collapsed` | makes the panel fold at its title: `true` starts folded, `false` starts open |
| `reset` | `false` leaves out the panel's ↺ reset button (below) |
| `advanced` | parameter IDs of the panel's controls that stay out of sight until its **Advanced** switch is on (below); kit panels too |
| `power` | a toggle parameter that turns the panel's effect on and off (§8, *Effects*): a ⏻ before the title, and the panel's controls grey out while it's off. The parameter counts as placed (not in *More*), and the panel's ↺ covers it |
| `id` | keeps the page's memory of the panel (folded, Advanced) across a rename of its `title` |

**Grouping panels.** Besides panels, `sections` (and the lists inside these)
can hold:

```json
{ "tabs": [
    { "title": "LFOs",   "sections": [ { "kit": "lfo1" }, { "kit": "lfo2" } ] },
    { "title": "Shapes", "sections": [ { "kit": "shape1" }, { "kit": "shape2" } ] }
] },
{ "accordion": [ { "kit": "voices", "collapsed": true }, { "kit": "env2" } ], "single": true }
```

- `tabs`: a full-width row of tabs; only the chosen tab's sections show. Each
  tab needs a `title` and `sections` (any sections, including more tabs). A tab
  whose sections all turn out empty (kit panels the synth doesn't enable) is
  left out. Optional `title` on the group names it for screen readers.
- `accordion`: panels stacked in one column, each folding at its title (open
  unless the panel says `"collapsed": true`). `"single": true` keeps one open
  at a time; `"wide": true` gives it a full row. It holds panels only.
- The page remembers, per synth, which tab was chosen and which panels were
  folded. A panel is known by its `title` (or `kit`), a tab group by its tab
  titles; give either an `id` to keep that memory across a rename.

**Parameters the layout doesn't mention** (other than kit and hidden ones) get
a "More" panel, so nothing is unreachable. Mistakes in the layout (unknown
parameter IDs or control types, malformed tabs) show as warnings when the
page opens.

**Info for any parameter** (`paramInfo`): a top-level map from parameter ID
to text, shown wherever that parameter's control appears, including in kit
panels and "More". A control's own `info` wins. Info text is plain text (line
breaks are kept).

```json
"paramInfo": { "sk.a4": "Concert pitch: the frequency of the A above middle C." }
```

**Greying out controls.** A control is dimmed while its parameter has no
effect, but stays adjustable, and hovering its label says why. The kit does
this for its own parameters (Glide in Poly mode, say). A synth says when its
own parameters do nothing with `enabledWhen`, top-level (per parameter ID, for
every control showing it, kit panels included) or on one control:

```json
"enabledWhen": {
  "osc2.detune": { "param": "osc2.on" },
  "pw":          { "param": "wave", "is": "Square" },
  "fm.ratio":    { "when": { "param": "fm.amount", "above": 0 }, "why": "Turn up FM Amount to hear this." },
  "glide":       true
}
```

| Condition | Enabled when |
|---|---|
| `{ "param": id }` | the parameter is on (a toggle, or any value but 0) |
| `{ "param": id, "is": v }` | it equals `v`; also `isNot`, `in: [..]`, `notIn: [..]` (choices by index or by name), `above`, `below` |
| `[ … ]` or `{ "all": [ … ] }`, `{ "any": [ … ] }`, `{ "not": … }` | combinations |
| `true` / `false` | always / never |
| `{ "when": cond, "why": text }` | `cond`, with `text` shown on hover while greyed out |

An entry for a kit parameter replaces the kit's rule (`true` keeps it always
enabled). For logic that doesn't fit, `ui/custom.js` can give a rule in code
(`register(sk)` gets `sk.enabledWhen(id, (get) => bool, why)`; `null`
removes a rule), and so can a synth's own page (§9a). Widgets and pages
follow a parameter's state with `enabled(id)` and `onEnabled(id, fn)`, to
grey out their own drawing.

**Undo and redo** cover everything saved in a patch (PAGE.md §7). A control
drag is one step; a page wraps its own drags in `sk.gesture`, and groups
several changes into one step with `sk.batch` (§9a).

**Reset buttons.** Every panel built from the layout (kit panels included)
has a ↺ that puts its controls back to the loaded preset, or to the defaults
(PAGE.md §6). `"reset": false` on a section leaves it out. The saved and
default values come from a second, silent copy of the synth, so they are
exactly what loading the preset gives (`migratePatch` included).

**Advanced controls.** A panel can keep some of its controls out of the way
for people who don't need them. `"advanced"` lists them, by parameter ID; it
works on kit panels too, which have no control list in the layout:

```json
{ "title": "Filter", "controls": [ … ], "advanced": ["filter.drive", "filter.keytrack"] },
{ "kit": "voices", "advanced": ["unisonDetune", "unisonSpread", "bendRange", "sk.halfPedal"] }
```

A panel with a list gets an **Advanced** switch in its title; one without
shows every control (how the switch behaves: PAGE.md §6). A control with two
parameters (`xy`, a widget with `params`) moves if any of them is listed.
Listing something that isn't a control in that panel, or the panel's `power`,
is a layout warning, as is a list that takes every control in the panel. Kit
parameters a synth doesn't have (`glide` without voice modes, say) are skipped
quietly, as in `controls`.

**Custom widgets** (`ui/custom.js`): a plain script with no imports that
defines `register`:

```js
export function register(sk) {
  sk.widget("phraseView", (el, ctx) => {
    ctx.onParam("density", (v) => { /* redraw; also called once immediately */ });
    ctx.onCustom("keys", (table) => { /* custom state (§5a) as JSON */ });
    // ctx.spec                     this control's entry in layout.json
    // ctx.get(id), ctx.set(id, value), ctx.format(id, value), ctx.param(id)
    // ctx.custom(id), ctx.setCustom(id, json)
    // ctx.noteOn(note, vel), ctx.noteOff(note, vel?)   vel 1–127; noteOff's is the key-up velocity (default 64)
    // ctx.onMeter(sourceId, fn)    live value of any mod source (~30 times a second, playing or not)
    // ctx.enabled(id), ctx.onEnabled(id, fn)   whether a parameter is greyed out (above)
    // ctx.send(messageId, ...values), ctx.onMessage(messageId, fn, opts?)   messages (§9b)
    // ctx.sendTo(part, messageId, ...values)   in a multi; opts { parts: "all" }: every part's (§9b)
    // ctx.arpGenerate(settings)    a generated arp/sequencer pattern (§4b)
    // ctx.toast(text, kind)
  });
  // sk.enabledWhen(id, (get) => bool, why)   a greying-out rule in code (above)
}
```

Then use `{ "type": "phraseView" }` as a control in the layout. Custom widgets
run identically in the browser and the plugin. A 128-key detune editor drawn
over a keyboard is the kind of thing they're for.

**Styles** (`ui/style.css`): loaded after the kit's styles, in the browser and
the plugin. The kit's colours are CSS variables (`--bg`, `--panel`, `--edge`,
`--ink`, `--ink-soft`, `--accent`, `--field`, `--track`, `--cap`, …), so a
synth can retheme everything, or style its own widgets and page (§9a).

## 9a. A synth's own page

When the kit's panels aren't the instrument (a cabinet with treadles, a
sequencer you draw in), a synth brings its own page and uses the kit's parts
only where it wants them. Add `ui/page.js`; the kit then builds no page of its
own and calls the page's `mount`:

```js
// ui/page.js
import { setupGauge } from "./page/gauge.js";

export function mount(sk, root) {
  sk.mount(root.querySelector(".presets-here"), "presets");
  sk.mount(root.querySelector(".keys-here"), "keyboard", { tempo: false });
  sk.mount(root.querySelector(".knobs"), "section", { title: "Voicing", controls: [{ param: "reed.bright" }] });
  setupGauge(sk, root.querySelector(".gauge"));
}
```

- `root` holds `ui/page.html`, if there is one (markup only: scripts in it
  don't run). Everything is still packed into the one HTML file, so the page
  works from a double-click, GitHub Pages and the plugin window alike.
- **Modules.** `page.js` can import other files under `ui/` (`./page/x.js`).
  They're joined into one scope rather than loaded, so: named imports and
  exports only (no `export default`, `import * as`, `import.meta` or packages),
  and a top-level name may be declared in only one file. `pack.py` says which
  rule a page breaks. A module should only define things when it loads; do
  the work in functions called from `mount` (load order follows imports, but
  circular imports are allowed).
- **Parts** (`sk.mount(element, name, options)`, which returns the part):

  | Name | Part |
  |---|---|
  | `presets` | the preset menu (filter, pick, save, rename, delete, import, export); for a synth with `features.multi`, the sound menu (§5b) |
  | `keyboard` | the on-screen keyboard, wheels, pedals and knobs; computer keys play while it's on the page (`typing: false` to stop that). Its bar also takes the tempo and MIDI controls unless the page placed them (`tempo: false`, `midi: false`). `controllers: false` leaves out the pedals and knobs, for a page with controls of its own (the reed example has treadles). |
  | `midi`, `tempo`, `output`, `panic`, `bypass`, `theme`, `preferences` | the Connect MIDI control, tempo controls (a readout in the plugin; `space: false` if the page uses Space itself), scope and level, Stop all sound, *Bypass FX* (§8, *Effects*), light/dark switch, the Preferences button (PAGE.md §2, §7) |
  | `undo` | the undo and redo buttons (PAGE.md §7). Ctrl/⌘+Z works on every page, mounted or not |
  | `rack` | the rack (§9): the sound's tab, and in a multi the voice tabs, *Add voice*, the selected voice's strip and the Layers and FX popovers (PAGE.md §4, §5), without the sound menu (mount `presets` for that). The page's own controls follow `sk.part`, so a voice's page shows only its strip. `multi` is the same part, by its old name |
  | `hostbar` | the host bar (below), here instead of at the top of the page |
  | `panels` | panels for a whole layout (`{ sections: [...] }` as in layout.json; default: `ui/layout.json`) |
  | `section` | one panel, from one layout section (`{ title, controls }` or `{ kit: "env1" }`, `"modMatrix"`, `"shape1"`, …); without its reset button, which comes with `panels` |
  | `control` | one control, from one layout control (`{ param, type, label, size }`) |

- **The bridge** (`sk`):

  | | |
  |---|---|
  | `info` | `{ synth, params, messages, custom }` |
  | `get(id)`, `set(id, v)`, `norm(id)`, `setNorm(id, n)`, `format(id, v?)`, `parse(id, text)`, `reset(id)`, `param(id)`, `onParam(id, fn)`, `gesture(id, on)` | parameters (wrap a drag in `gesture` so a DAW records one automation move) |
  | `enabledWhen(id, (get) => bool, why?)`, `enabled(id)`, `onEnabled(id, fn)` | greying out (§9): a rule for a parameter (kit controls the page mounts follow it), and following its state for the page's own controls |
  | `custom(id)`, `setCustom(id, v)`, `onCustom(id, fn)` | custom state (§5a) |
  | `undo()`, `redo()`, `onHistory(fn)`, `batch(label, fn)` | undo and redo (PAGE.md §7): every `set`, `setCustom` and preset load is recorded. `onHistory` gets `{ canUndo, canRedo, undoLabel, redoLabel }` now and on each change; `batch` makes everything `fn` changes one step (`label` shows as "Undo *label*") |
  | `send(id, ...values)`, `sendTo(part, id, ...values)`, `onMessage(id, fn, opts?)` | messages (§9b; in a multi, `sendTo` and `{ parts: "all" }` reach other parts) |
  | `arpGenerate(settings)` | a generated arpeggiator or sequencer pattern (§4b) |
  | `onMeter(sourceId, fn)` | a mod source's value, ~30 times a second, whether or not anything is playing (a synth's own source makes a good gauge) |
  | `onMeters(fn)` | every meter frame (`voices`, `peak`, `clip`, `parts` (each voice's peak, §5b), `keys` (the voices playing each key, §5b), `beat`, `playing`, `bpm`, `scope` (the last 1024 samples of the output), `sampleRate`, …) |
  | `noteOn(n, vel)`, `noteOff(n, vel?)` (key-up velocity, default 64), `midi(bytes)`, `allNotesOff()`, `panic()` | playing (`allNotesOff()` and `panic()` also let go of keys held on the on-screen keyboard) |
  | `onMidi(fn)` | listen to Web MIDI input: `fn(bytes)` sees every message, and the synth still gets it |
  | `takeMidi(fn)` | take Web MIDI messages: when `fn(bytes)` returns `true`, the synth doesn't get that one (a page's own MIDI Learn, say). Anything else goes on |
  | `connectMidi()` | start Web MIDI without the button |
  | `transport()`, `onTransport(fn)` | the tempo the page shows: `{ bpm, num, den, playing, source }`, `source` being `daw`, `browser` or `midiClock` (§7) |
  | `hostBar(options)` | the host bar: `{ midi, tempo, panic, bypass, space }` set to `false` leave those out (`space: false`: Space doesn't start the clock); `hostBar(false)` leaves it out entirely |
  | `start()`, `running` | start the sound (browsers need a click first; the kit also starts it on any click or key) |
  | `presets.list()`, `current()`, `load(name, kind?, category?)`, `save()`, `saveAs(name)`, `rename(name)`, `remove()`, `revert()`, `init()`, `exportFile()`, `importFile()`, `importPatch(patch)`, `onChange(fn)` | the kit's presets without its bar: `list()` gives `{ name, kind, category }`, `current()` is `{ name, kind, category, dirty }`, `kind` is `factory`, `user` or `session`, `category` is `""` for none (§5 *Categories*). `importPatch` loads a patch object the page built (from an older format, say) and saves it as one of your presets under its name, made unique; it returns `{ ok, name, error, warnings }` |
  | `presets.categories()`, `filter()`, `setFilter(category)`, `setCategory(category)` | categories (§5): the names in the bar's order (`""` for *Other*), the category the bar shows (`null` for all) and picking one (`init()` follows it), and putting the sound into a category (`""` for none; moves one of your presets straight away) |
  | `store.get(key, fallback)`, `store.set(key, value)` | the page's own settings (open drawers, a chosen view): kept per synth in the browser, or in the plugin's shared settings; never in patches |
  | `part`, `onPart(fn)`, `selectPart(i)` | in a multi, the part (0-based) the page's own controls edit, and changing it (§5b); 0 otherwise |
  | `toast(text, kind)`, `menu(x, y, items)` | a passing message; a context menu at a point |
  | `host` | `true` in the plugin's window (§12) |

- **The host bar.** What a DAW would provide comes with every page: a prompt
  to start the sound (until it's running), Connect MIDI, the tempo controls
  and Stop all sound. Whatever the page doesn't place itself goes in a bar at
  the top of the page (or where it mounts `hostbar`), so a synth's own page
  can always be played from a MIDI keyboard and has a tempo. In the plugin the
  bar holds the DAW's tempo readout and Stop all sound. Leave parts out with
  `sk.hostBar({ tempo: false })` (an instrument without a clock; the
  keyboard's `tempo: false` means the same) or `sk.hostBar(false)`; restyle
  it with `.sk-hostbar` in `ui/style.css`.
- **Starting the sound.** Browsers only start audio during a click or key
  press. The kit starts it on any click or key until it's running. Messages
  and MIDI sent before then (from `mount`, or a MIDI keyboard played first)
  wait and are delivered once it starts; anything that tried to start the
  sound before the first click doesn't stop that click from starting it.
- The kit's computer-keyboard notes and Space for Play are off unless the page
  mounts the parts they belong to.
- [`examples/reed`](examples/reed) is a complete example: a walnut cabinet
  with a wind gauge and two treadles, built this way.

## 9b. Messages

Messages carry things between the page and the engine that aren't
parameters: a treadle being held, a "new reeds" button, the engine saying a
valve opened. They're not saved, not automatable and not in the host's
parameter list. A synth declares them:

```cpp
MessageId treadleLeft, valve;
void defineMessages(MessageBuilder& b) override {
  treadleLeft = b.add("treadle.left");   // the page sends this
  valve = b.add("wind.valve");           // the engine posts this
}

void processEvents(EventContext& ctx) override {
  for (auto& m : ctx.messages())
    if (m.is(treadleLeft)) leftDown = m.value() > 0.5f;   // m[0] … m[3], m.count
  for (auto& e : ctx.in()) ctx.out(e);
}

void processGlobal(GlobalContext& ctx, Buffer& io) override {
  if (opened) ctx.post(valve, {1});      // also ctx.post from processEvents
}
```

and the page (or a custom widget) sends and listens: `sk.send("treadle.left",
1)`, `sk.onMessage("wind.valve", (open) => …)`.

- A message is an id and up to four numbers. Ids use letters, digits, `.`, `-`
  and `_`, and are only used between the synth and its own page, so renaming
  one is fine.
- The engine sees each incoming message once, in `ctx.messages()` at the start
  of the next block (in the plugin, the host's next block). Keep what it means
  in the synth (`leftDown`), not in the message. A message sent before the
  sound has started waits, and is delivered when it starts (at the first
  click or key press, §9a).
- Posted messages reach the page within a block in the browser and within
  about 30 ms in the plugin. Post on changes, not every block: queues hold 255
  messages each way, and `post` returns false (and the stats count a drop)
  when one is full.
- Both directions are lock-free and allocation-free on the audio thread.
- Render scenarios (§10) can send them: `{ "t": 0.5, "msg": "treadle.left",
  "values": [1] }`.
- **In a multi** each part is its own engine with its own queues, and every
  part's messages reach the page (none waits, or fills up, while another
  part is selected). `sk.onMessage(id, fn)`, and a widget's
  `ctx.onMessage(id, fn)` (§9), hear **the selected part's**,
  as the page edits that part. With `{ parts: "all" }` either hears every part's,
  with the part's number (0 = voice 1) after the values, so a widget can say
  which voice spoke. `sk.send` goes to the selected part; `sk.sendTo(part,
  id, …values)` to another, or to `"all"`, every part in use. A widget's
  `ctx` has the same three, taking the same options. In a plain
  synth there's one part, 0, and all of these behave as `sk.send` and
  `sk.onMessage` do.
  ```js
  sk.onMessage("keys.check", (rule, note, part) => show(`voice ${part + 1}: ${rule} on ${note}`), { parts: "all" });
  sk.sendTo("all", "keys.reset");
  ```

## 10. Testing a synth

Scenarios in `tests/*.json` render offline and are checked in CI:

```json
{
  "patch": "init",
  "params": { "filter.cutoff": 800 },
  "transport": { "bpm": 96, "timeSig": [3, 4], "playing": true },
  "events": [
    { "t": 0.0, "on": 60, "vel": 100 },
    { "beat": 1, "on": 64, "vel": 60 },
    { "t": 1.5, "off": 60 }, { "t": 1.5, "off": 64 },
    { "t": 0.5, "cc": 1, "value": 90 }, { "t": 0.7, "bend": 0.5 }
  ],
  "length": 3.0,
  "expect": {
    "soundBy": 0.05,
    "silentAfter": 2.8,
    "peakBelow": -3,
    "levelAt": [ { "beat": 1.02, "above": -40 }, { "t": 2.0, "below": -60 } ]
  }
}
```

| Field | |
|---|---|
| `patch` | preset name (`"init"`), a path in the synth repo, or an inline patch object |
| `params`, `custom` | overrides applied after the patch |
| `transport` | `bpm` (120), `timeSig` (`[4, 4]`), `playing` (false) |
| `metronome` | the metronome (§7) on: `{ "sound": "Woodblock", "volume": -6, "accent": true }` (each optional: Click, −6 dB, accented); it clicks while `transport.playing` |
| `sampleRate` | default 48000 |
| `length` / `lengthBeats` | how long to render |
| `events` | time in seconds (`t`) or beats (`beat`); `on`/`off` (+`vel` 0–127, `ch`; an `off`'s `vel` is the key-up velocity, default 64), `cc` + `value` (0–127), `bend` (−1…1), `at` (0–127), `msg` + `values` (a message from the page, §9b; the render splits its block there, so the result doesn't depend on block size), or `fxBypass` (`true`/`false`: the A/B bypass, §8, applied there the same way) |

| Expectation | Passes when |
|---|---|
| `soundBy: t` | output exceeds −60 dBFS before `t` |
| `silentAfter: t` | output stays below −80 dBFS after `t` |
| `peakBelow: dB` | peak before the safety limiter is below `dB` |
| `limiterBelow: dB` | the limiter never reduces more than `dB` |
| `levelAt: [...]` | 20 ms RMS (or `window`) at `t`/`beat` is `above`/`below` a level |

Every scenario also fails on NaN/inf output, on any allocation on the audio
thread, and on dropped events.

**Generic checks** run on every synth, with no scenario needed:

- every preset loads without warnings and survives a save/load round trip,
  its category (if any) is a string and one of `synth.json`'s `categories`
  (when it lists them), and no two presets share a name and a category
- every preset renders at 44.1, 48 and 96 kHz, is audible, and goes silent
  after all-notes-off (it warns when the safety limiter has to engage)
- rendering in blocks of 512, 1, 37 and 4096 samples gives the same loudness
- 25 random patches are finite, allocation-free and end in silence
- speed, reported as a multiple of realtime

**In the browser** (`web/test/browser-test.cjs`, run by every synth's CI),
the page is also played the way a person does: under a real browser's
autoplay rule (emulated, since headless Chromium doesn't enforce it) the first
click must start the sound, even after something tried to start it before;
the page must offer Connect MIDI; a (fake) MIDI keyboard must play it; and
each parameter's `cc()` mapping must move it and show on the page.
The first chord from the computer keyboard must start voices within 1.5 s
of the keys; that time includes the engine's start-up (`prepare`), and the
test reports it, with a note past 500 ms. Most of a typical start-up is
`dsp::Reverb`'s first build of its spaces (§8b); a synth's own expensive
`prepare` work (tables, calibrations) is worth computing ahead or once per
process. To compare more scenarios with native, list them after `--render-only`:
it skips these page checks and writes each to `web-render-<name>.f32`.

**Commands** (built as `<name>_render`):

```
basic_render --check examples/basic --out renders   # everything above; WAVs into renders/
basic_render examples/basic/tests/chord.json --out chord.wav [--sr 96000] [--block 64]
basic_render --params                                # list every parameter
```

CI runs `--check` on every PR and attaches the rendered WAVs.

**Random playing** (`tools/stress.py`, standard-library Python). Hand-written
scenarios miss the orderings that leave a note sounding forever: a release
that reaches a voice before its strike, a restrike in the same sample as a
pedal change. This plays random passages (fast repeats, chords, overlapping
notes, sustain-pedal changes; every note-on gets its note-off) and reports any
still above −80 dBFS 3 s after everything was released. Run it after any
change to voice handling, notes or the pedal; healthy is 0 failures in both
modes. A delay or reverb keeps sounding after the last note by design, and a
loud passage's repeats can still be above −80 dBFS 3 s later, so set the
effect's mix to 0 for these runs (`delay.mix=0`); then anything still ringing
is a voice that didn't stop.

```
python3 synthkit/tools/stress.py build/<name>_render 300                  # balanced: a key is let go before it's struck again
python3 synthkit/tools/stress.py build/<name>_render 200 --mode overlap   # struck again while down (a sequencer)
python3 synthkit/tools/stress.py build/<name>_render 300 --keys 21-88 --tail 5 env1.release=2
```

`--keys LO-HI` (default 21-108) keeps passages to the keys that should stop
(say, below the keys a piano leaves undamped), `--tail` and `--below` set how
long after the last release and how quiet, `--no-pedal` leaves CC 64 out,
`--patch` picks the starting patch, `--jobs` sets how many passages render at
once (default: one per CPU), and `id=value` sets a parameter in every
passage. Passage n always uses seed n, so a run is repeatable. A failing
passage is saved as `stuck_<seed>.json` (in `--out`, default the temp
directory), a scenario to render and investigate. It exits 1 if any failed.

**Browser speed** (`web/test/bench-web.cjs`). The render tool reports native
speed; the browser build is usually slower, and it's what people play. This
renders a scenario offline through the page's real AudioWorklet in headless
Chromium and reports the multiple of realtime (best of `runs`, default 3):

```
node synthkit/web/test/bench-web.cjs build-web/web/<name>.html tests/<heaviest>.json [runs]
```

The scenario is the render tool's format (the `expect` block is ignored). The
machine's speed varies, so compare a change against the previous build on the
same machine; a scenario that plays the synth's worst case (every voice, the
longest tails) is the one to watch.

**Multis** (§5b) are rendered with `"multi"` in place of `"patch"`: a name
from `multis/` (`"bass-and-pad"`), or the multi's JSON inline. `"params"` then
applies to every part, and `"msg"` events aren't available. `--check` also
loads every `multis/*.json`: no warnings, a save/load round trip, sound from
each zone alone, silence after all-notes-off, the same loudness at block
sizes 512 and 37, and no allocation on the audio thread. And it renders every
preset as the only part of a multi, which must match the engine exactly, and
through a zone at −12 dB, which must be at least 9 dB quieter (a synth that
sounds in `processGlobal` applies `MidiEvent::gain` itself, §5b).

```
python3 synthkit/tools/stress.py build/<name>_render 100 --multi multis/<multi>.json delay.mix=0
```

`--multi` plays the passages through a multi (the keys go through its zones),
with `id=value` set on every part.

## 10a. Diagnostics: when something goes wrong while playing

Tests play ideal MIDI. A player's keyboard, OS, browser or DAW can lose a
note-off, deliver a key twice or send something unexpected, and that only
shows up while playing. Diagnostics put what the synth was given, and what it
made of it, in a report the player can copy and send. Nothing to declare:
every synth has it.

A player makes a report from the ▾ beside *Stop all sound* (PAGE.md §11). It's
JSON, one event per line:

| Field | What |
|---|---|
| `trigger`, `time`, `synth`, `where`, `browser` | what made it, when, which synth and version, browser or plugin |
| `midiInputs`, `midiInputChosen` | the page's MIDI inputs and the one chosen ("all" or an id): one keyboard listed twice means every key arrives twice |
| `voicesShown`, `keysLit` | the voice count and the lit keys at the time |
| `pageMidi` | the last 1000 messages the page got: `[seconds before, from, "status data1 data2" (hex), 1 if passed on]`. `from` is the input's name, `screen keys` (on-screen and computer keyboard) or `page controls` (wheels, pedals, knobs). Clock and active sensing are left out. In the plugin the DAW's MIDI doesn't pass the page: see `engine` |
| `engine.parts[]` | per part in use: `counts` (`noteOns`, `noteOffs`, `represses`, `doubled`, `unmatchedOffs`, `eventsLogged`), `voices`, `seconds` since start, and `events`, the last 512 the part was given: `[seconds before, kind, channel 1–16, note or cc, value]`, with kinds `on`, `off`, `cc`, `bend`, `pressure`, `polyPressure`, and the engine's own findings `repress` (a key pressed again while held, §4), `doubled`, `unmatchedOff` (a note-off for no held voice: stolen, or never on), `allNotesOff`, `panic`, and `keyswitch` / `keyswitchOff` for keys in the synth's keyswitch range (§4); plus the synth's own findings by name (below), counted in `counts.synth` |
| `engine.router` | a Multi's (§5b): `represses`, `doubled` and their `events` (it deals with a re-press before the parts see it) |
| `engine.plugin` | in the plugin: `format` (VST3, AU…), `host`, `sampleRate`, `blockSize` |

**The synth's own findings.** A synth that checks its own rules (a bow
sounding with no key down, a key it thinks is stuck) logs what it finds into
the same report, in order with the events that led to it, instead of keeping
a widget of its own. It declares each finding by name in `defineMessages`
(letters, digits, `.`, `-`, `_`; not one of the kit's kinds above; at most
64), and logs it from `processEvents` or `processGlobal` with a note, a
value (any number, kept whole) and a channel (0–15). Real-time safe: a few
atomic stores.

```cpp
DiagId noKey;
void defineMessages(MessageBuilder& b) override { noKey = b.diag("bow.noKey"); }
// in processGlobal: the bow is on, but no key is down
if (bowing && heldKeys == 0) ctx.diag(noKey, lastNote, bowPressure);
```

The report shows it as `[seconds before, "bow.noKey", channel 1–16, note,
value]` in that part's `events`, and `counts.synth` counts each name logged
(`{"bow.noKey": 3}`). In a multi each part logs its own. A finding logged in
`processEvents` is timed at the block's start, in `processGlobal` at the
sub-block's. (`examples/basic` logs `arp.switched` when C1 or C♯1 changes
Arp / Sequencer: the key, and what `arp.on` became.)

**Cost.** The engine writes each event into a fixed ring of 32-bit atomics
(no allocation, no locks; a few stores per event); a report reads it from
another thread, skipping an entry overwritten meanwhile. The page keeps a
small array per MIDI message. Neither costs anything measurable, so they're
always kept: a report made after the fact still has what led up to it.

**For adapters and tools.** `Engine::diagnostics()` and
`Multi::diagnostics()` (`engine.h`, `multi.h`) return the JSON above
(`engine` part), from any thread but the audio thread. The browser's worklet
answers `{t: "diag"}` between blocks; the plugin's page bridge answers it on
the message thread and also takes `{t: "clipboard", text}`.

## 11. The browser build

```
cmake -S . -B build-web -G Ninja -DCMAKE_TOOLCHAIN_FILE=synthkit/cmake/wasm32-wasi.cmake
cmake --build build-web          # → build-web/web/<name>.html
```

This needs clang 18+, `lld` and the wasm32 sysroot (Linux only). On Ubuntu,
`synthkit/tools/ci/deps.sh web` installs them, as CI does.

The result is **one self-contained HTML file** (and a folder beside it with the
sample pack, for a synth that has one: §5c) with the synth (WebAssembly),
the UI, the layout, `ui/style.css`, the synth's own page if it has one (§9a)
and the presets inside. It runs from a double-click (`file://`), from GitHub
Pages, or from anywhere else, with no server. What the page offers a player
(presets, keyboard, Web MIDI and MIDI learn, the tempo clock, meters, the
spectrum analyser) is in PAGE.md; a synth's own page has whichever of these
it mounts.

The audio engine is the same C++ as the plugin's, so the browser plays exactly
what the plugin will. CI renders a scenario (messages included) through the
page's real AudioWorklet and fails if any 100 ms of it differs from the
native render by more than −40 dB (in practice they agree to −75 dB or
better).

**Rules this adds for synth code:** it must compile without C++ exceptions
(no `throw`, `try` or `catch`) and without threads. Report definition-time
mistakes with `sk::fail("message")`, which throws in native builds and stops
with the message in the browser.

### WebAssembly SIMD (opt-in)

`SYNTHKIT_WASM_SIMD` (default off) builds the browser module with
`-msimd128`, so clang may use WebAssembly's 128-bit SIMD instructions (four
floats or two doubles at once), as native builds already do with SSE, AVX or
NEON. It applies to the kit, the synth's own sources and the module, and
nothing else: native builds and plugins never see it. Turn it on in the
synth's `CMakeLists.txt`, before `add_subdirectory(synthkit)`:

```cmake
set(SYNTHKIT_WASM_SIMD ON)
add_subdirectory(synthkit)
```

or for one build: `cmake … -DCMAKE_TOOLCHAIN_FILE=synthkit/cmake/wasm32-wasi.cmake -DSYNTHKIT_WASM_SIMD=ON`.

Before turning it on, know its limits:

- **It rarely makes a synth faster on its own.** Clang only vectorises loops
  over arrays whose iterations don't depend on each other: buffer copies,
  mixes, gains, FFTs and convolution. Per-sample recursive DSP (oscillator
  phase, filters, waveguides, resonator banks summed into one value) runs one
  sample at a time with or without it. Measured with `bench-web.cjs`: the
  examples' scenarios gain 0–10% (most on reverb), piano-model a few
  percent, string-model nothing. The gain comes when a synth's own hot loop is
  written for it (below).
- **The page won't load where simd128 is missing.** There is one module and
  no fallback; without SIMD support the page shows "This synth couldn't
  start". Current Chrome, Edge and Firefox have it, and Safari from 16.4.
  The plugin window is the same page and loads the same module (for its
  parameter model) even though the plugin's audio is native, so the plugin's
  web view needs it too: WebView2 on Windows has it; on macOS the window
  uses the system's WebKit, so older or un-updated Macs may not.
- **Sound is unchanged, as long as nothing adds fast-math.** Without
  `-ffast-math` clang doesn't reorder floating-point sums, so a SIMD build
  renders bit-for-bit what the plain build does (CI checks this on the basic
  example). Don't
  add `-ffast-math` or `-fassociative-math` to make more loops vectorise:
  the browser would then stop matching the native engine and the plugin.

**Writing a loop for SIMD.** Code inside `#ifdef __wasm_simd128__` (which
clang defines with the option) can use `<wasm_simd128.h>` (`wasm_f32x4_add`
and friends); keep a plain path for native builds. A loop that sums many
independent things into one value, such as a bank of resonators, vectorises
when it keeps four partial sums (one per lane) and adds them at the end. Use
the same four partial sums in the plain path, so native and browser add in
the same order and still match. Measure with `bench-web.cjs` (§10) before
and after on your heaviest scenario, and keep the option only if it helps.

## 12. Plugins

```
cmake -S . -B build-plugin -DSYNTHKIT_PLUGIN=ON -DSYNTHKIT_WEB_UI_DIR=$PWD/build-web/web
cmake --build build-plugin --config Release --target mysynth_plugin_VST3
```

`synthkit_add_synth` then also builds, with JUCE (fetched at a pinned version;
`-DFETCHCONTENT_SOURCE_DIR_JUCE=…` uses a local copy):

| Target | What | For |
|---|---|---|
| `<name>_plugin_VST3` | `<Name>.vst3` | Ableton Live (Windows, Mac), Reaper |
| `<name>_plugin_AU` (macOS) | `<Name>.component` | GarageBand, Logic |
| `<name>_plugin_Standalone` | an app with its own audio/MIDI settings | playing without a DAW |
| `<name>_plugin_check` | loads the VST3 like a DAW and checks it against the engine | CI |

Nothing in the synth changes for the plugin:

- **Parameters** are the host's automatable parameters, with the same IDs,
  names, ranges and text. Parameters marked `hidden` aren't automatable.
  Dragging a control in the plugin window is recorded as one automation gesture.
- **The DAW project stores the patch** (§5), wrapped as
  `{"format": "synthkit-plugin-state", "version": 1, "patch": {…}, "ui": {…}}`
  (`ui` notes which preset the window shows). A bare patch JSON also loads.
  A synth with a multi (§5b) stores the whole multi instead, as
  `{"format": "synthkit-plugin-state", "version": 2, "multi": {…}, "ui": {…}}`
  (`ui` also notes the selected part, each part's preset and which parts
  changed); version 1 states and bare patches load into part 1 alone, and a
  bare multi file loads too. Every host parameter comes back as it was saved:
  a mix value the host moved just before saving is in the state (the save
  takes the host's mix values first), and the mute, solo and send of parts
  the multi doesn't have yet (host parameters all the same) are kept beside
  it as `"unusedMix": [{"part": 5, "send": -11}]` (0-based parts), not in the
  multi. Loading a state sets the layout and the mix parameters together, so
  a host's state call from any thread (an AU's come on the host's) can't
  mix old values into the new state.
- **Tempo, play position and time signature** come from the host (§7). When
  the host has no position (some hosts while stopped), the kit's own clock runs
  at the host's tempo.
- **MIDI** comes from the host track: notes, pitch bend, mod wheel, sustain and
  other CCs, aftertouch. (For VST3 the host sends CCs as hidden parameters;
  the plugin turns them back into MIDI.)
- **A new instance** starts on `presets/init.json` when there is one (else
  the first `init.json` in a category folder, §5).

**A multi in the plugin.** A synth with `"multi": true` (§5b) is a multi in
the plugin with nothing to change in it, and the host sees every part's
parameters and the mix:

| Host parameters | IDs | Names |
|---|---|---|
| part 1's parameters | the synth's own IDs | its own names (so a project made before multis still finds its automation) |
| part *n*'s parameters, listed after part 1's | `p<n>.` + the ID (`p2.master`, `p2.sk.pan`) | `P<n> ` + the name |
| each part's mute and solo | `mix.p<n>.mute`, `mix.p<n>.solo` | "P<n> Mute", "P<n> Solo" |
| each part's send to the Room (−40…+6 dB, off at the bottom) | `mix.p<n>.send` | "P<n> Send" |
| the Room | `mix.bus.on`, `.space`, `.level`, `.decay`, `.size`, `.damping` | "Room On", "Room Space"… |
| the master | `mix.master.level` (−60…+12 dB, off at the bottom), `.pan`, `.tune` | "Master Level"… |
| the multi's EQ | `mix.eq.on`, `.hp`, `.hp.slope`, `.lp`, `.lp.slope`, and per band `mix.eq.low.freq`, `.gain`, `.q` (then `mid`, `high`) | "Master EQ On", "Master EQ High-pass", "Master EQ Mid Gain"… (so they don't read like a part's own EQ, §8c) |
| each entry of `links` (§2) | `mix.link.<id>` (`mix.link.lfo1.depth`) | "Linked " + the parameter's name |

They're listed in the order of the table (the newer ones last, so older
parameters keep their places), with the same ranges as the page's controls.
The `mix.*` parameters are kept in step with the layout: the host moving one
changes the layout (the page follows), and the window changing it moves the
parameter. A `mix.link.*` parameter sets the parts that follow it at once and
the layout on the window's next tick; it does nothing while its control isn't
linked, or Link is off.

Zones, fades and channels, own effects, the Room's pre-delay and filters,
the multi's scale, whether Link is on and who follows what are saved with the
project, not automatable. Adding a voice in the window (it becomes part 1)
moves every part down a place, and removing one moves the parts after it up a
place, their host parameters with them: automation stays with the place
(`p3.…` drives whatever is now part 3).

**The plugin window is the browser page** (§11) in a web view (WebView2 on
Windows, WebKit on macOS and Linux). Build the page first and point
`SYNTHKIT_WEB_UI_DIR` at it; without it the plugin gets JUCE's plain parameter
list instead. Layout, custom widgets, styles (§9), a synth's own page (§9a)
and messages (§9b) work unchanged. In the plugin:

- the tempo area shows the DAW's tempo and time signature (no Play button, no
  Web MIDI, no MIDI learn: map controllers with the DAW's own MIDI mapping);
  on a synth's own page, `sk.mount(el, "midi")` places nothing and
  `sk.onMidi` sees nothing, since the DAW routes MIDI to the plugin (the
  engine's `cc()` mappings and `ctx.setParam` still work, and the host
  records the moves as automation gestures);
- your presets, the page's preferences and a page's `sk.store` settings are
  shared by every instance of the synth on the computer, in its settings file
  (PAGE.md §13);
- messages reach the engine at its next block, and its posts reach the page
  about 30 times a second.

The page is packed as pure ASCII (non-ASCII is escaped), because some web
views ignore the declared character set.

CI builds the plugins for Windows, macOS (universal, with the AU) and Linux on
every PR. It runs `<name>_plugin_check` and
[pluginval](https://github.com/Tracktion/pluginval) at strictness 10 (and
`auval` for the AU), and attaches a zip per OS with install notes. A version
tag (`v0.2.0`) publishes the zips as a GitHub release. Builds aren't
code-signed: macOS needs the one-time `xattr` step in the install notes.

## 13. Targets

| Target | Used in |
|---|---|
| Web (WASM + AudioWorklet, single HTML file) | development, quick play |
| VST3 (Windows, macOS, Linux) | Ableton Live, Reaper |
| AU (macOS) | GarageBand, Logic, Reaper |
| Standalone app | playing without a DAW |

CLAP isn't built (Live 11 doesn't load it); it could be added later for
Reaper or Bitwig.
