# The page

What a player sees and does on the kit's page: the same page in the browser
and in the plugin's window. A synth gets all of this from its `synth.json`
and `ui/layout.json` without writing any UI code.

This page describes behaviour, not code. To build a synth, use
[`API.md`](API.md), which links here where the page matters. A synth with its
own page (API.md §9a) shows whichever of these parts it mounts.

1. [Starting and playing](#1-starting-and-playing)
2. [The header](#2-the-header)
3. [Presets and categories](#3-presets-and-categories)
4. [The sound's page: a single voice](#4-the-sounds-page-a-single-voice)
5. [A multi](#5-a-multi)
6. [Panels and controls](#6-panels-and-controls)
7. [Undo, unsaved changes and preferences](#7-undo-unsaved-changes-and-preferences)
8. [The keyboard, wheels, pedals and knobs](#8-the-keyboard-wheels-pedals-and-knobs)
9. [Tempo, the metronome and recording](#9-tempo-the-metronome-and-recording)
10. [Editors: piano roll, shapes, EQ](#10-editors-piano-roll-shapes-eq)
11. [Diagnostics](#11-diagnostics)
12. [In the plugin window](#12-in-the-plugin-window)
13. [What's remembered where](#13-whats-remembered-where)

---

## 1. Starting and playing

Browsers only start audio during a click or key press, so the page shows a
prompt until the sound is running and starts it on the first click or key.
Messages and MIDI sent before then (a MIDI keyboard played first, say) wait
and are delivered once it starts. A synth with recorded samples loads them as
the page opens; a click before they're all there shows how far along they are,
and the sound starts when they are.

Play with the mouse or touch, the computer keyboard (A–K play; Z / X shift
the octave, C / V change velocity; B / N / M are the pedals, §8), or a MIDI
keyboard (**Connect MIDI**). Keys light while they're held,
from anywhere, and show how hard each note was played. A click plays louder
the nearer the key's front edge (velocity 20–127), and where you let go sets
the key-up velocity. Letting go always ends the note, even with a modifier
down or the focus moved into a text field.

Every control can be **MIDI-learned** (right-click → MIDI learn), and the
modulation matrix's *Learn* takes a controller as a source. The current sound
is restored when you come back to the page.

## 2. The header

The header has the synth's name, the **sound menu** (or the preset menu for a
synth without multis: §3), undo and redo (§7), the output (scope, level,
voices) with the **Spectrum** button, *Bypass FX*, *Stop all sound* with its
diagnostics menu (§11), Preferences (§7) and the light/dark switch. Under it
is the sound's page (§4, §5).

- **Meters** are kept simple: a bar that shows the sound is there, and a
  light that turns red, for a moment, when it clips.
- **Spectrum** opens the analyser under the header: the output's levels by
  frequency (20 Hz–20 kHz, 0 dB is a full-scale sine), with held peaks, a
  readout of the frequency, nearest note and level under the pointer, and
  *Freeze*. It floats until a click elsewhere, or can be pinned open. In the
  browser it reads 8192 samples of the output; in the plugin, the meter
  frames' 1024-sample scope trace, so low notes are less finely resolved
  there.
- **Bypass FX** turns every effect off while you listen, to compare the sound
  dry (API.md §8, *Effects*). It isn't saved or undoable, and starts off. In a
  multi it covers every voice, the Room and the multi's EQ. It shows when the
  layout has a panel with a `power` switch, the synth sets `features.fxBypass`,
  or the synth has multis.
- **Stop all sound** ends every note, lifts every pedal and clears the
  arpeggiator's latched chords.

## 3. Presets and categories

The preset menu lists the factory presets, then yours (kept in this browser,
or the plugin's settings: §13). *Save* saves in place when the sound is one of
yours; otherwise it asks for a name. *More* has Save as new, Rename, Delete,
Category…, Export to file, Import from file… and Start from Init. Exported
files move presets between the browser and the plugin.

With categories (API.md §5):

- **The filter**: a funnel button beside the list whose menu has *All* and
  each category in use, with how many presets each holds. Picking one lists
  only its presets, lights the funnel, and puts a note at the top of the list
  ("Filtered: Pads only…"); *All* groups the list by category, with your
  presets after the factory ones in each. The choice is remembered. A sound
  from elsewhere (undo, a DAW project) that isn't in the category picked shows
  at the top of the list with its category, and the filter stays put. A synth
  without categories has no filter.
- **Saving**: a new sound saved while a category is picked goes in that
  category, unless the sound already has one. *More → Category…* moves the
  sound showing to another category, or a new one; for one of your presets
  that's immediate, like a rename; any other sound keeps it when you save.
- **Start from Init** with a category picked starts from that category's own
  Init (API.md §5), else the synth's.

**The sound menu.** A synth with multis has a sound menu in place of the
preset menu. It picks **whole sounds**: the presets, in their categories, and
the multis, in a *Multis* category (factory ones first, then yours, kept like
presets). The sound is in one of two **modes**:

- **A single voice**: one part, saved as a preset. Picking a preset gives a
  single voice playing it across the keyboard (§4).
- **A multi**: saved as a multi, whatever it holds (one voice too). Picking a
  multi loads every voice and its zones (§5). **Make Multi…** (first in
  *More*, for a single voice) turns the voice into voice 1 of a new multi: it
  asks for the multi's name (the voice's, to start) and the multi isn't saved
  until *Save*, so it shows as changed.

Either pick, and Make Multi, is one undo step. The mode is saved with the
session, the plugin's state and each undo step. *Save* keeps what you have: a
single voice as a preset, a multi as a multi. *More* has Make Multi (single
voice), Save as new, Rename, Delete, Category (presets), Export, Import (a
preset or a multi file) and Start from Init.

## 4. The sound's page: a single voice

A single voice (a synth without multis, or a multi synth in single mode) has
no tab. The page's first row, as wide as the panels, has:

- the voice's name (its patch's), with a pencil that turns it into a field
  with ✓ and ✗ (Enter and Escape too);
- a meter, and M (mute; multi synths only);
- *Volume*, *Pan* and *Tune* (cents from A4 = 440 Hz);
- *Transpose* (semitones, with − and +), *Scale*, *Interval*, *Counter* and *Echo* (below). A synth can leave any
  of these out (API.md §2), and then they aren't shown.

These are the patch's `master`, `sk.pan`, `sk.a4`, `sk.transpose`,
its scales, `sk.interval`, `sk.counter` and `sk.echo…`
(API.md §3, §4), so they're saved with the patch. The synth's panels (§6) are
below that row, which takes the place of the Output panel. A layout with
`"voiceStrip": false` (API.md §9) turns the row off: the panels are the page,
with the Output panel.

- **Scale** (API.md §4c) starts as *Chromatic*. Its name opens the **picker**
  over the page: every scale at once, under its tradition, with the sound
  menu's filter button to show one tradition. A click picks a scale and closes
  the picker; Escape or a click elsewhere leaves things as they were. *Import…*
  adds a Scala (`.scl`) file to your own scales. With a scale chosen, its
  **root**, **Lock keys** (a key outside it plays the nearest note in it) and
  **Edit** appear.
  - *Edit* opens the **editor**: where the scale is from, its notes against the
    piano's, a slider for each note, up to 50 cents either way (the name then
    has a *), *Depth* from equal temperament to the scale, *Reset notes*,
    *Save as…* (into your scales, for other sounds) and *Export* (a Scala file).
  - *Add another scale* there opens the picker for a second (up to four). Then A,
    B, C, D switch between them, as `sk.scaleSlot` does from a DAW; *Remove
    this scale* takes the one playing away.
  - The on-screen keyboard tints the root, dims the keys outside the scale and
    shows how many cents each retuned key is from piano pitch.
  - A synth can leave *Scale* out, offer fewer scales, or keep the editor
    always open in a panel (API.md §2, §4c).
- **Interval** is `sk.interval`, with − and +, named after the interval it
  plays in the voice's scale ("3rd above", "octave below"; "2 steps above" in a
  scale without seven notes, "maj 3rd above" in semitones with no scale).
- **Counter** is Off, Above, Below or Melody (a second line against the keys,
  API.md §4); while it's on, *Interval* shows as overridden, since the
  counter replaces it. A scale far from piano tuning plays without it, and
  the menu is greyed.
- **Echo** is the time (*Off* first), and once it's on, the repeats (×1…×8),
  the decay (dB), and *Dry* and *Climb*.

## 5. A multi

A multi (API.md §5b) has the multi's tab, a tab per voice down the left, and
the selected voice's page on the right.

**The multi's tab** has its name (the pencil renames it: a multi of yours
where it's kept, any other until it's saved), a meter, the master's *Volume*,
*Pan* and *Tune*, its **Scale** (as a voice's, but one: every voice without
its own is tuned to it), and the
buttons **Layers** (*Layers and splits*, below), **FX** (the Room and the
multi's EQ; lit while either is on) and, for a synth with `links`, **Link**
(below). Each opens a popover under the tab. One floats at a time and closes
on a click elsewhere or Escape; its **pin** docks it at the top of the page,
where it stays open and moves the page down instead of covering it. Pinned or
not is saved with the multi, but isn't an undo step or a change to the sound.

**A voice's tab** has its name (with a pencil), M and S (mute and solo),
*Volume*, *Pan*, *Tune* and *Send* (its send to the Room; its bottom is off,
and it greys out while it does nothing), and a meter whose light turns red
when the voice clips. A voice's tab edits that voice whether or not it's
selected. Clicking a tab **selects** the voice: its tab is lit (the others are
darker) and joins its page on the right, both tinted in the voice's colour.
Everything on the page (panels, modulation, the arp, undo) edits the selected
voice.

**A voice's page** has its **strip** above the synth's panels: a picker,
‹ the presets ›, *Save as new voice…*, *Duplicate*, *Own FX* and ×, and under
them *Transpose*, *Scale*, *Interval*, *Counter* and *Echo* (as for a
single voice, §4). A voice without a scale in a multi that has one shows
*Multi: Dorian on D*: it follows the multi's, and picking a scale (or *Piano
tuning*) gives it its own. *Own FX* plays the voice through its own effects, not the Room.

**Voices and their presets.** A voice in a multi is **the multi's own**: it
holds a copy of the patch, not a link to the preset it came from, so editing
it changes only that multi, and *Save* keeps it with the multi.

- **Add voice**, under the tabs, adds a preset as another voice layered over
  its keys (its default zone, API.md §5b), as **voice 1**, selected: the newest
  voice is at the top and the others move down a place.
- **×** removes the selected voice, and the ones after it move up a place; the
  last voice can't be removed.
- **Duplicate** adds a copy of the selected voice as it is now, right below
  it, selected: the patch with any unsaved edits, its *Send*, *Own FX*, mute
  and Linked opt-outs (not solo), a copy of each of its zones (so it layers
  over the same keys, about 6 dB louder together), and its name, preset and
  changed mark. The voices after it move down a place. It's off with 8 voices,
  and refused if the copied zones would pass 64.
- **The strip's picker** swaps the voice for another preset and keeps its
  place in the multi: its zones, mute, solo and *Send*, and its *Pan*, *Tune*,
  *Transpose*, scales, *Interval*, *Counter* and *Echo*. Its *Volume*
  keeps the change you made from its preset's level: a voice turned 4 dB down
  stays 4 dB under the new preset's own level (a voice whose preset isn't
  known keeps its volume as it is; one that's off stays off). The rest of the
  sound is the new preset's. The voice shows as changed when what it kept
  differs from the preset. Picking a sound in the sound menu, *Add voice* and
  loading a multi still take everything from the preset or multi.
- **A voice whose changes are kept nowhere** (not as the multi was loaded or
  last saved, not as the preset it came from, not as a saved copy; changes to
  what a swap keeps don't count) asks first before it's swapped or removed:
  *Save as new voice*, *Don't save* or *Cancel* (with *Don't ask again*, the
  same preference as for sounds, §7). **Save as new voice** keeps a copy of
  the voice as it is now as one of your presets (a name and a category; a
  name already taken gets a number after it: "Warm Pad 2"); the voice itself
  stays as it was, unlinked, and the multi isn't marked changed.

Adding, removing, duplicating and swapping are each one undo step. In the
plugin, host automation of part *n* stays with the place (API.md §12).

**Layers and splits** is the zone editor. Zones are rectangles on a map of
keys (across) and velocity (up), coloured by voice and labelled with its
number and patch name ("1. Bass", as in the zone list and the voice picker;
they follow a rename), with their fades shaded. Drag one to move it, drag an
edge to resize, or use the numbers below (key and velocity ranges, fades,
curve, MIDI channel, transpose, gain). Arrow keys nudge the focused zone
(Shift resizes, Alt steps by an octave).

- *Set up…* arranges the voices as layers (each over its default zone), a
  split, velocity layers or one MIDI channel each, in one undoable step; a
  split never cuts inside the keyswitches. Under a line, the *By note* ones:
  with three voices or more, *bass, pad and lead* (voice 1 the lowest note,
  the last voice the highest, those between the rest) and *doubled bass and
  lead* (those between play every note); with two, *bass and chords*, *chords
  and lead* and *doubled lead*. The bass plays up to B3 and the lead from C4,
  so a note on its own goes to one of them.
- **Notes** is which of the keys held in the zone it plays: *All*, the
  *Highest*, the *Lowest*, or the *Rest* (those no Highest or Lowest zone is
  playing); a line beside it says so in words. Such a zone is striped on the map
  and its label, with what it plays, lies over every zone: click it to select a
  zone under another. **Held notes** (Highest and Lowest) is what happens when
  its key is let go: *Follow* moves to the next one still held; *Stay* waits
  for a new key. Either way such a zone plays one note at a time, with the pedal
  down too. **Chord wait** (shown while a zone goes by note; one for the
  whole sound) holds those zones back up to 50 ms so a chord is shared out once.
- The keyswitch range shows on the map as a hatched band, and on the keyboard
  as tinted keys named by `keyswitches.names`.
- A zone is always selected: at first the zone of the voice last edited (its
  panels, its tab, its name), else of the voice last added, else of the last
  voice.
- A voice's own *Transpose* (its strip) is the one to use; the editor shows a
  zone's `transpose` only when it has one (from an older or hand-written
  multi), so it can be seen and set back to 0.

**FX** holds the **Room**, the shared bus (on/off, Space, Level, Decay, Size,
Damping, Pre-delay, Low cut and High cut), and under it the multi's **EQ** (On,
and the EQ's curve and knobs, §10).

**Link** shares a control across the voices (API.md §5b, *Linked controls*).
The multi's tab's **Link** button is lit while it's on. Turning it on starts
the shared values from **the selected voice** and every voice takes them (one
undo step). The **Linked bar** under the tab has:

- a control per linked one, with the parameter's own range and text (a knob,
  a switch for a toggle, a menu for a choice, even one the panel shows as
  buttons);
- a **dot per voice** in its colour: filled when it follows; click to unlink
  or link that voice; **ringed** when that voice's own routes modulate the
  control, with the sources in its tooltip;
- **×** to stop linking it, and **+ Link a control…** for the rest of the
  synth's `links`.

On a voice's page, a linked control is greyed under a **cover** (the knob's
live modulation ring keeps its colour): clicking it unlinks that voice. An
unlinked one is live, with a small dashed **badge** in its corner: clicking it
links the voice again (it takes the shared value). Right-click on a linkable
control has *Unlink this voice*, *Link this voice again* or *Link across
voices*. Each is one undo step. A voice added with *Add voice* (or swapped for
another preset) joins the links and takes the shared values while Link is on,
and keeps its preset's values while it's off. A single voice shows none of
this.

The session restores the sound, its mode, its name, the selected voice and
each voice's preset.

## 6. Panels and controls

**Controls.** Every control supports dragging (Shift for fine), the mouse
wheel, arrow keys when focused, double-click to reset, clicking the value to
type one, and right-click for MIDI learn, reset and **Modulate…** (adds a
matrix route from any source, and opens whatever tab or folded panel hides
the matrix). Modulated knobs show a live outer ring for the most recent voice.
A voice's **Pan** and **Tune** knobs, in its tab or row, have *Modulate…* and
the ring too; in a multi, *Modulate…* on another voice's selects that voice
first, since the matrix is the selected voice's.

**Info text** (an ⓘ beside a label or panel title, from the layout's `info` or
`paramInfo`) shows on hover or keyboard focus, and stays up after a click or
tap until the next click elsewhere.

**Greyed-out controls** are dimmed while their parameter has no effect, but
stay adjustable, so they can be set up before they're needed; hovering the
label says why. The kit does this for its own parameters (Glide in Poly mode,
Unison Detune and Spread with one voice, the arpeggiator's settings while it's
off, Fixed vel. unless Velocity is Fixed); a synth adds its own rules (API.md
§9, `enabledWhen`).

**Power switches.** A panel with an effect's on/off has a ⏻ before its title;
while it's off the panel's controls are greyed out (*Turn on Delay to use
this.*) and the title dims.

**Reset buttons.** Every panel has a ↺ at the right of its title covering
that panel's controls: an LFO's resets that LFO, a shape panel's also its
curve, the arp pattern panel's the patterns of the bank showing, the matrix's
the routes. A click puts them back to how they are in the preset that's
loaded (or was last saved); when the sound isn't one of the presets (a
deleted one, say), to the parameters' defaults. Right-click offers **Reset to
defaults** (and the revert) either way. The button is greyed out when a click
would change nothing, but still takes a right-click; each reset is one undo
step.

**Advanced controls.** A panel with advanced controls (API.md §9) has an
**Advanced** switch in its title, before its ↺.

- The advanced controls sit in a row of their own under the others, below a
  thin *Advanced* rule, in the panel's own order. The other controls stay
  where they are when the switch flips.
- While they're hidden, the switch has a dot when one of them differs from
  where ↺ would take it, and its hover text names them. ↺ always covers the
  whole panel, shown or not.
- Every switch starts off. Alt-click (Option-click) on any switch turns every
  panel's the same way. Whatever reveals a hidden control (as *Modulate…*
  opens the matrix's tab) turns the switch on.

**Tabs and folding panels.** The page remembers, per synth, which tab was
chosen, which panels were folded and which Advanced switches are on (§13).

## 7. Undo, unsaved changes and preferences

**Undo and redo** (the header's buttons; Ctrl/⌘+Z, and Ctrl/⌘+Shift+Z or
Ctrl+Y) cover everything that's saved in a patch: parameters, modulation
routes, shapes, custom state (arp and sequencer patterns, a widget's tables),
the patch's tempo, and picking or importing a preset. A drag is one step,
quick repeats of the same change (wheel ticks, arrow keys) merge, and each
step knows which preset was showing, so undoing back to a saved sound clears
the "changed" dot. Automation and controller moves from the DAW, and mapped
MIDI controllers, aren't steps; a project the DAW loads starts a fresh
history. Text fields keep their own Ctrl+Z.

**Unsaved changes.** Before something replaces a sound with changes not yet
saved (picking another sound or preset, *Start from Init*, *Import*), the page
asks: *Save*, *Don't save* or *Cancel*. *Save* saves in place when the sound is
one of yours; otherwise it asks for a name first (a taken one gets a number
after it). *Don't ask again* turns the question off. Adding or removing voices
doesn't ask (both are undo steps), nor does the host loading a project;
closing the page loses nothing, as the session keeps the edits. The dialogs
are the page's own, not the browser's (a plugin's web view may not show
those).

**Preferences** (the gear beside the theme switch) are for the whole page,
not part of any sound (§13). For now: *Warn before leaving unsaved changes*
(on by default).

## 8. The keyboard, wheels, pedals and knobs

In a sound of several voices, a key that's down has the colours and numbers of
the voices playing it, side by side when there are several, and is grey when no
voice does.

The on-screen keyboard has pitch bend and mod wheel (drag them, or scroll over
the mod wheel as over a knob; Shift for fine steps) and a **Controls** row for
playing without a MIDI controller:

- **Pedals:** *Soft* (CC 67, key `B`), *Sostenuto* (CC 66, key `N`) and
  *Sustain* (CC 64, key `M`). A pedal is down while its button or key is held.
  With **Latch** on, a press toggles it instead: the way to hold a pedal with a
  mouse that's also playing the keys (touch screens can hold a pedal with one
  finger and play with another). Turning Latch off lets go of the pedals it
  held. Soft has no effect of its own: a synth or the matrix reads it as
  CC 67.
- **Two knobs** that each send channel pressure (aftertouch, the first's
  default) or any controller 0–119 (the second starts on CC 11, expression),
  chosen in the list beside it. Drag, scroll, arrow keys (Shift or
  PageUp/Down for other step sizes) or double-click to zero; changing what a
  knob sends zeroes the old target first.

All of it is MIDI the page sends itself, and it goes where a MIDI
controller's would: a controller the synth maps moves its parameter, and
MIDI learn (and the matrix's *Learn*) take a move of an on-screen knob or
wheel, so a CC can be mapped without any hardware. The wheels, pedals and
aftertouch knob also follow MIDI that comes in from a controller. In the
plugin they play through the plugin, but the DAW doesn't record them.

## 9. Tempo, the metronome and recording

The tempo bar has Play, BPM and the time signature, and *MIDI clock* (next to
the time signature) follows incoming MIDI clock: start, stop, continue and song
position, with the tempo measured from the clock. Space starts and stops the
clock. In the plugin it's a readout of the DAW's tempo instead.

**The metronome** is beside Play: *Click* turns it on (and starts the clock,
which it needs), and ▾ sets its sound (Click, Woodblock, Beep, Hi-hat), volume
and accent. It clicks on the meter's beats (each quarter in x/4, each eighth in
x/8), with the bar's first beat accented. It isn't part of any sound. In the
plugin it follows the DAW's transport and clicks only while the window is
open.

**Recording** (browser only; in the plugin, the DAW records). *Record*, beside
Play, or Shift+R records what you play until you press it again: the button
shows the time. The notes end there, and the take goes on until the sound has
faded (at most 10 seconds; the button says *Finishing*). Pressing it again, or
playing a new note, ends it at once. A synth without the keyboard bar has the
button in the header; a synth's own page doesn't have it yet.

Each take is three files with one name (the sound's, the date and time, and
the tempo):

- **WAV**: what you heard, without the metronome. Stereo, 24-bit, at the
  browser's sample rate.
- **MIDI**: the notes with their press and release velocity, pedals, wheels,
  controllers and aftertouch, and the tempo and time signature, a track per
  MIDI channel used. Every note is closed. What was held when the take began
  is there from its start.
- **Sound**: the preset or multi as the take's first note met it, as *Export*
  writes it.

The WAV and the MIDI start together. With the tempo clock running that's on
the bar line at or before Record, so both sit on a DAW's grid (the WAV is
silent up to where you pressed it); started after Record but before the first
note, the clock's start is bar 1. With the clock stopped they start at the
first note, or at once if something is already sounding.

The takes are listed, newest first, under the ▾ that appears beside Record:
listen, *Save all*, *WAV*, *MIDI*, *Sound* and *Discard*. They're kept in
memory only, 20 minutes in all: save the ones you want before closing the page
(it asks first if there are unsaved ones). With 20 minutes used, recording
stops; no take is dropped to make room.

What the MIDI doesn't have: moves of the page's controls and of controls
that are MIDI-learned (they're in the WAV; the take says so), and the notes
the arpeggiator and sequencer make, with what their automation does to them (it
has the keys you held, and the same synth and sound play the pattern from
them).

## 10. Editors: piano roll, shapes, EQ

**The piano roll** (the arpeggiator's and sequencer's patterns, API.md §4b):
click to add a note and drag to lengthen it; drag a note to move it, its right
end to resize it; double-click (or double-tap) removes it; right-click for its
chance. Keys: `,` and `.` select notes, arrows move the selected one,
Shift+←/→ change its length, Delete removes it. The lane underneath sets
velocity or chance per step. **Edit…** clears, copies and pastes patterns,
shifts them in time or by a chord tone, reverses, flips and doubles them. A
playhead follows the pattern while a phrase is playing.

**Generate…** draws a pattern from a seed with sliders for Density, Range,
Leaps, Repetition, Ties and Chords (what they do: API.md §4b). **New idea** draws from a new seed; after that, moving a slider (or
changing the length) redraws the same idea, until the pattern is edited by
hand. **Undo** brings back the pattern from before. The result is an ordinary
pattern: edit it, save it with the patch.

**Edit…** changes the notes and leaves the automation (below) alone, except
that copy and paste take it along and doubling repeats it.

**Held key: on/off**, in the sequencer's piano roll bar (*Key sound* in the Arp /
Sequencer panel, the same switch), silences the key you hold and leaves its
sequence playing. It can be switched while you hold it, and is saved with the
sound; *Key level* sets how loud it is when on.

**Automation** (what it is: API.md §4b) sits under the piano roll, step for
step. The sequencer and the arpeggiator each have their own. **Add automation**
picks what a curve moves: one control, the *Mod wheel* or *Bend wheel*, or *Mod
source* for several through the Modulation panel (**Add route…** adds one).
There can be four. Each has a strip showing its curve; click it, or ▸, to
unfold and edit it. What a curve moves is shared by all eight patterns; each
pattern has its own curves.

- **Draw** draws freehand. Snapped pitches are drawn as held levels.
- **Points:** drag a point to move it (across, it snaps to the Grid; Shift
  places freely), or the line between two to bend it. Double-click adds or
  removes a point. The buttons above set how the selected point goes to the
  next: *Step*, *Line*, *Ease in*, *Ease out*, *Ease in and out*. With pitch
  snapped, the points stay on pitches and only the way between them curves.
  Keys: `,` and `.` select, arrows move, Delete removes.
- **Steps** gives each step one level.
- **Set / Add:** the curve is the control's value, or moves it up and down from
  the knob. Switching between them keeps the sound as it is.
- **A wheel's curve** stands in for the wheel, for the notes it moves: whatever
  the wheel does in this sound, the curve does. With *Set* your own wheel does
  nothing to those notes; with *Add* both count. The wheels on the page don't
  move.
- **For the arpeggiator** the steps count from the start of the phrase, and the
  curves play in every Mode, not only *Pattern*; they belong to the pattern
  picked all the same.
- **Snap** (pitch): semitones, steps of the scale, or off.
- **Glide:** every jump slides, easing in and out, over part of a step. The
  drawn curve doesn't change. A slide starts on the step, so a note starting
  there slides too.
- **Length:** a loop of its own, against the pattern's; the dashed line shows
  where it repeats.
- **Notes follow:** whether a note that's been let go but still rings keeps
  moving with the curve. For pitch it keeps its pitch, unless changed.
- Right-click a point for its line or to delete it, or anywhere to clear the
  curve.

- **Record** arms a curve (one at a time). Hold a key so its sequence plays,
  then move the curve's own control, the **Bend** wheel or the **Mod** wheel,
  on the page or on a MIDI keyboard (in a DAW, too). You hear what you do, and
  it goes into the curve at the newest key's place, replacing only the part you
  play over. It's one undo step per take.
  - A take begins when you first move something. It ends when you let go of the
    control, the bend wheel springs back, or you let go of the key. The mod
    wheel can't be let go of: left still, it writes its level until it has been
    once round the loop, then stops, so it can't erase what it just recorded.
    Move it again for another take.
  - Snapped pitches land on whole pitches and on the Grid; everything else is
    kept as played (Grid *Off* keeps a pitch's timing too).
  - The wheels cover the curve's whole height; for a pitch, **Wheel range** sets
    how far they go, from ±1 semitone (or scale step) to ±1 octave (the page
    remembers). Bend at rest is no change, or
    where the knob is when the curve sets a control; Mod starts from no change,
    or from the bottom. While a curve is armed and a key plays, they don't do
    their usual job.
  - Another way of recording than the page's own **Record** (§9), which makes
    audio and MIDI files of what you play.
  - The control itself stays where it was: the move goes into the curve. A
    parameter moved by the DAW (its automation, or a knob mapped in the DAW)
    isn't recorded.
- **Grid:** the blocks of time Draw and Points work in, from a whole step to
  1⁄16 of one (¼ to begin with; the page remembers). The block under the pointer
  is lit, with the level it would get and what that does to the note there
  (*Step 7 to 7¼: +2 st, B3 → C♯4*; 7¼ is a quarter into step 7). A click draws
  exactly that block, a drag every block it touches, whole. Points show the
  place they'd go. Shift, or *Off*, ignores the grid; Steps always uses whole
  steps.
- **The window:** drag the bar under the curve to make it taller or shorter
  (double-click for the usual size; the page remembers). It scrolls with the
  wheel, the bars at its edges, or by dragging the piano or the step numbers.
  **Zoom** ↕ and ↔ look closer; Ctrl and the wheel, or a pinch, does ↕ around
  the pointer, Alt and the wheel ↔. **All** shows everything. The strip along
  the top numbers the steps and shows where the pattern's notes are.

**The piano** down the left of the sequencer's piano roll and of a pitch curve
shows which keys the rows are, counted from the key you last held (marked at its
left; for the arpeggiator, the lowest key held), with octaves in blue as on the keyboard: the scale's root, or C. Rows
are shaded as their keys are, whether or not the curve snaps. In the piano roll
the sequence's notes light the key they sound at: the nearest one, when a curve
bends them. On a pitch curve, whose middle row leaves notes where they are, the
lit key is where the curve is. A label by the pointer gives the interval and
the note.

While keys play, each one's playhead crosses the strips, the newest brightest.
A control with a curve on it wears its number, and its ring shows where the
curve has it. Turning a control that a curve is setting **pauses** the curve
until you press **Resume** on its strip, as in a DAW; that isn't saved with the
sound.

**The shape editor** (API.md §6a) draws a grid from the shape's length and the
time signature and snaps to sixteenths (Shift places freely):

- **Points:** click a point to show its handles and drag them to curve the
  lines on either side. Smooth points' handles move together; Alt/Option-drag
  moves one alone. Double-click (or double-tap) adds or removes a point.
  Right-click a point for smooth, corner, straight lines, step or delete.
  Keys: `,` and `.` select, arrows move, `S` smooths, `H` makes a step, Delete
  removes. Handle ends stay within the curve's range; a saved handle outside
  it shows pinned to the edge until it's dragged. An old curve (curvature
  points, API.md §6a) turns into handles the first time it's edited.
- **Steps:** paints step levels.
- **Curves…:** ready-made shapes, random steps and the release point.

A playhead shows the most recent voice's position while notes are sounding.

**The EQ** (API.md §8c) draws its response curve with a point per band: drag a
point (across is frequency, up and down a bell's gain), scroll on it for a
bell's Q or a cut's slope, double-click it to put it back. Behind the curve,
faintly, it shows the output's spectrum while the EQ is on screen (the
header's analyser's source); its *Spectrum* button turns that off.

## 11. Diagnostics

A player's keyboard, OS, browser or DAW can lose a note-off or deliver a key
twice, and that only shows up while playing. A small ▾ beside *Stop all sound*
opens a menu:

- **Diagnostics on / off** (off by default). On, pressing *Stop all sound*
  also makes a report: that's the moment something just went wrong.
- **Make a diagnostics report**, on or off.

The report opens in a box, copied to the clipboard where the page may (in the
plugin, the plugin copies it), selectable otherwise, with Download in the
browser. Send it with a description of what went wrong. What's in it: API.md
§10a.

## 12. In the plugin window

The plugin's window is this page, including a synth's own page. The
differences:

- The tempo area shows the DAW's tempo and time signature: no Play or Record
  button, no Web MIDI, no MIDI learn (map controllers with the DAW's own MIDI mapping).
- The on-screen keyboard plays through the plugin; meters and modulation rings
  show the plugin's output.
- Export and Import use the system's file dialogs.
- *Bypass FX* turns off when the window closes, so a sound is never left dry
  by accident.
- The sound is saved in the DAW project; presets and settings are shared by
  every copy of the synth on the computer (§13).

## 13. What's remembered where

| What | Browser | Plugin |
|---|---|---|
| The sound (every setting, the matrix, shapes, patterns) | the session, restored on return | the DAW project |
| Your presets and multis | this browser's storage | the synth's settings file |
| Theme, Preferences, diagnostics on/off, the metronome | this browser, shared by every synthkit synth on the site | the synth's settings file |
| Recorded takes (§9) | nowhere: gone when the page closes, unless saved | – |
| Spectrum pinned (`synthkit:spectrumPinned`), the EQ's spectrum (`synthkit:eqSpectrum`) | this browser | the synth's settings file |
| Per synth: chosen tabs, folded panels, Advanced switches, the keyboard's knob choices, the preset filter, a page's own settings (`sk.store`) | this browser | the synth's settings file |

The settings file is shared by every instance of the synth on the computer:
`%APPDATA%\synthkit\<id>\settings.json` on Windows,
`~/Library/Application Support/synthkit/<id>/settings.json` on a Mac and
`~/.config/synthkit/<id>/settings.json` on Linux. None of these settings is
part of a patch or a multi, except a multi's popovers being pinned (§5).
