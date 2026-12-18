// synthkit Basic: a two-oscillator subtractive synth used to exercise the
// kit. Everything here goes through the public API only (API.md).
#include <synthkit/synth.h>

#include <algorithm>
#include <cmath>

using namespace sk;

struct Basic;

// ---- the organ (Osc 1's Organ wave): a tonewheel organ's drawbars, one
// wavetable per registration. The nine drawbars are harmonics of the 16' tone.
constexpr int kOrganTable = 2048;
constexpr int kDrawbarHarmonic[9] = {1, 3, 2, 4, 6, 8, 10, 12, 16};   // 16' 5 1/3' 8' 4' 2 2/3' 2' 1 3/5' 1 1/3' 1'
struct Registration { const char* name; int bars[9]; };
constexpr Registration kRegistrations[] = {
    {"88 8000 000 Jazz", {8, 8, 8, 0, 0, 0, 0, 0, 0}},
    {"88 8800 000 Gospel", {8, 8, 8, 8, 0, 0, 0, 0, 0}},
    {"83 8000 000 Ballad", {8, 3, 8, 0, 0, 0, 0, 0, 0}},
    {"00 8000 000 Flute", {0, 0, 8, 0, 0, 0, 0, 0, 0}},
    {"68 8600 000 Mellow", {6, 8, 8, 6, 0, 0, 0, 0, 0}},
    {"88 8888 888 Full", {8, 8, 8, 8, 8, 8, 8, 8, 8}},
};
constexpr int kRegistrationCount = static_cast<int>(sizeof(kRegistrations) / sizeof(kRegistrations[0]));

struct BasicVoice : Voice {
  explicit BasicVoice(Basic& s) : synth(s) {}

  void prepare(const PrepareInfo& info) override {
    float sr = static_cast<float>(info.sampleRate);
    invSr = 1.f / sr;
    percFall = std::exp(-1.f / (0.3f * sr));    // percussion: a third of a second
    clickFall = std::exp(-1.f / (0.0025f * sr)); // key click: a few milliseconds
    clickHp.prepare(sr);
    clickHp.set(1800);
    osc1.prepare(sr);
    osc2.prepare(sr);
    sub.prepare(sr);
    ladder.prepare(sr);
    svf.prepare(sr);
  }

  void start(const NoteOn& n, const StartInfo& s) override;
  void render(VoiceContext& ctx, Buffer& out) override;

  Basic& synth;
  dsp::Osc osc1, osc2, sub;
  dsp::Noise noise;
  dsp::Ladder ladder;
  dsp::Svf svf;
  float drift = 0, driftTarget = 0;
  int driftClock = 0;
  // The organ: the wavetable's phase (at the 16' pitch), percussion and key click.
  float invSr = 1.f / 48000, organPhase = 0, percPhase = 0, perc = 0, percFall = 0, click = 0, clickFall = 0;
  dsp::OnePole clickHp;
};

struct Basic : Synth {
  Param wave1, pw1, wave2, semi2, fine2, level2, subLevel, noiseLevel, drift, fm;
  Param drawbars, percussion, keyClick;
  Param chorusOn, chorusMode, chorusRate, chorusDepth, chorusMix;
  Param rotaryOn, rotarySpeed, rotaryDrive, rotarySpread;
  Param filterType, cutoff, reso, drive, keytrack, envAmount, filterVel;
  Param delayOn, delayMix, delayTime, delayFeedback, delayTone;
  Param reverbOn, reverbMix, reverbSpace, reverbDecay;
  Param eqOn, eqHp, eqHpSlope, eqLp, eqLpSlope;
  Param eqFreq[dsp::kEqBands], eqGain[dsp::kEqBands], eqQ[dsp::kEqBands];

