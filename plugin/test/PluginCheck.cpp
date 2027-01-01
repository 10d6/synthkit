// Loads a built VST3 the way a DAW does and checks it against the engine:
//   <name>_plugin_check <path to .vst3> [--quiet]
// - every synth parameter is exposed, with its ID, name and text
// - a factory preset loads as plugin state and saves back unchanged
// - the plugin plays exactly what sk::Engine plays for the same notes,
//   tempo and automation (bit for bit at the same block size)
// - host automation reaches the sound
// - a MIDI controller mapped to a parameter moves it, and the host hears it
// Exit code 0 = all good.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>
#include <synthkit/engine.h>
#include <synthkit/multi.h>

#include <cmath>
#include <cstdio>
#include <random>

namespace {

int failures = 0;
void check(bool ok, const juce::String& good, const juce::String& bad) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", (ok ? good : bad).toRawUTF8());
  if (!ok) ++failures;
}

struct FakeHead : juce::AudioPlayHead {
  double bpm = 128, ppq = 0;
  int64_t samples = 0;
  bool playing = true;
  juce::Optional<PositionInfo> getPosition() const override {
    PositionInfo p;
    p.setTimeInSamples(samples);
    p.setBpm(bpm);
    p.setTimeSignature(TimeSignature{3, 4});
    p.setIsPlaying(playing);
    p.setPpqPosition(ppq);
    p.setPpqPositionOfLastBarStart(std::floor(ppq / 3.0) * 3.0);
    return p;
  }
};

struct Note { int at; uint8_t status, d1, d2; };

// A JUCE host keeps VST3 state as XML holding the plugin's own bytes
// (base64, under IComponent), followed by JUCE's private data.
void setPluginState(juce::AudioPluginInstance& p, const std::string& json) {
  juce::XmlElement x("VST3PluginState");
  juce::MemoryBlock mb(json.data(), json.size());
  x.createNewChildElement("IComponent")->addTextElement(mb.toBase64Encoding());
  juce::MemoryBlock out;
  juce::AudioProcessor::copyXmlToBinary(x, out);
  p.setStateInformation(out.getData(), static_cast<int>(out.getSize()));
}

