#pragma once
// The metronome (API.md §7): clicks on the meter's beats while the transport
// plays, with the bar's first beat accented. It isn't part of any sound: an
// adapter sets it on whichever object makes the output (an Engine, or the
// Multi; a Multi's parts never click on their own), and the page keeps it as
// a setting, like the theme.
namespace sk {

inline constexpr const char* kMetronomeSounds[] = {"Click", "Woodblock", "Beep", "Hi-hat"};
inline constexpr int kMetronomeSoundCount = static_cast<int>(sizeof(kMetronomeSounds) / sizeof(kMetronomeSounds[0]));

struct MetronomeSettings {
  bool on = false;
  int sound = 0;            // kMetronomeSounds
  float volumeDb = -6.f;    // -40…0: the click's own level, whatever the sound's master
  bool accent = true;       // the bar's first beat higher and louder
};

}  // namespace sk
