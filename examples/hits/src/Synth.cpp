// synthkit Hits: the smallest synth that plays samples (API.md §5c). Three
// drum sounds from hits.pack, each played to its end whatever the key does.
#include <synthkit/synth.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace sk;

namespace {

enum Sound { Kick, Snare, Hat };

// Every key plays: C and C# the kick, D to F the snare, F# to B the hat.
Sound soundFor(int key) {
  const int k = key % 12;
  return k < 2 ? Kick : k < 6 ? Snare : Hat;
}

struct Clip {
  const unsigned char* pcm = nullptr;   // 16-bit, in the pack
  uint32_t frames = 0;
  float at(uint32_t i) const {
    if (i >= frames) return 0;
    int16_t v;
    std::memcpy(&v, pcm + 2 * static_cast<std::size_t>(i), 2);
    return static_cast<float>(v) / 32768.f;
  }
};

uint32_t read32(const unsigned char* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

}  // namespace

struct Hits;

struct HitsVoice : Voice {
  explicit HitsVoice(Hits& s) : synth(s) {}
  void prepare(const PrepareInfo& info) override { ratio = 48000.0 / info.sampleRate; }
  void start(const NoteOn& n, const StartInfo&) override;
  void render(VoiceContext& ctx, Buffer& out) override;
  bool active() const override { return pos < clip.frames; }

  Hits& synth;
  Clip clip;
  double ratio = 1, pos = 0;
  float gain = 0;
};

struct Hits : Synth {
  Param level, tune;
  std::vector<Clip> clips;

  void defineParams(ParamBuilder& b) override {
    level = b.add("level").name("Level").range(-24, 6).def(0).unit("dB").group("Hits");
    tune = b.add("tune").name("Tune").range(-12, 12).def(0).unit("st").group("Hits");
  }

  // The pack is there from here on, and stays put: point into it, don't copy.
  void prepare(const PrepareInfo&) override {
    clips.clear();
    const Pack p = pack();
    if (p.size < 8 || std::memcmp(p.data, "HITS", 4) != 0) return;
    const std::size_t count = read32(p.data + 4), body = 8 + 8 * count;
    if (count > 64 || body > p.size) return;
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t first = read32(p.data + 8 + 8 * i), frames = read32(p.data + 12 + 8 * i);
      if (body + 2 * (first + frames) > p.size) { clips.clear(); return; }
      clips.push_back({p.data + body + 2 * first, static_cast<uint32_t>(frames)});
    }
  }

  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<HitsVoice>(*this); }

  // A hat ends the one before it. With every voice busy the quietest goes,
  // not (as the kit would) the oldest one let go, which for drums is whatever
  // rings longest.
  int allocateVoice(const NoteOn& n, VoicePool& pool) override {
    using State = VoicePool::State;
    int quietest = -1;
    for (int i = 0; i < pool.size(); ++i) {
      const State s = pool.state(i);
      if (s != State::Held && s != State::Released) continue;
      if (soundFor(n.note) == Hat && soundFor(pool.note(i)) == Hat) pool.fadeOut(i);
      else if (quietest < 0 || pool.level(i) < pool.level(quietest)) quietest = i;
    }
    if (pool.activeCount() >= pool.limit() && quietest >= 0) pool.fadeOut(quietest);
    const int free = pool.findFree();
    return free >= 0 ? free : pool.defaultAllocate(n);
  }
};

void HitsVoice::start(const NoteOn& n, const StartInfo&) {
  const auto i = static_cast<std::size_t>(soundFor(n.note));
  clip = i < synth.clips.size() ? synth.clips[i] : Clip{};
  pos = 0;
  gain = 0.05f + 0.35f * n.vel * n.vel;
}

void HitsVoice::render(VoiceContext& ctx, Buffer& out) {
  const double step = ratio * std::exp2(ctx.get(synth.tune) / 12.0);
  const Ramp db = ctx.ramp(synth.level);
  const float from = dsp::dbToGain(db.from), to = dsp::dbToGain(db.to);
  for (int i = 0; i < out.frames; ++i, pos += step) {
    const auto k = static_cast<uint32_t>(pos);
    const float f = static_cast<float>(pos - k);
    const float g = dsp::lerp(from, to, static_cast<float>(i + 1) / static_cast<float>(out.frames));
    out.add(i, gain * g * dsp::lerp(clip.at(k), clip.at(k + 1), f));
  }
}

SK_SYNTH(Hits)
