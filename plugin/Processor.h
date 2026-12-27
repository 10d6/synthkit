// The plugin: a JUCE AudioProcessor around sk::Engine. This is the only place
// (with Editor and Settings) that knows about JUCE.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <synthkit/engine.h>
#include <synthkit/multi.h>

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

namespace skplugin {

class Processor;

// A host-visible parameter. The value lives in the engine's ParamStore (so
// the audio thread reads it lock-free); this only translates for the host.
//
// In a multi (API.md §5b) every part has the synth's parameters: part 1 keeps
// the plain IDs, part n > 1 is "p<n>." + the ID, named "P<n> " + the name.
class Parameter : public juce::AudioProcessorParameterWithID {
 public:
  Parameter(sk::ParamStore& store, int index, int part = 0);

  float getValue() const override;
  void setValue(float norm) override;
  float getDefaultValue() const override;
  juce::String getText(float norm, int maxLen) const override;
  float getValueForText(const juce::String& text) const override;
  int getNumSteps() const override;
  bool isDiscrete() const override;
  bool isBoolean() const override;
  juce::StringArray getAllValueStrings() const override;

  int index() const { return index_; }
  int part() const { return part_; }
  const sk::ParamSpec& spec() const { return store_.spec(index_); }

 private:
  sk::ParamStore& store_;
  int index_;
  int part_;
};

// A part's mute, solo or send, or a setting of the shared bus (part of the
// multi's layout, not of any engine; a part's level and pan are its patch's
// master and sk.pan, host parameters like the rest of its patch). The host
// sets the value here; the message thread applies it to the layout, and a
// change made in the window shows up here (Processor::syncMix).
class MixParameter : public juce::AudioProcessorParameterWithID {
 public:
  // Per part: Mute, Solo, Send. The bus (part -1): BusOn … BusDamping. The
  // master (kMaster): its level, pan and tune. The multi's EQ (kEq): the rest,
  // three per band (Freq, Gain, Q, for bands 1-3 in turn).
  enum Kind { Mute, Solo, Send, BusOn, BusSpace, BusLevel, BusDecay, BusSize, BusDamping, MasterLevel, MasterPan, MasterTune,
              EqOn, EqHp, EqHpSlope, EqLp, EqLpSlope, EqBandFreq, EqBandGain, EqBandQ, kinds };
  static constexpr int kMaster = -2;   // the part of the master's parameters (-1: the bus)
  static constexpr int kEq = -3;       // the part of the multi's EQ's parameters, except its bands'
  static constexpr int kEqBand0 = -10; // band b's: kEqBand0 - b
  MixParameter(int part, Kind kind);

  float getValue() const override { return norm_.load(std::memory_order_relaxed); }
  void setValue(float norm) override { norm_.store(juce::jlimit(0.f, 1.f, norm), std::memory_order_relaxed); }
  float getDefaultValue() const override;
  juce::String getText(float norm, int maxLen) const override;
  float getValueForText(const juce::String& text) const override;
  int getNumSteps() const override;
  bool isDiscrete() const override;
  bool isBoolean() const override { return kind_ == Mute || kind_ == Solo || kind_ == BusOn || kind_ == EqOn; }
  juce::StringArray getAllValueStrings() const override;

  int part() const { return part_; }
  Kind kind() const { return kind_; }
  float fromLayout(const sk::MultiLayout& l) const;                   // normalised
  void toLayout(float norm, sk::MultiLayout& l) const;

 private:
  float toNorm(double v) const;
  double fromNorm(float n) const;
  int band() const { return kEqBand0 - part_; }   // EqBand*: which band
  std::atomic<float> norm_{0};
  int part_;
  Kind kind_;
};

// A linked control's shared value in a multi (API.md §5b, Linked controls):
// "mix.link.<id>", named "Linked <name>", with the parameter's own range. One
// per entry in synth.json's "links", whether or not it's on the Linked bar
// (it does nothing while it isn't, or while linking is off). A move sets the
// parts that follow it at once (onSet), and the layout on the next tick.
class LinkParameter : public juce::AudioProcessorParameterWithID {
 public:
  LinkParameter(const sk::ParamSpec& spec, int link);

  float getValue() const override { return norm_.load(std::memory_order_relaxed); }
  void setValue(float norm) override;
  float getDefaultValue() const override { return static_cast<float>(spec_.toNorm(spec_.def)); }
  juce::String getText(float norm, int maxLen) const override;
  float getValueForText(const juce::String& text) const override;
  int getNumSteps() const override;
  bool isDiscrete() const override { return spec_.type != sk::ParamType::Float; }
  bool isBoolean() const override { return spec_.type == sk::ParamType::Toggle; }
  juce::StringArray getAllValueStrings() const override;

  int link() const { return link_; }
  const sk::ParamSpec& spec() const { return spec_; }
  // Sets the value without onSet (the layout already has it).
  void seed(float norm) { norm_.store(juce::jlimit(0.f, 1.f, norm), std::memory_order_relaxed); }
  std::function<void(int link, double value)> onSet;   // any thread, the audio thread too

 private:
  sk::ParamSpec spec_;
  int link_;
  std::atomic<float> norm_{0};
};

// What the editor shows in its meters. Written on the audio thread.
struct MeterSnapshot {
  int voices = 0;
  float limiterDb = 0, peak = 0;
  bool clip = false;                       // the mix went over 0 dBFS before the limiter
  std::array<float, sk::kMaxParts> parts{};   // each part's peak (a multi's voices)
  std::array<uint8_t, 128> keys{};           // the voices playing each key that's down (Multi::keyParts)
  double beat = 0, bpm = 120;
  bool playing = false;
  int num = 4, den = 4;
};

class Processor : public juce::AudioProcessor, private juce::Timer {
 public:
  Processor();
  ~Processor() override;

