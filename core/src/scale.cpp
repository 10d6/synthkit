#include "synthkit/scale.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace sk {

namespace {

int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
int wrapRoot(int r) { return ((r % 12) + 12) % 12; }
// Cents are kept to a thousandth: finer than anyone hears, it reads as it was
// written, and a scale saved and loaded is exactly the same.
double tidy(double c) { return std::round(c * 1000.0) / 1000.0; }

// A key's place in the scale: periods above the root over middle C, and keys above that root.
struct Place { int rel, period, key; };
Place place(const Scale& s, int root, int key) {
  const int rel = key - (60 + wrapRoot(root));
  const int p = floorDiv(rel, s.keys);
  return {rel, p, rel - p * s.keys};
}

// The last note at or below that key (note 0 is on key 0, so there always is one).
int noteAt(const Scale& s, int key) {
  const auto b = s.key.begin(), e = b + s.n;
  return static_cast<int>(std::upper_bound(b, e, static_cast<int16_t>(key)) - b) - 1;
}

// How far a key moves to reach the scale: ties go down.
int snapShift(int key, const Scale& s, int root) {
  if (s.n <= 0) return 0;
  const Place at = place(s, root, key);
  const int i = noteAt(s, at.key);
  const int below = at.key - s.key[static_cast<std::size_t>(i)];
  const int above = (i + 1 < s.n ? s.key[static_cast<std::size_t>(i + 1)] : s.keys) - at.key;
  return below <= above ? -below : above;
}

}  // namespace

bool Scale::nearPiano() const {
  if (keys != 12 || std::fabs(period - 1200) > 10) return false;
  for (int i = 0; i < n; ++i)
    if (std::fabs(cents[static_cast<std::size_t>(i)] - 100.f * key[static_cast<std::size_t>(i)]) > 25.f) return false;
  return true;
}

int Scale::octaveKeys() const {
  return period >= 600 ? keys : keys * static_cast<int>(std::lround(1200.0 / period));
}

const Scale& pianoScale() {
  static const Scale s = [] {
    Scale p;
    p.n = 12;
    for (int i = 0; i < 12; ++i) { p.key[static_cast<std::size_t>(i)] = static_cast<int16_t>(i); p.cents[static_cast<std::size_t>(i)] = 100.f * static_cast<float>(i); }
    return p;
  }();
  return s;
}

double scalePitch(const Scale& s, int root, int key, double depth) {
  if (s.n <= 0) return key;
  const Place at = place(s, root, key);
  const auto i = static_cast<std::size_t>(noteAt(s, at.key));
  const bool member = s.key[i] == at.key;
  if (s.pianoLayout()) {
    if (!member) return key;
    return key + depth * ((at.period * s.period + s.cents[i]) / 100.0 - at.rel);
  }
  double c = s.cents[i];
  if (!member) {   // a key with no note of its own: between its neighbours
    const bool last = static_cast<int>(i) + 1 >= s.n;
    const double k1 = last ? s.keys : s.key[i + 1], c1 = last ? s.period : s.cents[i + 1];
    c += (c1 - c) * (at.key - s.key[i]) / (k1 - s.key[i]);
  }
  return key - at.rel + (at.period * s.period + c) / 100.0;
}

int scaleSnap(int key, const Scale& s, int root) { return std::clamp(key + snapShift(key, s, root), 0, 127); }

int scaleRow(int key, int degrees, const Scale& s, int root) {
  if (degrees == 0) return key;
  if (s.n <= 0) return key + degrees;
  const Place at = place(s, root, key);
  const int target = noteAt(s, at.key) + degrees;
  const int p = floorDiv(target, s.n);
  return key - at.key + p * s.keys + s.key[static_cast<std::size_t>(target - p * s.n)];
}

int scaleStep(int key, int steps, const Scale& s, int root) {
  if (steps == 0) return key;
  const int on = key + snapShift(key, s, root);
  return key + (scaleRow(on, steps, s, root) - on);
}

// ============================================================== JSON

Json scaleToJson(const ScaleSetting& s) {
  if (!s.on) return Json();
  Json sc = Json::object();
  sc["name"] = s.name;
  if (!s.group.empty()) sc["group"] = s.group;
  if (!s.kind.empty()) sc["kind"] = s.kind;
  if (!s.source.empty()) sc["source"] = s.source;
  sc["keys"] = s.scale.keys;
  sc["period"] = tidy(s.scale.period);
  Json notes = Json::array();
  for (int i = 0; i < s.scale.n; ++i) {
    Json n = Json::array();
    n.push(static_cast<int>(s.scale.key[static_cast<std::size_t>(i)]));
    n.push(tidy(s.scale.cents[static_cast<std::size_t>(i)]));
    notes.push(n);
  }
  sc["notes"] = notes;
  if (!s.original.empty()) {
    Json o = Json::array();
    for (float c : s.original) o.push(tidy(c));
    sc["original"] = o;
  }
  Json j = Json::object();
  j["root"] = s.root;
  j["scale"] = sc;
  return j;
}