  void defineParams(ParamBuilder& b) override {
    const std::vector<std::string> waves = {"Saw", "Square", "Triangle", "Sine"};
    // Osc 1 also has the Organ (its drawbars below); new choices go last, so patches keep theirs.
    std::vector<std::string> waves1 = waves;
    waves1.push_back("Organ");
    wave1 = b.add("osc1.wave").name("Osc 1 Wave").choices(waves1).group("Oscillators");
    pw1 = b.add("osc1.pw").name("Osc 1 Pulse Width").range(0.05, 0.95).def(0.5).modulatable().group("Oscillators");
    wave2 = b.add("osc2.wave").name("Osc 2 Wave").choices(waves).group("Oscillators");
    semi2 = b.add("osc2.semi").name("Osc 2 Semitones").range(-24, 24).integer().def(0).unit("st").group("Oscillators");
    fine2 = b.add("osc2.fine").name("Osc 2 Fine").range(-50, 50).def(7).unit("ct").group("Oscillators");
    level2 = b.add("osc2.level").name("Osc 2 Level").range(0, 1).def(0.5).modulatable().group("Oscillators");
    subLevel = b.add("sub.level").name("Sub Level").range(0, 1).def(0).modulatable().group("Oscillators");
    noiseLevel = b.add("noise.level").name("Noise").range(0, 1).def(0).modulatable().group("Oscillators");
    drift = b.add("drift").name("Drift").range(0, 1).def(0.2).group("Oscillators");
    // FM: Osc 2 modulates the phase of Osc 1's Sine (an electric piano, bells).
    fm = b.add("fm.amount").name("FM Amount").range(0, 1).def(0).modulatable().group("Oscillators");

    std::vector<std::string> regs;
    for (const auto& r : kRegistrations) regs.push_back(r.name);
    drawbars = b.add("organ.drawbars").name("Drawbars").choices(regs).group("Organ");
    percussion = b.add("organ.perc").name("Percussion").choices({"Off", "2nd", "3rd"}).group("Organ");
    keyClick = b.add("organ.click").name("Key Click").range(0, 1).def(0.3).group("Organ");

    filterType = b.add("filter.type").name("Filter Type").choices({"Ladder", "SVF Low", "SVF High", "SVF Band"}).group("Filter");
    cutoff = b.add("filter.cutoff").name("Cutoff").range(20, 20000).log().def(2400).unit("Hz").modulatable().group("Filter")
                 .cc(74);   // a keyboard's brightness knob (API.md §3)
    reso = b.add("filter.reso").name("Resonance").range(0, 1).def(0.25).modulatable().group("Filter");
    drive = b.add("filter.drive").name("Drive").range(0, 24).def(0).unit("dB").modulatable().group("Filter");
    keytrack = b.add("filter.keytrack").name("Key Track").range(0, 1).def(0.5).group("Filter");
    envAmount = b.add("filter.env").name("Env Amount").range(-1, 1).def(0.35).modulatable().group("Filter");
    filterVel = b.add("filter.velocity").name("Velocity").range(0, 1).def(0.3).group("Filter");

    // Each effect's power (the ⏻ in its panel's title: layout.json "power"). Off, it costs nothing.
    delayOn = b.add("delay.on").name("Delay On").toggle().def(1).group("Delay");
    delayMix = b.add("delay.mix").name("Delay Mix").range(0, 1).def(0.15).modulatable().group("Delay");
    delayTime = b.add("delay.time").name("Delay Time").choices({"1/4", "1/8.", "1/8", "1/8T", "1/16"}).def(1).group("Delay");
    delayFeedback = b.add("delay.feedback").name("Feedback").range(0, 0.9).def(0.35).group("Delay");
    delayTone = b.add("delay.tone").name("Delay Tone").range(500, 16000).log().def(4000).unit("Hz").group("Delay");

    std::vector<std::string> spaces;
    for (const auto& sp : dsp::kReverbSpaces) spaces.push_back(sp.name);
    reverbOn = b.add("reverb.on").name("Reverb On").toggle().def(1).group("Reverb");
    reverbMix = b.add("reverb.mix").name("Reverb Mix").range(0, 100).def(0).unit("%").group("Reverb");
    reverbSpace = b.add("reverb.space").name("Reverb Space").choices(spaces).def(2).group("Reverb");
    reverbDecay = b.add("reverb.decay").name("Reverb Decay").range(0.25, 4).log().def(1).unit("x").group("Reverb");

    // Chorus or ensemble (a string machine's), after the EQ. Off by default.
    chorusOn = b.add("chorus.on").name("Chorus On").toggle().def(0).group("Chorus");
    chorusMode = b.add("chorus.mode").name("Chorus Mode").choices({"Chorus", "Ensemble"}).group("Chorus");
    chorusRate = b.add("chorus.rate").name("Chorus Rate").range(0.1, 5).log().def(0.6).unit("Hz").group("Chorus");
    chorusDepth = b.add("chorus.depth").name("Chorus Depth").range(0, 1).def(0.5).group("Chorus");
    chorusMix = b.add("chorus.mix").name("Chorus Mix").range(0, 1).def(0.5).group("Chorus");
    // A rotary speaker (an organ's), after the chorus. Off by default.
    rotaryOn = b.add("rotary.on").name("Rotary On").toggle().def(0).group("Rotary");
    rotarySpeed = b.add("rotary.speed").name("Rotary Speed").choices({"Slow", "Fast"}).group("Rotary");
    rotaryDrive = b.add("rotary.drive").name("Rotary Drive").range(0, 1).def(0.2).group("Rotary");
    rotarySpread = b.add("rotary.spread").name("Rotary Spread").range(0, 1).def(0.8).group("Rotary");

    // The EQ (dsp::Eq, API.md §8c), before the delay and reverb. Off by
    // default, so a patch from before it sounds the same.
    const std::vector<std::string> slopes(dsp::kEqSlopeNames, dsp::kEqSlopeNames + dsp::kEqSlopes);
    eqOn = b.add("eq.on").name("EQ On").toggle().def(0).group("EQ");
    eqHp = b.add("eq.hp").name("EQ High-pass").range(20, 5000).log().def(20).unit("Hz").group("EQ");
    eqHpSlope = b.add("eq.hp.slope").name("EQ High-pass Slope").choices(slopes).def(1).group("EQ");
    eqLp = b.add("eq.lp").name("EQ Low-pass").range(100, 20000).log().def(20000).unit("Hz").group("EQ");
    eqLpSlope = b.add("eq.lp.slope").name("EQ Low-pass Slope").choices(slopes).def(1).group("EQ");
    const char* bands[dsp::kEqBands] = {"low", "mid", "high"};
    const char* names[dsp::kEqBands] = {"Low", "Mid", "High"};
    const dsp::Eq::Settings defs;
    for (int k = 0; k < dsp::kEqBands; ++k) {
      const std::string id = std::string("eq.") + bands[k], name = std::string("EQ ") + names[k];
      eqFreq[k] = b.add(id + ".freq").name(name + " Freq").range(20, 20000).log().def(defs.band[k].freqHz).unit("Hz").group("EQ");
      eqGain[k] = b.add(id + ".gain").name(name + " Gain").range(-dsp::kEqMaxGainDb, dsp::kEqMaxGainDb).def(0).unit("dB").group("EQ");
      eqQ[k] = b.add(id + ".q").name(name + " Q").range(0.3, 12).log().def(defs.band[k].q).group("EQ");
    }
  }

  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<BasicVoice>(*this); }

  // ---- messages (API.md §9b): the page's "Clear echoes" button empties the
  // delay, and the engine answers so the button can show it happened.
  MessageId clearDelay, delayCleared;
  DiagId arpSwitched;   // a finding for the diagnostics report (API.md §10a)
  bool clearPending = false;

  void defineMessages(MessageBuilder& b) override {
    clearDelay = b.add("delay.clear");
    delayCleared = b.add("delay.cleared");
    arpSwitched = b.diag("arp.switched");
  }

  // Keyswitches (synth.json "keyswitches", API.md §4): C1 turns the
  // arpeggiator or sequencer off, C#1 turns back on whichever was on last
  // (as a preset, the page or C1 left it; the arpeggiator if neither ever
  // was). They're swallowed here, so they make no sound.
  Param arpOn;
  int arpLast = 1;   // the last arp.on that wasn't Off: 1 arpeggiator, 2 sequencer
  void processEvents(EventContext& ctx) override {
    for (auto& m : ctx.messages())
      if (m.is(clearDelay)) clearPending = true;
    if (ctx.choice(arpOn) != 0) arpLast = ctx.choice(arpOn);
    for (auto& e : ctx.in()) {
      if (e.keyswitch) {
        if (e.isNoteOn()) {
          const int to = e.note == 25 ? arpLast : 0;
          ctx.setParam(arpOn, to);
          ctx.diag(arpSwitched, e.note, static_cast<float>(to), e.channel);   // which key, and what arp.on became
        }
        continue;
      }
      ctx.out(e);
    }
  }

  // ---- global: tempo-synced stereo delay
  dsp::Delay dl, dr;
  dsp::OnePole tl, tr, dcl, dcr;
  dsp::Smoother time;
  dsp::FxSwitch delayFx, reverbFx, eqFx;   // power and the A/B bypass, faded (API.md §8)

  // ---- the organ's wavetables, one period of the 16' tone each (one extra sample for interpolation)
  float organ[kRegistrationCount][kOrganTable + 1] = {};

  // ---- global: chorus / ensemble, after the EQ
  dsp::Delay chL, chR;
  dsp::FxSwitch chorusFx;
  double chPhase = 0, chVib = 0;

  // ---- global: the rotary speaker, after the chorus: a horn (above 800 Hz, with
  // Doppler) and a drum (below), each speeding up and slowing down at its own pace
  dsp::Delay hornDelay;
  dsp::OnePole xoverA, xoverB;
  dsp::Smoother hornHz, drumHz;
  dsp::FxSwitch rotaryFx;
  double hornPhase = 0, drumPhase = 0;

  // ---- global: the EQ, first (dsp::Eq, API.md §8c)
  dsp::Eq eq;
  float dryL[kControlBlock], dryR[kControlBlock];
  float sr = 48000;

  // ---- global: a reverb after the delay (dsp::Reverb, API.md §8b). In a multi
  // playing into the shared bus (§5b) it stands aside: the kit sends this
  // part's output to the multi's Room (its one reverb) instead.
  dsp::Reverb reverb;
  float revL[kControlBlock], revR[kControlBlock], wetL[kControlBlock], wetR[kControlBlock];

  void prepare(const PrepareInfo& info) override {
    arpOn = info.param("arp.on");
    reverb.prepare(static_cast<float>(info.sampleRate));   // allocates: here only
    sr = static_cast<float>(info.sampleRate);
    dl.prepare(sr, 2.5f);
    dr.prepare(sr, 2.5f);
    tl.prepare(sr); tr.prepare(sr);
    dcl.prepare(sr); dcr.prepare(sr);
    dcl.set(15); dcr.set(15);
    time.prepare(sr, 60);
    time.reset(0.25f * sr);
    delayFx.prepare(sr);
    reverbFx.prepare(sr);
    eqFx.prepare(sr);
    eq.prepare(sr);
    chL.prepare(sr, 0.05f);
    chR.prepare(sr, 0.05f);
    chorusFx.prepare(sr);
    chorusFx.reset(false);   // off by default: starting on, it would fade out over every sound's first 10 ms
    hornDelay.prepare(sr, 0.01f);
    xoverA.prepare(sr); xoverB.prepare(sr);
    xoverA.set(800); xoverB.set(800);
    hornHz.prepare(sr, 700);    // the horn gets up to speed in about a second,
    drumHz.prepare(sr, 3500);   // the heavier drum in several
    hornHz.reset(0.8f);
    drumHz.reset(0.67f);
    rotaryFx.prepare(sr);
    rotaryFx.reset(false);
    // The drawbars: each harmonic -3 dB per step down from 8, peak-normalised per registration.
    for (int r = 0; r < kRegistrationCount; ++r) {
      float peak = 0;
      for (int i = 0; i < kOrganTable; ++i) {
        double v = 0;
        for (int k = 0; k < 9; ++k) {
          const int bar = kRegistrations[r].bars[k];
          if (bar > 0)
            v += std::pow(10.0, -(8 - bar) * 3.0 / 20.0) * std::sin(2.0 * dsp::kPi * kDrawbarHarmonic[k] * i / kOrganTable);
        }
        organ[r][i] = static_cast<float>(v);
        peak = std::max(peak, std::fabs(organ[r][i]));
      }
      for (int i = 0; i < kOrganTable; ++i) organ[r][i] *= 0.5f / peak;   // a full chord of drawbars sums high
      organ[r][kOrganTable] = organ[r][0];
    }
  }

  void processGlobal(GlobalContext& ctx, Buffer& io) override {
    static const Division divs[] = {Division::Quarter, Division::Eighth.dotted(), Division::Eighth,
                                    Division::Eighth.triplet(), Division::Sixteenth};
    processEq(ctx, io);
    processChorus(ctx, io);
    processRotary(ctx, io);
    float mix = ctx.get(delayMix);
    float fb = ctx.get(delayFeedback);
    tl.set(ctx.get(delayTone));
    tr.set(ctx.get(delayTone));
    delayFx.set(ctx.on(delayOn) && !ctx.fxBypassed());
    const bool cleared = clearPending;
    if (clearPending || delayFx.stopped()) {
      // Emptied on request, or once it's off and faded: turned back on, it starts clean.
      clearPending = false;
      dl.reset();
      dr.reset();
      tl.reset(); tr.reset(); dcl.reset(); dcr.reset();   // their memory would echo too
      if (cleared) ctx.post(delayCleared, {static_cast<float>(ctx.transport().beat)});
    }
    double beats = divs[ctx.choice(delayTime)].length(ctx.transport());
    time.setTarget(static_cast<float>(std::min(2.4, beats * ctx.transport().secondsPerBeat()) * sr));
    if (delayFx.active()) {
      for (int i = 0; i < io.frames; ++i) {
        float t = time.next();
        float l = io.left[i], r = io.right[i];
        // Ping-pong: left echo feeds right and vice versa.
        float el = dl.read(t), er = dr.read(t);
        dl.write(dcl.highpass(tl.lowpass(l + er * fb)));
        dr.write(dcr.highpass(tr.lowpass(r * 0.3f + el * fb)));
        const float w = mix * delayFx.next();
        io.left[i] = l + el * w;
        io.right[i] = r + er * w;
      }
    }
    processReverb(ctx, io);
  }

  // An insert: off (or bypassed) it crossfades back to the dry sound, then
  // costs nothing; turned on again, it starts clean.
  void processEq(GlobalContext& ctx, Buffer& io) {
    eqFx.set(ctx.on(eqOn) && !ctx.fxBypassed());
    if (eqFx.stopped()) eq.reset();
    if (!eqFx.active()) return;
    dsp::Eq::Settings st;
    st.lowCutHz = ctx.get(eqHp);
    st.lowCutSlope = ctx.choice(eqHpSlope);
    st.highCutHz = ctx.get(eqLp);
    st.highCutSlope = ctx.choice(eqLpSlope);
    for (int k = 0; k < dsp::kEqBands; ++k) st.band[k] = {ctx.get(eqFreq[k]), ctx.get(eqGain[k]), ctx.get(eqQ[k])};
    for (int at = 0; at < io.frames; at += kControlBlock) {
      const int n = std::min(kControlBlock, io.frames - at);
      float* l = io.left + at;
      float* r = io.right + at;
      std::copy(l, l + n, dryL);
      std::copy(r, r + n, dryR);
      eq.process(st, l, r, n);
      for (int i = 0; i < n; ++i) {
        const float g = eqFx.next();
        if (g == 1.f) continue;
        l[i] = dryL[i] + (l[i] - dryL[i]) * g;
        r[i] = dryR[i] + (r[i] - dryR[i]) * g;
      }
    }
  }

  // Chorus: two taps, a quarter-cycle apart for width. Ensemble (a string
  // machine's): three taps a third of a cycle apart, a slow sweep plus a
  // faster shimmer, spread across both sides. An insert: dry + (wet - dry) * on.
  void processChorus(GlobalContext& ctx, Buffer& io) {
    chorusFx.set(ctx.on(chorusOn) && !ctx.fxBypassed());
    if (chorusFx.stopped()) { chL.reset(); chR.reset(); }
    if (!chorusFx.active()) return;
    const bool ensemble = ctx.choice(chorusMode) == 1;
    const double rate = ctx.get(chorusRate), vib = ensemble ? 6.0 : 0.0;
    const float depth = ctx.get(chorusDepth), mix = ctx.get(chorusMix);
    const float base = (ensemble ? 0.010f : 0.007f) * sr, sweep = depth * (ensemble ? 0.004f : 0.003f) * sr,
                shimmer = depth * 0.0004f * sr;
    constexpr double third = 1.0 / 3.0;
    for (int i = 0; i < io.frames; ++i) {
      const float l = io.left[i], r = io.right[i];
      chL.write(l);
      chR.write(r);
      chPhase += rate / sr;
      chPhase -= std::floor(chPhase);
      chVib += vib / sr;
      chVib -= std::floor(chVib);
      auto tap = [&](dsp::Delay& d, double offset) {
        const float slow = static_cast<float>(std::sin(dsp::kTwoPi * (chPhase + offset)));
        const float fast = static_cast<float>(std::sin(dsp::kTwoPi * (chVib + offset)));
        return d.read(base + sweep * slow + shimmer * fast);
      };
      float wl, wr;
      if (ensemble) {
        const float a = tap(chL, 0), b = 0.5f * (tap(chL, third) + tap(chR, third)), c = tap(chR, 2 * third);
        wl = 0.6f * a + 0.4f * b;
        wr = 0.6f * c + 0.4f * b;
      } else {
        wl = tap(chL, 0);
        wr = tap(chR, 0.25);
      }
      // Wet beside dry, at equal loudness as the mix turns up.
      const float g = mix * chorusFx.next();
      io.left[i] = l * (1.f - 0.5f * g) + wl * 0.7f * g;
      io.right[i] = r * (1.f - 0.5f * g) + wr * 0.7f * g;
    }
  }

  // The rotary speaker: a little overdrive, a crossover at 800 Hz, the horn
  // (Doppler and level as it turns) and the drum (level), heard by two mics a
  // quarter-turn apart. An insert, like the chorus.
  void processRotary(GlobalContext& ctx, Buffer& io) {
    rotaryFx.set(ctx.on(rotaryOn) && !ctx.fxBypassed());
    if (rotaryFx.stopped()) { hornDelay.reset(); xoverA.reset(); xoverB.reset(); }
    if (!rotaryFx.active()) return;
    const bool fast = ctx.choice(rotarySpeed) == 1;
    hornHz.setTarget(fast ? 6.7f : 0.8f);
    drumHz.setTarget(fast ? 5.9f : 0.67f);
    const float g = 1.f + 6.f * ctx.get(rotaryDrive), makeup = 1.f / std::sqrt(g);
    const float spread = ctx.get(rotarySpread);
    const float wide = 0.5f * (1.f + spread), narrow = 0.5f * (1.f - spread);
    const float hornBase = 0.0012f * sr, hornSwing = 0.00035f * sr;
    for (int i = 0; i < io.frames; ++i) {
      const float l = io.left[i], r = io.right[i];
      const float x = dsp::softclip(0.5f * (l + r) * g) * makeup;
      const float lo = xoverB.lowpass(xoverA.lowpass(x)), hi = x - lo;
      hornDelay.write(hi);
      hornPhase += hornHz.next() / sr;
      hornPhase -= std::floor(hornPhase);
      drumPhase += drumHz.next() / sr;
      drumPhase -= std::floor(drumPhase);
      const float hs = static_cast<float>(std::sin(dsp::kTwoPi * hornPhase)), hc = static_cast<float>(std::cos(dsp::kTwoPi * hornPhase));
      const float ds = static_cast<float>(std::sin(dsp::kTwoPi * drumPhase)), dc = static_cast<float>(std::cos(dsp::kTwoPi * drumPhase));
      const float hornL = hornDelay.read(hornBase + hornSwing * hs) * (0.65f + 0.35f * hs);
      const float hornR = hornDelay.read(hornBase + hornSwing * hc) * (0.65f + 0.35f * hc);
      const float wetL = hornL + lo * (0.8f + 0.2f * ds), wetR = hornR + lo * (0.8f + 0.2f * dc);
      const float outL = wide * wetL + narrow * wetR, outR = wide * wetR + narrow * wetL;
      const float k = rotaryFx.next();
      io.left[i] = l + (outL - l) * k;
      io.right[i] = r + (outR - r) * k;
    }
  }

  void processReverb(GlobalContext& ctx, Buffer& io) {
    constexpr float kWet = 0.25f;
    const bool shared = ctx.bus().shared;   // the multi's Room has this part's output
    Ramp mix = ctx.ramp(reverbMix);
    const int n = std::min(io.frames, kControlBlock);
    // Off (or bypassed), nothing new goes in; what's ringing fades out unheard and stops.
    reverbFx.set(ctx.on(reverbOn) && !ctx.fxBypassed());
    bool on = false;
    for (int i = 0; i < n; ++i) {
      revL[i] = io.left[i];
      revR[i] = io.right[i];
      on = on || (!shared && reverbFx.on() && mix.at(i) > 0);
    }
    const float decay = ctx.get(reverbDecay);
    dsp::Reverb::Settings st{ctx.choice(reverbSpace), decay, 1.f, 50.f, 10.f, 0.f, 80.f, 16000.f, on};
    if (!reverb.process(st, revL, revR, wetL, wetR, n)) return;   // rung out: costs nothing
    for (int i = 0; i < n; ++i) {
      const float g = mix.at(i) * 0.01f * kWet * reverbFx.next();
      io.left[i] += g * wetL[i];
      io.right[i] += g * wetR[i];
    }
  }
};