  // AudioProcessor ------------------------------------------------------------
  const juce::String getName() const override;
  bool acceptsMidi() const override { return true; }
  bool producesMidi() const override { return false; }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return 0; }
  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}

  bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
  void prepareToPlay(double sampleRate, int maxBlock) override;
  void releaseResources() override;
  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
  using AudioProcessor::processBlock;

  bool hasEditor() const override { return true; }
  juce::AudioProcessorEditor* createEditor() override;

  void getStateInformation(juce::MemoryBlock& dest) override;
  void setStateInformation(const void* data, int size) override;

  // For the editor (message thread) --------------------------------------------
  // The synth as a Multi (API.md §5b) when it has features.multi: part(i) is an
  // engine of it, and a plain synth has the one engine as part 0.
  bool isMulti() const { return multi_ != nullptr; }
  int partCount() const { return multi_ ? multi_->maxParts() : 1; }
  sk::Engine& engine(int part = 0) { return multi_ ? multi_->part(part) : *owned_; }
  sk::Multi* multi() { return multi_.get(); }
  std::mutex& engineLock() { return engineMutex_; }
  // Part-major: part * paramsPerPart() + the engine's parameter index.
  const std::vector<Parameter*>& params() const { return params_; }
  int paramsPerPart() const { return perPart_; }
  std::size_t slot(int part, int index) const { return static_cast<std::size_t>(part * perPart_ + index); }

  // A change made in the plugin window: applied and reported to the host.
  void setParamFromUi(int part, int index, double value);
  void gesture(int part, int index, bool starting);
  // Patch JSON from the window (preset load). Returns the engine's result.
  sk::LoadResult loadPatchFromUi(int part, const sk::Json& patch);
  // The window's zone editor, and loading a whole multi into it.
  void setLayoutFromUi(const sk::Json& layout);
  sk::LoadResult loadMultiFromUi(const sk::Json& multi);
  // The multi as the window needs it (patches and layout), and bumped when
  // the host changed the layout (a part's level, mute… automated).
  sk::Json multiJson();
  uint32_t layoutSerial() const { return layoutSerial_.load(); }
  sk::Json layoutJson();
  // Tell the host every parameter may have changed (after a patch load).
  void notifyAllParams();

  // MIDI from the on-screen keyboard; played at the start of the next block.
  void queueUiMidi(uint8_t status, uint8_t d1, uint8_t d2);

  // The plugin window's own notes: the preset it shows and whether it's
  // changed. Stored in the DAW project with the patch.
  juce::var uiState() const;
  void setUiState(const juce::var& ui);

  // Bumped whenever the host loads a state, so an open window reloads.
  uint32_t stateSerial() const { return stateSerial_.load(); }

  MeterSnapshot meters();  // takes (and resets) the peak and engine stats
  // Copies the most recent output samples (oldest first).
  void readScope(float* dest, int n) const;

  static constexpr int kScopeSize = 1024;

 private:
  // Parameters the engine moved (mapped MIDI controllers, ctx.setParam):
  // told to the host on the message thread, so it records and shows them.
  void timerCallback() override;

  void syncMix();
  void seedMix();   // the mix parameters from the layout, after a load
  // Linked controls (API.md §5b): which parts follow each one, from the layout
  // (for LinkParameter::onSet), and the host told that those parts' own
  // parameters may have moved.
  void refreshLinksLocked();
  void notifyLinkedParams();
  // With engineMutex_ held: the layout takes the host's mix values that moved
  // since they last agreed (true if any did), and the reverse after a load.
  bool pullHostMixLocked();
  void seedMixLocked();
  // Mute, solo and send of the parts past the layout's (host parameters all
  // the same, which a multi doesn't save): kept in the plugin's state.
  sk::Json unusedMixLocked() const;
  void applyUnusedMixLocked(const sk::Json& slots);

  std::unique_ptr<sk::Engine> owned_;    // a synth without features.multi
  std::unique_ptr<sk::Multi> multi_;
  std::vector<Parameter*> params_;
  int perPart_ = 0;
  std::vector<MixParameter*> mix_;       // part * kinds + kind
  std::vector<float> mixAgreed_;         // what the host's parameter and the layout last agreed on
  std::vector<LinkParameter*> links_;    // one per linkable control
  std::vector<float> linkAgreed_;
  std::array<std::atomic<uint32_t>, sk::kMaxLinks> linkFollow_{};   // bit p: part p follows link k
  std::atomic<uint32_t> layoutSerial_{0};
  std::vector<std::atomic<bool>> inGesture_;
  mutable std::mutex engineMutex_;   // non-audio engine calls (patches, mod, custom)
  mutable std::mutex uiStateMutex_;
  juce::var uiState_;
  std::atomic<uint32_t> stateSerial_{0};

  std::vector<sk::MidiEvent> events_;
  juce::AbstractFifo uiFifo_{512};
  std::array<std::array<uint8_t, 3>, 512> uiMidi_{};

  std::array<std::atomic<float>, kScopeSize> scope_{};
  std::atomic<int> scopePos_{0};
  std::atomic<float> peak_{0};
  std::atomic<int> voices_{0};
  std::atomic<float> limiterDb_{0};
  std::atomic<double> beat_{0}, bpm_{120};
  std::atomic<bool> playing_{false};
  std::atomic<int> num_{4}, den_{4};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Processor)
};

}  // namespace skplugin