bool scaleFromJson(const Json& j, ScaleSetting& out, std::string* why) {
  out = ScaleSetting{};
  auto bad = [&](const std::string& m) { if (why) *why = m; out = ScaleSetting{}; return false; };
  if (j.isNull()) return true;
  if (!j.isObject()) return bad("a scale must be an object");
  const Json& sc = j["scale"];
  if (sc.isNull()) return true;
  const int root = wrapRoot(static_cast<int>(std::clamp(j["root"].number(0), -1000.0, 1000.0)));
  if (sc.isString()) {
    const ScaleSetting* lib = findScale(sc.string());
    if (!lib) return bad("no scale \"" + sc.string() + "\"");
    out = *lib;
    out.root = root;
    return true;
  }
  if (!sc.isObject() || !sc["notes"].isArray()) return bad("a scale needs \"notes\"");
  const int n = static_cast<int>(sc["notes"].size());
  if (n < 1 || n > kMaxScaleNotes) return bad("a scale has 1 to " + std::to_string(kMaxScaleNotes) + " notes");
  const double keys = sc["keys"].number(12), period = sc["period"].number(1200);
  if (!(keys >= 1 && keys <= 128)) return bad("a scale's \"keys\" must be 1 to 128");
  if (!(period >= 1 && period <= 12000)) return bad("a scale's \"period\" must be 1 to 12000 cents");
  Scale s;
  s.n = n;
  s.keys = static_cast<int>(keys);
  s.period = tidy(period);
  for (int i = 0; i < n; ++i) {
    const Json& note = sc["notes"][i];
    const double k = note[0].number(-1), c = note[1].number(NAN);
    if (!(k >= 0 && k < s.keys) || (i == 0 && k != 0) || (i > 0 && k <= s.key[static_cast<std::size_t>(i - 1)]))
      return bad("a scale's notes must be on rising keys, the first on 0");
    if (!(std::fabs(c) <= 12000)) return bad("a scale's cents must be numbers");
    s.key[static_cast<std::size_t>(i)] = static_cast<int16_t>(k);
    s.cents[static_cast<std::size_t>(i)] = static_cast<float>(tidy(c));
  }
  out.on = true;
  out.root = root;
  out.scale = s;
  out.name = sc["name"].string("Scale");
  out.group = sc["group"].string("");
  out.kind = sc["kind"].string("");
  out.source = sc["source"].string("");
  if (sc["original"].isArray() && static_cast<int>(sc["original"].size()) == n)
    for (auto& c : sc["original"].items()) out.original.push_back(static_cast<float>(tidy(c.number(0))));
  return true;
}

// ============================================================== the library

namespace {

using Notes = std::vector<std::pair<int, double>>;   // key, cents
double ratio(double a, double b) { return 1200.0 * std::log2(a / b); }

struct Builder {
  std::vector<ScaleSetting> all;
  void add(const char* name, const char* group, const char* kind, const char* source, const Notes& notes, int keys = 12, double period = 1200) {
    ScaleSetting s;
    s.on = true;
    s.name = name; s.group = group; s.kind = kind; s.source = source;
    s.scale.keys = keys;
    s.scale.period = tidy(period);
    for (auto& [k, c] : notes) {
      s.scale.key[static_cast<std::size_t>(s.scale.n)] = static_cast<int16_t>(k);
      s.scale.cents[static_cast<std::size_t>(s.scale.n++)] = static_cast<float>(tidy(c));
    }
    all.push_back(std::move(s));
  }
  // Steps of the piano's own tuning.
  void piano(const char* name, std::initializer_list<int> keys) {
    Notes n;
    for (int k : keys) n.emplace_back(k, 100.0 * k);
    add(name, "Western", "theory", "Equal temperament", n);
  }
  // Every step on a key of its own, `period` cents in n equal parts.
  void equal(const char* name, const char* group, const char* kind, const char* source, int n, double period = 1200) {
    Notes v;
    for (int i = 0; i < n; ++i) v.emplace_back(i, period * i / n);
    add(name, group, kind, source, v, n, period);
  }
  // Turkish theory: the octave in 53 commas.
  void commas(const char* name, std::initializer_list<std::pair<int, int>> notes) {
    Notes v;
    for (auto& [k, c] : notes) v.emplace_back(k, 1200.0 * c / 53.0);
    add(name, "Turkish makam", "theory", "Written theory, in 53rds of an octave. Players place several of these notes differently.", v);
  }
};

}  // namespace