std::string getPluginState(juce::AudioPluginInstance& p) {
  juce::MemoryBlock mb;
  p.getStateInformation(mb);
  auto xml = juce::AudioProcessor::getXmlFromBinary(mb.getData(), static_cast<int>(mb.getSize()));
  if (!xml) return {};
  juce::MemoryBlock comp;
  if (auto* c = xml->getChildByName("IComponent")) comp.fromBase64Encoding(c->getAllSubText());
  auto text = comp.toString();
  const int priv = text.indexOf("JUCEPrivateData");
  if (priv >= 0) text = text.substring(0, priv);
  // The plugin's JSON ends at its last closing brace; anything after is JUCE's.
  return text.substring(0, text.lastIndexOfChar('}') + 1).toStdString();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: %s <plugin.vst3>\n", argv[0]); return 2; }
  juce::ScopedJuceInitialiser_GUI juce;  // message thread for the plugin
  const juce::File bundle = juce::File::getCurrentWorkingDirectory().getChildFile(argv[1]);

  juce::AudioPluginFormatManager formats;
  juce::addDefaultFormatsToManager(formats);
  juce::OwnedArray<juce::PluginDescription> found;
  juce::VST3PluginFormat vst3;
  vst3.findAllTypesForFile(found, bundle.getFullPathName());
  if (found.isEmpty()) { std::printf("  FAIL  no plugin found in %s\n", bundle.getFullPathName().toRawUTF8()); return 1; }
  juce::String err;
  auto plugin = formats.createPluginInstance(*found[0], 48000, 512, err);
  if (!plugin) { std::printf("  FAIL  couldn't load: %s\n", err.toRawUTF8()); return 1; }
  check(found[0]->isInstrument, "loads as an instrument: " + found[0]->name, "doesn't report itself as an instrument");

  auto ref = sk::makeEngine();
  const auto& info = ref->info();
  check(found[0]->name == juce::String::fromUTF8(info.name.c_str()), "name matches synth.json", "name differs from synth.json: " + found[0]->name);

  // Parameters ----------------------------------------------------------------------
  auto& params = plugin->getParameters();
  auto& store = ref->params();
  // The VST3 wrapper adds hidden parameters after ours for MIDI controllers
  // (VST3 has no CC events: that's how hosts send mod wheel and sustain).
  bool idsOk = params.size() >= store.size();
  juce::String firstBad;
  for (int i = 0; idsOk && i < store.size(); ++i) {
    auto* p = dynamic_cast<juce::HostedAudioProcessorParameter*>(params[i]);
    idsOk = p && p->getName(256) == juce::String::fromUTF8(store.spec(i).name.c_str());
    if (!idsOk) firstBad = juce::String(i) + ": " + (p ? p->getParameterID() + " / " + p->getName(256) : "?");
  }
  check(idsOk, juce::String(store.size()) + " parameters, in the engine's order and names",
        "parameter list differs from the engine's at " + firstBad + " (" + juce::String(params.size()) + " vs " + juce::String(store.size()) + ")");
  const int cutoff = store.find("filter.cutoff");
  if (cutoff >= 0) {
    auto* p = params[cutoff];
    const auto norm = static_cast<float>(store.spec(cutoff).toNorm(2000));
    p->setValue(norm);
    check(p->getText(p->getValue(), 64) == "2.00 kHz" || p->getText(p->getValue(), 64) == "2 kHz",
          "host sees formatted values (" + p->getText(p->getValue(), 64) + ")", "cutoff text is " + p->getText(p->getValue(), 64));
  }

  // State ----------------------------------------------------------------------------
  int nPresets = 0;
  const auto* presets = sk::embeddedPresets(nPresets);
  sk::Json preset;
  for (int i = 0; i < nPresets; ++i)
    if (juce::String(presets[i].path).contains("dorian") || preset.isNull()) sk::Json::tryParse(presets[i].json, preset);
  {
    setPluginState(*plugin, preset.dump(2));
    sk::Json state;
    sk::Json::tryParse(getPluginState(*plugin), state);
    ref->loadPatch(preset);
    // A multi synth saves the whole multi (part 1 holds the patch).
    const sk::Json& saved = state.contains("multi") ? state["multi"]["parts"][0]["patch"] : state["patch"];
    const bool same = saved.dump(0) == ref->savePatch().dump(0);
    check(same && state["format"].string() == "synthkit-plugin-state",
          "preset \"" + juce::String(preset["name"].string()) + "\" loads as plugin state and saves back unchanged",
          "state round trip differs:\n" + juce::String(saved.dump(0)).substring(0, 400));
  }

  // Sound ----------------------------------------------------------------------------
  const double sr = 48000;
  const int block = 512, blocks = 400;   // ~4.3 s
  FakeHead head;
  plugin->setPlayHead(&head);
  plugin->setPlayConfigDetails(0, 2, sr, block);
  plugin->prepareToPlay(sr, block);
  ref->prepare(sr, block);
  std::vector<Note> notes = {{1000, 0x90, 48, 100}, {1300, 0x90, 55, 90}, {9000, 0x90, 60, 110}, {60000, 0x80, 48, 0},
                             {61000, 0x80, 55, 0}, {90000, 0xB0, 1, 100}, {120000, 0x80, 60, 0}, {140000, 0x90, 67, 80},
                             {180000, 0x80, 67, 0}};
  juce::AudioBuffer<float> buf(2, block);
  std::vector<float> a, b(static_cast<std::size_t>(block) * 2);
  double maxDiff = 0, energy = 0;
  bool finite = true;
  std::vector<sk::MidiEvent> evs;
  for (int k = 0; k < blocks; ++k) {
    const int start = k * block;
    if (k == 200 && cutoff >= 0) {  // automation from the host, mid-render
      const auto norm = static_cast<float>(store.spec(cutoff).toNorm(600));
      params[cutoff]->setValue(norm);
      store.setNorm(cutoff, norm);
    }
    juce::MidiBuffer midi;
    evs.clear();
    for (const auto& n : notes)
      if (n.at >= start && n.at < start + block) {
        const uint8_t bytes[3] = {n.status, n.d1, n.d2};
        midi.addEvent(bytes, 3, n.at - start);
        sk::MidiEvent e;
        if (sk::MidiEvent::fromBytes(bytes, 3, n.at - start, e)) evs.push_back(e);
      }
    buf.clear();
    plugin->processBlock(buf, midi);

    sk::HostTransport t;
    t.valid = true; t.bpm = head.bpm; t.playing = true; t.beat = head.ppq;
    t.timeSigNum = 3; t.timeSigDen = 4; t.barStart = std::floor(head.ppq / 3.0) * 3.0;
    float* outs[2] = {b.data(), b.data() + block};
    ref->process(outs, 2, block, evs.data(), static_cast<int>(evs.size()), t);
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < block; ++i) {
        const float x = buf.getSample(c, i), y = b[static_cast<std::size_t>(c * block + i)];
        finite = finite && std::isfinite(x);
        maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(x - y)));
        energy += static_cast<double>(x) * x;
      }
    head.ppq += block / sr * head.bpm / 60.0;
    head.samples += block;
  }
  check(finite && energy > 1.0, "plays sound (no NaN/inf)", "silent or non-finite output");
  check(maxDiff == 0, "plays exactly what the engine plays (tempo, notes, mod wheel, automation)",
        "differs from the engine by up to " + juce::String(maxDiff, 8));

  // A MIDI controller mapped to a parameter (ParamDef::cc) moves it, and the
  // host hears about it, as it would from a knob in the window.
  for (int i = 0; i < store.size(); ++i) {
    if (store.spec(i).controllers.empty()) continue;
    const auto c = store.spec(i).controllers[0];
    struct Heard : juce::AudioProcessorParameter::Listener {
      int count = 0;
      void parameterValueChanged(int, float) override { ++count; }
      void parameterGestureChanged(int, bool) override {}
    } heard;
    params[i]->addListener(&heard);
    const double before = store.spec(i).fromNorm(params[i]->getValue());
    const bool up = std::fabs(before - c.hi) > std::fabs(before - c.lo);
    const uint8_t bytes[3] = {0xB0, static_cast<uint8_t>(c.cc), static_cast<uint8_t>(up ? 127 : 0)};
    juce::MidiBuffer midi;
    midi.addEvent(bytes, 3, 0);
    buf.clear();
    plugin->processBlock(buf, midi);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(400);   // the plugin tells the host from its message thread
    const double now = store.spec(i).fromNorm(params[i]->getValue()), want = up ? c.hi : c.lo;
    params[i]->removeListener(&heard);
    check(heard.count > 0 && std::fabs(now - want) <= std::fabs(want) * 1e-3 + 1e-6,
          "CC " + juce::String(c.cc) + " moves " + juce::String(store.spec(i).id.c_str()) + ", and the host hears it",
          "CC " + juce::String(c.cc) + " gave " + juce::String(now) + " (wanted " + juce::String(want) + "), host told " + juce::String(heard.count) + " times");
    break;
  }

  // A multi (API.md §5b): every part's parameters, mute and solo as host parameters,
  // and the whole multi in the state.
  if (info.features.multi) {
    // (A host sees names; the VST3 wrapper hides our string IDs behind its own numbers.)
    auto find = [&](const juce::String& name) {
      for (int i = 0; i < params.size(); ++i) if (params[i]->getName(256) == name) return i;
      return -1;
    };
    const juce::String firstName = juce::String::fromUTF8(store.spec(0).name.c_str());
    const int parts = sk::makeMulti()->maxParts();
    check(find("P2 " + firstName) == store.size() && find("P" + juce::String(parts) + " " + firstName) >= 0,
          "parts 2…" + juce::String(parts) + " have their own parameters (\"P2 …\"), after part 1's", "prefixed part parameters missing or out of order");
    check(find("P1 Mute") >= 0 && find("P" + juce::String(parts) + " Solo") >= 0 && find("P1 Level") < 0,
          "each part has mute and solo parameters (its level and pan are its patch's)", "mix parameters missing, or the old level/pan still there");
    // (A synth can leave transpose out: features.transpose, API.md §2.)
    const bool transposes = sk::makeEngine()->info().features.transpose;
    check(find("P2 Pan") >= 0 && (find("P2 Transpose") >= 0) == transposes,
          transposes ? "a part's pan and transpose are host parameters (P2 Pan, P2 Transpose)" : "a part's pan is a host parameter (P2 Pan), and there's no transpose",
          "P2 Pan missing, or P2 Transpose not as features.transpose says");

    int nMultis = 0;
    const auto* multis = sk::embeddedMultis(nMultis);
    sk::Json factory;
    for (int i = 0; i < nMultis && factory.isNull(); ++i) {
      sk::Json j;
      if (sk::Json::tryParse(multis[i].json, j) && j["parts"].isArray() && j["parts"].size() >= 2) factory = j;
    }
    if (!factory.isNull()) {
      auto mu = sk::makeMulti();
      const auto lr = mu->load(factory);
      sk::Json wrapped = sk::Json::object();
      wrapped["format"] = "synthkit-plugin-state";
      wrapped["version"] = 2;
      wrapped["multi"] = mu->save();
      wrapped["ui"] = sk::Json::object();
      setPluginState(*plugin, wrapped.dump(2));
      sk::Json back;
      sk::Json::tryParse(getPluginState(*plugin), back);
      check(lr.ok && back["multi"].dump(0) == wrapped["multi"].dump(0), "a saved multi (parts, patches, zones) loads as plugin state and saves back unchanged",
            "multi state round trip differs");

      // The host mutes part 1; the plugin applies it to the layout (on its message thread).
      const int mute = find("P1 Mute");
      if (mute >= 0) params[mute]->setValueNotifyingHost(1.f);
      { juce::MidiBuffer none; buf.clear(); plugin->processBlock(buf, none); }   // a host's parameter changes arrive with the next block
      juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
      sk::Json after;
      sk::Json::tryParse(getPluginState(*plugin), after);
      check(mute >= 0 && after["multi"]["parts"][0]["mute"].isBool() && after["multi"]["parts"][0]["mute"].boolean(),
            "a part muted from the host is muted in the saved multi", "host mute didn't reach the multi: " + juce::String(after["multi"]["parts"][0].dump(0)).substring(0, 200));
    }

    // Linked controls (API.md §5b): a host parameter per entry of synth.json's
    // "links", after every older one. Moving it sets the parts that follow it,
    // not one that's unlinked, and reaches the saved multi.
    if (!factory.isNull() && !info.links.params.empty()) {
      const sk::ParamSpec& ls = store.spec(store.find(info.links.params[0]));
      const juce::String lname = "Linked " + juce::String::fromUTF8(ls.name.c_str());
      const int link = find(lname), last = find("Master EQ High Q");
      check(link > last && last >= 0 && find("Linked " + juce::String::fromUTF8(store.spec(store.find(info.links.params.back())).name.c_str())) >= link,
            "linked controls are host parameters (" + lname + "…), after every older one", "linked-control parameters missing or out of place");
      // A linked menu or switch steps through its choices, by name.
      for (const auto& id : info.links.params) {
        const sk::ParamSpec& cs = store.spec(store.find(id));
        if (cs.type == sk::ParamType::Float) continue;
        const int ci = find("Linked " + juce::String::fromUTF8(cs.name.c_str()));
        const auto* prm = ci >= 0 ? params[ci] : nullptr;
        const bool named = cs.choices.empty() ||
                           prm->getText(static_cast<float>(cs.toNorm(cs.max)), 64) == juce::String::fromUTF8(cs.choices.back().c_str());
        check(prm != nullptr && prm->isDiscrete() && prm->getNumSteps() == static_cast<int>(cs.max - cs.min) + 1 && named,
              "a linked " + juce::String(cs.type == sk::ParamType::Toggle ? "switch" : "menu") + " is a stepped host parameter (" + juce::String::fromUTF8(id.c_str()) + ")",
              "linked " + juce::String::fromUTF8(id.c_str()) + " isn't stepped or named");
      }
      sk::Json multi = factory;
      multi["links"] = sk::Json::object();
      multi["links"]["on"] = true;
      multi["links"]["params"] = sk::Json::object();
      multi["links"]["params"][info.links.params[0]] = ls.min;
      multi["parts"][1]["unlinked"] = sk::Json::array();
      multi["parts"][1]["unlinked"].push(info.links.params[0]);
      auto mu = sk::makeMulti();
      mu->load(multi);
      sk::Json wrapped = sk::Json::object();
      wrapped["format"] = "synthkit-plugin-state";
      wrapped["version"] = 2;
      wrapped["multi"] = mu->save();
      wrapped["ui"] = sk::Json::object();
      setPluginState(*plugin, wrapped.dump(2));
      juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
      const int own1 = find(juce::String::fromUTF8(ls.name.c_str())), own2 = find("P2 " + juce::String::fromUTF8(ls.name.c_str()));
      const float p2Before = own2 >= 0 ? params[own2]->getValue() : -1.f;
      if (link >= 0) params[link]->setValueNotifyingHost(0.6f);
      { juce::MidiBuffer none; buf.clear(); plugin->processBlock(buf, none); }
      juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
      sk::Json after;
      sk::Json::tryParse(getPluginState(*plugin), after);
      // A menu or switch lands on a step (fromNorm quantises), so the part's
      // own control reads that step's travel, not the 0.6 the host sent.
      const double want = ls.fromNorm(0.6);
      const float wantNorm = static_cast<float>(ls.toNorm(want));
      check(own1 >= 0 && std::fabs(params[own1]->getValue() - wantNorm) < 1e-3f && own2 >= 0 && params[own2]->getValue() == p2Before &&
              std::fabs(after["multi"]["links"]["params"][info.links.params[0]].number(-1) - want) <= std::fabs(want) * 1e-4 + 1e-6 &&
              std::fabs(after["multi"]["parts"][0]["patch"]["params"][info.links.params[0]].number(ls.def) - want) <= std::fabs(want) * 1e-4 + 1e-6,
            "a linked control moved from the host sets the parts that follow it (not an unlinked one), and reaches the saved multi",
            "host link didn't reach the parts or the multi: " + juce::String(after["multi"]["links"].dump(0)));
    }

    // The shared bus (API.md §5b): its settings and each part's send are host
    // parameters, and saved with the multi.
    check(find("P1 Send") >= 0 && find("P" + juce::String(parts) + " Send") >= 0 && find("Room On") >= 0 && find("Room Space") >= 0 &&
              find("Room Level") >= 0 && find("Room Decay") >= 0,
          "each part's send and the shared room are host parameters (P1 Send, Room On, Room Level…)", "bus parameters missing");
    check(find("P" + juce::String(parts) + " Solo") < find("P1 Send"), "the bus's parameters come after every part's mute and solo",
          "a bus parameter moved an older parameter's place");
    sk::Json roomy;
    for (int i = 0; i < nMultis && roomy.isNull(); ++i) {
      sk::Json j;
      if (sk::Json::tryParse(multis[i].json, j) && j["bus"]["on"].boolean(false)) roomy = j;
    }
    if (!roomy.isNull()) {
      auto mu = sk::makeMulti();
      const auto lr = mu->load(roomy);
      sk::Json wrapped = sk::Json::object();
      wrapped["format"] = "synthkit-plugin-state";
      wrapped["version"] = 2;
      wrapped["multi"] = mu->save();
      wrapped["ui"] = sk::Json::object();
      setPluginState(*plugin, wrapped.dump(2));
      sk::Json back;
      sk::Json::tryParse(getPluginState(*plugin), back);
      const int level = find("Room Level"), on = find("Room On");
      check(lr.ok && back["multi"]["bus"].dump(0) == wrapped["multi"]["bus"].dump(0) && on >= 0 && params[on]->getValue() == 1.f,
            "a multi's shared room loads as plugin state, saves back unchanged, and shows as Room On",
            "bus state round trip differs: " + juce::String(back["multi"]["bus"].dump(0)).substring(0, 200));
      // The host automates the room's level (0.5 is -17 dB on its -40…+6 dB range).
      if (level >= 0) params[level]->setValueNotifyingHost(0.5f);
      { juce::MidiBuffer none; buf.clear(); plugin->processBlock(buf, none); }
      juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
      sk::Json after;
      sk::Json::tryParse(getPluginState(*plugin), after);
      check(level >= 0 && std::fabs(after["multi"]["bus"]["level"].number(0) + 17) < 0.01,
            "the room's level automated from the host reaches the saved multi", "host room level didn't reach the multi: " + juce::String(after["multi"]["bus"].dump(0)));
      // The multi's EQ (API.md §5b, §8c): host parameters after every older
      // one; the host turning it on and moving a band reaches the saved multi.
      const int eqOn = find("Master EQ On"), eqMidGain = find("Master EQ Mid Gain"), eqHp = find("Master EQ High-pass"), tune = find("Master Tune");
      check(eqOn > tune && tune >= 0 && eqMidGain > eqOn && eqHp > eqOn && find("Master EQ High Q") >= 0,
            "the multi's EQ is host parameters (Master EQ On, Master EQ High-pass, Master EQ Mid Gain…), after every older one", "EQ parameters missing or out of place");
      if (eqOn >= 0 && eqMidGain >= 0 && eqHp >= 0) {
        params[eqOn]->setValueNotifyingHost(1.f);
        params[eqMidGain]->setValueNotifyingHost(0.75f);   // +9 dB on its -18…+18
        params[eqHp]->setValueNotifyingHost(params[eqHp]->getValueForText("200 Hz"));
        { juce::MidiBuffer none; buf.clear(); plugin->processBlock(buf, none); }
        juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
        sk::Json e;
        sk::Json::tryParse(getPluginState(*plugin), e);
        const sk::Json& eq = e["multi"]["eq"];
        check(eq["on"].boolean(false) && std::fabs(eq["bands"][1]["gain"].number(0) - 9) < 0.01 && std::fabs(eq["hp"].number(0) - 200) < 0.5
                && params[eqHp]->getText(params[eqHp]->getValue(), 32) == "200 Hz" && params[eqMidGain]->getText(0.5f, 32) == "0.0 dB",
              "the multi's EQ automated from the host (On, Mid Gain +9 dB, High-pass 200 Hz) reaches the saved multi",
              "host EQ didn't reach the multi: " + juce::String(eq.dump(0)));
      }
    }

    // Every mix value survives a save and a load (pluginval's state test, and
    // a DAW that saves right after automation), with the plugin's timer
    // syncing the host's values and the layout on the message thread meanwhile.
    {
      const int mix0 = find("P1 Mute");   // the mix parameters: after every part's, before the VST3 wrapper's own
      int mixN = 0;
      auto isMix = [&](int i) {
        const auto n = params[i]->getName(256);
        return n.startsWith("Room ") || n.startsWith("Master ") || n.startsWith("Linked ") || (n.startsWith("P") && (n.endsWith(" Mute") || n.endsWith(" Solo") || n.endsWith(" Send")));
      };
      while (mix0 >= 0 && mix0 + mixN < params.size() && isMix(mix0 + mixN)) ++mixN;
      juce::MidiBuffer none;
      auto block = [&] { buf.clear(); plugin->processBlock(buf, none); };   // a host's moves arrive with a block
      const std::string plain = getPluginState(*plugin);

      // A send on a part the multi doesn't have yet, saved before the timer has seen it.
      const int p6 = find("P6 Send");
      if (p6 >= 0) params[p6]->setValueNotifyingHost(0.3f);
      block();
      const std::string saved = getPluginState(*plugin);
      setPluginState(*plugin, plain);
      juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
      setPluginState(*plugin, saved);
      juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
      check(p6 >= 0 && std::fabs(params[p6]->getValue() - 0.3f) < 1e-3f,
            "a send on a part not in use, moved by the host and saved at once, comes back with the project",
            "P6 Send came back as " + juce::String(p6 >= 0 ? params[p6]->getValue() : -1.f) + ", not 0.3");

      // pluginval: save, set every mix value at random, load the saved state:
      // back as saved, with the plugin's timer running in between. (A VST3
      // host makes its state calls on the message thread, so the timer can't
      // run during one; an AU's come on the host's thread. Processor keeps the
      // load and the mix values together under one lock for that.)
      setPluginState(*plugin, plain);
      juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
      std::vector<float> before;
      for (int k = 0; k < mixN; ++k) before.push_back(params[mix0 + k]->getValue());
      int bad = 0, rounds = 0;
      juce::String first;
      std::mt19937 rng(7);
      std::uniform_real_distribution<float> u(0.f, 1.f);
      const std::string start = getPluginState(*plugin);
      for (rounds = 0; rounds < 100; ++rounds) {
        for (int k = 0; k < mixN; ++k) params[mix0 + k]->setValue(u(rng));
        block();
        if (rounds % 2) juce::MessageManager::getInstance()->runDispatchLoopUntil(40);   // half the time the timer sees them first
        setPluginState(*plugin, start);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(40);
        for (int k = 0; k < mixN; ++k)
          if (std::fabs(params[mix0 + k]->getValue() - before[static_cast<std::size_t>(k)]) > 1e-3f) {
            if (bad++ == 0) first = params[mix0 + k]->getName(64) + ": " + juce::String(params[mix0 + k]->getValue()) + " for " + juce::String(before[static_cast<std::size_t>(k)]);
            break;
          }
      }
      check(mixN > 0 && bad == 0, juce::String(rounds) + " rounds of random mix values put back by loading the saved state (" + juce::String(mixN) + " mix parameters)",
            juce::String(bad) + " of " + juce::String(rounds) + " loads left a mix value wrong (first: " + first + ")");
    }
  }

  plugin->releaseResources();
  if (failures) std::printf("FAILED: %d\n", failures);
  else std::printf("OK\n");
  plugin.reset();
  return failures ? 1 : 0;
}