void BasicVoice::start(const NoteOn&, const StartInfo& s) {
  // Only a fresh voice gets new phases; resetting one that's still sounding
  // (mono retrigger, legato, steal) would click.
  if (s.sounding) return;
  // Random start phases, so unison layers and chords don't phase-cancel.
  osc1.reset(rng().uniform());
  osc2.reset(rng().uniform());
  sub.reset(rng().uniform());
  noise.seed(rng().next());
  ladder.reset();
  svf.reset();
  // The organ: tonewheels turn all the time, so any phase (Osc 1's: drawing
  // another number would change every other patch's phases); percussion and
  // the click start with the key.
  organPhase = osc1.phase();
  percPhase = 0;
  perc = 1;
  click = 1;
  clickHp.reset();
}

void BasicVoice::render(VoiceContext& ctx, Buffer& out) {
  auto& s = synth;
  using W = dsp::Osc::Wave;
  static const W waves[] = {W::Saw, W::Square, W::Triangle, W::Sine};
  const int w1 = ctx.choice(s.wave1);
  const bool organ = w1 == 4;
  const bool fmOn = w1 == 3;   // FM works on Osc 1's Sine
  if (!organ) osc1.setWave(waves[w1]);
  osc2.setWave(waves[ctx.choice(s.wave2)]);
  sub.setWave(W::Square);
  osc1.setPulseWidth(ctx.get(s.pw1));

  // Slow random pitch drift, a few cents, different for every voice. Steps on
  // the voice's own sample clock so it doesn't depend on host block size.
  driftClock += out.frames;
  while (driftClock >= 256) {
    driftClock -= 256;
    if (ctx.rng().chance(0.1f)) driftTarget = ctx.rng().bipolar();
  }
  drift += (driftTarget - drift) * (1.f - std::pow(0.9997f, static_cast<float>(out.frames)));
  double cents = drift * ctx.get(s.drift) * 12.0;

  float base = ctx.pitchHz() * std::exp2(static_cast<float>(cents / 1200.0));
  osc1.setFreq(base);
  osc2.setFreq(base * std::exp2((ctx.get(s.semi2) + ctx.get(s.fine2) / 100.f) / 12.f));
  sub.setFreq(base * 0.5f);

  float l2 = ctx.get(s.level2), ls = ctx.get(s.subLevel), ln = ctx.get(s.noiseLevel);
  int type = ctx.choice(s.filterType);
  float res = ctx.get(s.reso);
  float driveGain = dsp::dbToGain(ctx.get(s.drive));
  if (type > 0) {
    svf.setMode(type == 1 ? dsp::Svf::Mode::LowPass : type == 2 ? dsp::Svf::Mode::HighPass : dsp::Svf::Mode::BandPass);
  }

  // Cutoff in octaves: base + key tracking + envelope (±6 octaves) scaled by velocity.
  float octBase = std::log2(ctx.get(s.cutoff));
  float octKey = (static_cast<float>(ctx.pitch()) - 60.f) / 12.f * ctx.get(s.keytrack);
  float velAmt = ctx.get(s.filterVel);
  float envDepth = ctx.get(s.envAmount) * 6.f * (1.f - velAmt + velAmt * ctx.velocity());
  const float* env2 = ctx.envSamples(2);

  // The organ: its registration's wavetable at the 16' pitch, percussion
  // (the 4' or 2 2/3' harmonic, decaying) and a key click (a burst of noise).
  const float* table = s.organ[std::clamp(ctx.choice(s.drawbars), 0, kRegistrationCount - 1)];
  const float organInc = base * 0.5f * invSr;
  const int percMode = ctx.choice(s.percussion);
  const float percInc = base * (percMode == 1 ? 2.f : 3.f) * invSr;
  const float clickAmt = ctx.get(s.keyClick);
  // FM: up to 8 radians of phase modulation, ramped across the block.
  const Ramp fmIndex = ctx.ramp(s.fm);

  for (int i = 0; i < out.frames; ++i) {
    float o1;
    const float o2 = osc2.next();
    if (organ) {
      const float pos = organPhase * kOrganTable;
      const int k = static_cast<int>(pos);
      const float f = pos - static_cast<float>(k);
      o1 = table[k] + (table[k + 1] - table[k]) * f;
      organPhase += organInc;
      organPhase -= std::floor(organPhase);
      if (percMode > 0) {
        o1 += 0.4f * perc * std::sin(dsp::kTwoPi * percPhase);
        percPhase += percInc;
        percPhase -= std::floor(percPhase);
        perc *= percFall;
      }
      if (click > 1e-4f) {
        o1 += clickAmt * 0.8f * click * clickHp.highpass(noise.white());
        click *= clickFall;
      }
    } else if (fmOn && fmIndex.at(i) > 0) {
      o1 = std::sin(dsp::kTwoPi * osc1.phase() + 8.f * fmIndex.at(i) * o2);
      osc1.next();
    } else {
      o1 = osc1.next();
    }
    float x = o1 + l2 * o2 + ls * sub.next() + ln * noise.white();
    x *= 0.25f;
    float fc = std::exp2(octBase + octKey + envDepth * env2[i]);
    float y;
    if (type == 0) {
      ladder.set(fc, res, driveGain);
      y = ladder.process(x);
    } else {
      svf.set(fc, res);
      y = svf.process(dsp::softclip(x * driveGain));
    }
    out.add(i, y);
  }
}

SK_SYNTH(Basic)