const std::vector<ScaleSetting>& scaleLibrary() {
  static const std::vector<ScaleSetting> lib = [] {
    Builder b;
    b.piano("Piano tuning", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
    b.piano("Major", {0, 2, 4, 5, 7, 9, 11});
    b.piano("Minor", {0, 2, 3, 5, 7, 8, 10});
    b.piano("Dorian", {0, 2, 3, 5, 7, 9, 10});
    b.piano("Phrygian", {0, 1, 3, 5, 7, 8, 10});
    b.piano("Lydian", {0, 2, 4, 6, 7, 9, 11});
    b.piano("Mixolydian", {0, 2, 4, 5, 7, 9, 10});
    b.piano("Locrian", {0, 1, 3, 5, 6, 8, 10});
    b.piano("Harmonic Minor", {0, 2, 3, 5, 7, 8, 11});
    b.piano("Melodic Minor", {0, 2, 3, 5, 7, 9, 11});
    b.piano("Major Pentatonic", {0, 2, 4, 7, 9});
    b.piano("Minor Pentatonic", {0, 3, 5, 7, 10});
    b.piano("Blues", {0, 3, 5, 6, 7, 10});
    b.piano("Whole Tone", {0, 2, 4, 6, 8, 10});

    // Historical and just tunings: how an octave was tuned, not which notes to play.
    const char* hist = "Historical & just";
    b.add("Just major", hist, "theory", "Whole-number ratios: 9/8, 5/4, 4/3, 3/2, 5/3, 15/8",
          {{0, 0}, {2, ratio(9, 8)}, {4, ratio(5, 4)}, {5, ratio(4, 3)}, {7, ratio(3, 2)}, {9, ratio(5, 3)}, {11, ratio(15, 8)}});
    b.add("Just minor", hist, "theory", "Whole-number ratios: 9/8, 6/5, 4/3, 3/2, 8/5, 9/5",
          {{0, 0}, {2, ratio(9, 8)}, {3, ratio(6, 5)}, {5, ratio(4, 3)}, {7, ratio(3, 2)}, {8, ratio(8, 5)}, {10, ratio(9, 5)}});
    {
      // Chains of fifths: Eb … G#, with the root as C.
      auto fifths = [](double fifth) {
        Notes n;
        for (int k = 0; k < 12; ++k) {
          int f = (k * 7) % 12;          // fifths above the root that reach this key
          if (f > 8) f -= 12;            // F, Bb and Eb are below it
          n.emplace_back(k, f * fifth - 1200.0 * std::floor(f * fifth / 1200.0));
        }
        return n;
      };
      b.add("Pythagorean", hist, "theory", "Pure fifths (3/2), E flat to G sharp", fifths(ratio(3, 2)));
      b.add("Quarter-comma meantone", hist, "theory", "Pure major thirds (5/4), E flat to G sharp", fifths(ratio(5, 1) / 4.0));
    }
    b.add("Werckmeister III", hist, "theory", "Andreas Werckmeister, 1691",
          {{0, 0}, {1, 90.225}, {2, 192.18}, {3, 294.135}, {4, 390.225}, {5, 498.045}, {6, 588.27}, {7, 696.09}, {8, 792.18}, {9, 888.27}, {10, 996.09}, {11, 1092.18}});
    b.add("Harmonics 8 to 16", hist, "theory", "The harmonic series, from its 8th harmonic to its 16th",
          {{0, 0}, {2, ratio(9, 8)}, {4, ratio(10, 8)}, {6, ratio(11, 8)}, {7, ratio(12, 8)}, {8, ratio(13, 8)}, {10, ratio(14, 8)}, {11, ratio(15, 8)}});

    const char* arab = "Arab maqam";
    const char* arabSource = "Written quarter tones. Players shade them by region and by phrase.";
    b.add("Rast", arab, "theory", arabSource, {{0, 0}, {2, 200}, {4, 350}, {5, 500}, {7, 700}, {9, 900}, {11, 1050}});
    b.add("Bayati", arab, "theory", arabSource, {{0, 0}, {2, 150}, {3, 300}, {5, 500}, {7, 700}, {8, 800}, {10, 1000}});
    b.add("Sikah", arab, "theory", arabSource, {{0, 0}, {1, 150}, {3, 350}, {5, 550}, {7, 700}, {8, 850}, {10, 1050}});
    b.add("Saba", arab, "theory", arabSource, {{0, 0}, {2, 150}, {3, 300}, {4, 400}, {7, 700}, {8, 800}, {10, 1000}});
    b.add("Hijaz", arab, "theory", arabSource, {{0, 0}, {1, 100}, {4, 400}, {5, 500}, {7, 700}, {8, 800}, {10, 1000}});

    b.commas("Turkish Rast", {{0, 0}, {2, 9}, {4, 17}, {5, 22}, {7, 31}, {9, 40}, {11, 48}});
    b.commas("Turkish Uşşak", {{0, 0}, {2, 8}, {3, 13}, {5, 22}, {7, 31}, {8, 35}, {10, 44}});
    b.commas("Turkish Hicaz", {{0, 0}, {1, 5}, {4, 17}, {5, 22}, {7, 31}, {9, 39}, {10, 44}});

    // Farhat's tones as listed in table 1 of arXiv:2108.01283, from Sol.
    const char* farhat = "After Hormoz Farhat, as listed in arXiv:2108.01283. Its neutral steps vary by about 20 cents in practice.";
    b.add("Shur", "Persian dastgah", "theory", farhat, {{0, 0}, {1, 135}, {3, 295}, {5, 500}, {7, 700}, {8, 790}, {10, 995}});
    {
      const double c[] = {0, 90, 135, 205, 295, 340, 410, 500, 565, 630, 700, 790, 835, 905, 995, 1040, 1110};
      Notes n;
      for (int i = 0; i < 17; ++i) n.emplace_back(i, c[i]);
      b.add("Persian 17 tones", "Persian dastgah", "theory", farhat, n, 17);
    }

    b.add("Slendro", "Javanese gamelan", "measured", "An average of gamelans measured by Surjodiningrat and others, worked out by Sethares. Every gamelan has its own.",
          {{0, 0}, {2, 231}, {5, 474}, {7, 717}, {10, 955}}, 12, 1208);

    b.add("7 equal steps", "Thai", "theory", "The textbook account of Thai tuning, which later measurements dispute.",
          {{0, 0}, {2, 1200.0 / 7}, {3, 2400.0 / 7}, {5, 3600.0 / 7}, {7, 4800.0 / 7}, {9, 6000.0 / 7}, {10, 7200.0 / 7}});

    const char* xp = "Experimental";
    b.equal("17 equal steps", xp, "theory", "The octave in 17 equal parts", 17);
    b.equal("19 equal steps", xp, "theory", "The octave in 19 equal parts", 19);
    b.equal("22 equal steps", xp, "theory", "The octave in 22 equal parts", 22);
    b.equal("24 equal steps", xp, "theory", "Quarter tones: the octave in 24 equal parts", 24);
    b.equal("31 equal steps", xp, "theory", "The octave in 31 equal parts", 31);
    b.equal("41 equal steps", xp, "theory", "The octave in 41 equal parts", 41);
    b.equal("53 equal steps", xp, "theory", "The octave in 53 equal parts, or commas", 53);
    b.equal("72 equal steps", xp, "theory", "The octave in 72 equal parts", 72);
    {
      const int r[][2] = {{1, 1}, {81, 80}, {33, 32}, {21, 20}, {16, 15}, {12, 11}, {11, 10}, {10, 9}, {9, 8}, {8, 7}, {7, 6}, {32, 27}, {6, 5}, {11, 9}, {5, 4},
                          {14, 11}, {9, 7}, {21, 16}, {4, 3}, {27, 20}, {11, 8}, {7, 5}, {10, 7}, {16, 11}, {40, 27}, {3, 2}, {32, 21}, {14, 9}, {11, 7}, {8, 5},
                          {18, 11}, {5, 3}, {27, 16}, {12, 7}, {7, 4}, {16, 9}, {9, 5}, {20, 11}, {11, 6}, {15, 8}, {40, 21}, {64, 33}, {160, 81}};
      Notes n;
      int i = 0;
      for (auto& x : r) n.emplace_back(i++, ratio(x[0], x[1]));
      b.add("Partch 43 tones", xp, "composed", "Harry Partch, Genesis of a Music", n, i);
    }
    b.equal("Bohlen-Pierce", xp, "composed", "Heinz Bohlen; John Pierce and Max Mathews. Repeats at 3/1, an octave and a fifth.", 13, ratio(3, 1));
    b.equal("Carlos Alpha", xp, "composed", "Wendy Carlos. 78 cents a step, with no octave.", 1, 78.0);
    b.equal("Carlos Beta", xp, "composed", "Wendy Carlos. 63.8 cents a step, with no octave.", 1, 63.8);
    b.equal("Carlos Gamma", xp, "composed", "Wendy Carlos. 35.1 cents a step, with no octave.", 1, 35.1);
    return b.all;
  }();
  return lib;
}

const ScaleSetting* findScale(std::string_view name) {
  for (auto& s : scaleLibrary())
    if (s.name == name) return &s;
  return nullptr;
}

}  // namespace sk
