// Internal: the sequencer's automation (API.md §4b): curves drawn against a
// pattern's steps that move a parameter or act as a mod source, for each
// key's lane on its own. This file holds the data and the maths; seq.cpp
// knows where each lane is, modulation.cpp applies the result.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "synthkit/json.h"
#include "synthkit/params.h"

namespace sk::detail {

constexpr int kAutoLayers = 4;        // automations a patch can hold
constexpr int kAutoMaxPoints = 256;   // per curve
constexpr int kAutoMaxLen = 64;       // steps

enum class AutoLine : uint8_t { Line = 0, Step = 1, SCurve = 2 };   // from a point to the next
enum class AutoSnap : uint8_t { Semitones, Scale, Off };
enum class AutoFollow : uint8_t { Tail, Held, Start };

struct AutoPoint {
  float x = 0;                        // in steps
  float y = 0;                        // as saved: the parameter's units, or 0…1 / -1…1
  AutoLine line = AutoLine::Line;
  float bend = 0;                     // Line: -1…1, eases out or in; SCurve: 0…1, how sharp
  float v = 0;                        // y in the units the engine interpolates (knob travel)
};

struct AutoCurve {
  std::vector<AutoPoint> pts;         // empty: nothing drawn, so it does nothing
  // The value at x steps. glide: how many steps a jump after a held level takes.
  float eval(float x, float glide) const;
};

struct AutoLayer {
  bool used = false;
  std::string target;                 // parameter ID; empty: only a mod source
  int param = -1;                     // resolved; -1 with a target: unknown here, so ignored
  bool pitch = false;                 // sk.pitch: values in semitones (or scale steps)
  bool set = true;                    // Set replaces the knob; Add moves it
  AutoSnap snap = AutoSnap::Semitones;   // Scale: values count steps of the scale being played
  AutoFollow follow = AutoFollow::Tail;
  float glide = 0;                    // steps
  int len = 0;                        // its own loop in steps; 0: the pattern's
  bool keys = false;                  // moves the key itself too
  bool on = true;
  bool paused = false;                // the page: its knob was turned by hand. Not saved in patches.
  bool active() const { return used && on && !paused && (target.empty() || param >= 0); }
};

// What automation does to one voice (or to the global values) this block.
struct AutoValues {
  struct Item { int param = -1; bool set = true; float v = 0; float w = 1; };   // v: knob travel (Add: an offset); w: its weight
  std::array<Item, kAutoLayers> items{};
  int n = 0;
  std::array<float, kAutoLayers> src{};   // the mod sources arp.auto1…4
};

using AutoLayers = std::array<AutoLayer, kAutoLayers>;
inline bool autoAny(const AutoLayers& l) { return l[0].used || l[1].used || l[2].used || l[3].used; }
using AutoCurves = std::array<AutoCurve, kAutoLayers>;   // one pattern's

// A parameter the sequencer reads itself as a step plays can't follow a curve
// that is evaluated per voice.
bool autoTargetAllowed(const std::string& id);

void autoSaveLayers(const AutoLayers& l, Json& bank);             // "auto": [...]
void autoLoadLayers(const Json& bank, AutoLayers& l);
void autoSaveCurves(const AutoCurves& c, Json& pattern);          // "auto": {"1": [...]}
void autoLoadCurves(const Json& pattern, AutoCurves& c);
// Look the targets up in this synth, and work out each point's v.
void autoResolve(AutoLayers& l, AutoCurves* patterns, int nPatterns, const ParamStore& store);

}  // namespace sk::detail
