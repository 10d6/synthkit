#pragma once

// Scales and tunings (API.md §4c). One kind of thing covers both: a Scale says
// which keys belong to it and exactly how high each of them sounds, so Major,
// Bayati and 19 equal steps are the same type.
//
// Everything musical (keeping keys in the scale, the Interval, the arpeggiator's
// octaves, the sequencer's scale steps) is counted in keys; scalePitch() turns a
// key into its pitch once, at the end. A note is always known by its key.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "synthkit/json.h"

namespace sk {

inline constexpr int kMaxScaleNotes = 128;
inline constexpr int kScaleSlots = 4;   // scales a patch can hold, A…D (sk.scaleSlot)

// The part the audio thread reads: plain data, copied without allocating.
struct Scale {
  int n = 0;             // notes per period
  int keys = 12;         // keys per period: 12 is the piano layout, else every step has a key
  double period = 1200;  // cents after which it repeats (1200 is an octave)
  std::array<int16_t, kMaxScaleNotes> key{};   // ascending, 0…keys-1; the first is 0, the root
  std::array<float, kMaxScaleNotes> cents{};   // each one's height above the root

  bool pianoLayout() const { return keys == 12; }
  // Keys to the octave, or to the repeat nearest one: what the arpeggiator's
  // octaves move by.
  int octaveKeys() const;
  // Near enough to piano tuning for sk.counter, whose rules are about
  // consonances counted in semitones.
  bool nearPiano() const;
};

// All twelve keys as a piano has them: what plays when no scale is chosen.
const Scale& pianoScale();

// The exact pitch, as a fractional MIDI note, of `key` in that scale with its
// root on `root` (0 = C … 11 = B). The root above middle C keeps its piano
// pitch and everything is measured from there. depth 0…1 goes from piano
// tuning to the scale (piano layout only). A key outside the scale has its
// piano pitch.
double scalePitch(const Scale& s, int root, int key, double depth = 1);
// Where `key` goes to stay in the scale: the nearest of its keys, ties down.
int scaleSnap(int key, const Scale& s, int root);
// `key` moved `steps` steps along the scale (sk.interval). A key outside it
// moves as far as the scale note it snaps to, so it stays outside. Not clamped.
int scaleStep(int key, int steps, const Scale& s, int root);
// The key `degrees` scale steps from `key`, counting from the scale note at or
// below it (the sequencer's rows). 0 is the key itself.
int scaleRow(int key, int degrees, const Scale& s, int root);

// A scale with its root and what a player is told about it: what patches and
// multis store, whole, so a sound never changes when the library does.
struct ScaleSetting {
  bool on = false;       // false: none chosen (piano tuning, or a multi's scale)
  int root = 0;          // 0 = C … 11 = B
  Scale scale;
  std::string name, group, kind, source;   // kind: "theory", "measured" or "composed"
  std::vector<float> original;             // the cents before the player shaded any (empty: untouched)
};
// {"root": 2, "scale": {"name", "group", "kind", "source", "keys", "period",
// "notes": [[key, cents]…], "original": […]}}; null when none is chosen. On
// loading, "scale" may also be a library name ("Bayati").
Json scaleToJson(const ScaleSetting& s);
// False, with a reason, if the scale can't be used; `out` is then "none".
bool scaleFromJson(const Json& j, ScaleSetting& out, std::string* why = nullptr);

// The library, in the order a picker shows it. Not for the audio thread.
const std::vector<ScaleSetting>& scaleLibrary();
const ScaleSetting* findScale(std::string_view name);   // nullptr if there's none

}  // namespace sk
