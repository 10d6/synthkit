#include "automation.h"

#include <algorithm>
#include <cmath>

namespace sk::detail {

namespace {

constexpr float kGlideBend = 0.38f;   // how sharply a glide eases in and out

float sCurve(float t, float bend) {
  const float n = std::exp2(3.f * bend);
  return t < 0.5f ? 0.5f * std::pow(2 * t, n) : 1 - 0.5f * std::pow(2 * (1 - t), n);
}

const char* snapName(AutoSnap s) { return s == AutoSnap::Scale ? "scale" : s == AutoSnap::Off ? "off" : "semitones"; }
const char* followName(AutoFollow f) { return f == AutoFollow::Held ? "held" : f == AutoFollow::Start ? "start" : "tail"; }

}  // namespace

float AutoCurve::eval(float x, float glide) const {
  if (pts.empty()) return 0;
  // The last point at or before x.
  const auto it = std::upper_bound(pts.begin(), pts.end(), x, [](float a, const AutoPoint& p) { return a < p.x; });
  if (it == pts.begin()) return pts.front().v;
  const AutoPoint& a = *(it - 1);
  float y = a.v;
  if (it != pts.end() && a.line != AutoLine::Step) {
    const float w = it->x - a.x;
    float t = w > 1e-6f ? std::clamp((x - a.x) / w, 0.f, 1.f) : 1.f;
    if (a.line == AutoLine::SCurve) t = sCurve(t, a.bend);
    else if (a.bend != 0) t = std::pow(t, std::exp2(3.f * a.bend));
    y += (it->v - a.v) * t;
  }
  if (glide > 0 && it - 1 != pts.begin()) {
    const AutoPoint& before = *(it - 2);
    if (before.line == AutoLine::Step && before.v != a.v) {
      const float g = it != pts.end() ? std::min(glide, it->x - a.x) : glide;
      const float t = g > 1e-6f ? (x - a.x) / g : 1.f;
      if (t < 1) y = before.v + (y - before.v) * sCurve(t, kGlideBend);
    }
  }
  return y;
}

bool autoTargetAllowed(const std::string& id) {
  return id.rfind("arp.", 0) != 0 || id == "arp.keyLevel" || id == "arp.seqLevel";
}

void autoSaveLayers(const AutoLayers& layers, Json& bank) {
  Json a = Json::array();
  for (int i = 0; i < kAutoLayers; ++i) {
    const AutoLayer& l = layers[static_cast<std::size_t>(i)];
    if (!l.used) continue;
    Json j = Json::object();
    j["id"] = i + 1;
    if (!l.target.empty()) {
      j["target"] = l.target;
      j["mode"] = l.set ? "set" : "add";
    }
    if (l.target == "sk.pitch") j["snap"] = snapName(l.snap);
    j["follow"] = followName(l.follow);
    if (l.glide > 0) j["glide"] = l.glide;
    if (l.len > 0) j["length"] = l.len;
    if (l.keys) j["keys"] = true;
    if (!l.on) j["on"] = false;
    if (l.paused) j["paused"] = true;
    a.push(j);
  }
  if (a.size() > 0) bank["auto"] = a;
}

void autoLoadLayers(const Json& bank, AutoLayers& out) {
  out = AutoLayers{};
  for (const Json& j : bank["auto"].items()) {
    const int id = static_cast<int>(j["id"].number(0));
    if (id < 1 || id > kAutoLayers) continue;
    AutoLayer l;
    l.used = true;
    l.target = j["target"].string("");
    l.set = j["mode"].string("set") != "add";
    const std::string snap = j["snap"].string("semitones"), follow = j["follow"].string("tail");
    l.snap = snap == "scale" ? AutoSnap::Scale : snap == "off" ? AutoSnap::Off : AutoSnap::Semitones;
    l.follow = follow == "held" ? AutoFollow::Held : follow == "start" ? AutoFollow::Start : AutoFollow::Tail;
    l.glide = std::clamp(static_cast<float>(j["glide"].number(0)), 0.f, 4.f);
    l.len = std::clamp(static_cast<int>(j["length"].number(0)), 0, kAutoMaxLen);
    l.keys = j["keys"].boolean(false);
    l.on = j["on"].boolean(true);
    l.paused = j["paused"].boolean(false);
    out[static_cast<std::size_t>(id - 1)] = l;
  }
}

void autoSaveCurves(const AutoCurves& curves, Json& pattern) {
  Json all = Json::object();
  bool any = false;
  for (int i = 0; i < kAutoLayers; ++i) {
    const AutoCurve& c = curves[static_cast<std::size_t>(i)];
    if (c.pts.empty()) continue;
    Json pts = Json::array();
    for (const AutoPoint& p : c.pts) {
      Json q = Json::array();
      q.push(p.x); q.push(p.y);
      if (p.line != AutoLine::Line || p.bend != 0) q.push(static_cast<int>(p.line));
      if (p.bend != 0) q.push(p.bend);
      pts.push(q);
    }
    all[std::to_string(i + 1)] = pts;
    any = true;
  }
  if (any) pattern["auto"] = all;
}

void autoLoadCurves(const Json& pattern, AutoCurves& out) {
  for (int i = 0; i < kAutoLayers; ++i) {
    AutoCurve c;
    for (const Json& q : pattern["auto"][std::to_string(i + 1)].items()) {
      if (static_cast<int>(c.pts.size()) >= kAutoMaxPoints) break;
      if (!q.isArray() || q.size() < 2) continue;
      AutoPoint p;
      p.x = std::clamp(static_cast<float>(q[0].number()), 0.f, static_cast<float>(kAutoMaxLen));
      p.y = static_cast<float>(q[1].number());
      if (!std::isfinite(p.y)) p.y = 0;
      const int line = static_cast<int>(q[2].number(0));
      p.line = line == 1 ? AutoLine::Step : line == 2 ? AutoLine::SCurve : AutoLine::Line;
      p.bend = std::clamp(static_cast<float>(q[3].number(0)), p.line == AutoLine::SCurve ? 0.f : -1.f, 1.f);
      if (p.line == AutoLine::Step) p.bend = 0;
      c.pts.push_back(p);
    }
    std::stable_sort(c.pts.begin(), c.pts.end(), [](const AutoPoint& a, const AutoPoint& b) { return a.x < b.x; });
    out[static_cast<std::size_t>(i)] = std::move(c);
  }
}

void autoResolve(AutoLayers& layers, AutoCurves* patterns, int nPatterns, const ParamStore& store) {
  for (int i = 0; i < kAutoLayers; ++i) {
    AutoLayer& l = layers[static_cast<std::size_t>(i)];
    l.param = l.target.empty() ? -1 : store.find(l.target);
    if (l.param >= 0 && (!store.spec(l.param).modulatable || !autoTargetAllowed(l.target))) l.param = -1;
    l.pitch = l.target == "sk.pitch";
    l.wheel = l.param >= 0 ? AutoWheel::None : l.target == "sk.modwheel" ? AutoWheel::Mod : l.target == "sk.bend" ? AutoWheel::Bend : AutoWheel::None;
    const bool upOnly = l.target.empty() || (l.wheel == AutoWheel::Mod && l.set);
    for (int k = 0; k < nPatterns; ++k)
      for (AutoPoint& p : patterns[k][static_cast<std::size_t>(i)].pts) {
        if (l.pitch) p.v = std::clamp(p.y, -48.f, 48.f);
        else if (l.param >= 0 && l.set) p.v = static_cast<float>(std::clamp(store.spec(l.param).toNorm(p.y), 0.0, 1.0));
        else p.v = std::clamp(p.y, upOnly ? 0.f : -1.f, 1.f);
      }
  }
}

}  // namespace sk::detail
