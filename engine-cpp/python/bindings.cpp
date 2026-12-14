#include <algorithm>
// Python bindings for the harness and tests: the same voicing (and later rhythm) code as the
// device. Chords cross as JSON-shaped dicts, which keeps the binding small.
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <memory>
#include <string>
#include <vector>

#include "core/chord.hpp"
#include "core/format.hpp"
#include "core/json.hpp"
#include "device/params.hpp"
#include "rhythm/rhythm.hpp"
#include "voicing/voicing.hpp"

namespace py = pybind11;
using namespace chordgen;

namespace {

Chord chord_from_dict(const py::dict& d) {
  nlohmann::json j;
  j["degree"] = d["degree"].cast<int>();
  j["quality"] = d["quality"].cast<std::string>();
  j["extensions"] = d.contains("extensions") ? d["extensions"].cast<std::vector<std::string>>()
                                             : std::vector<std::string>{};
  if (d.contains("bass") && !d["bass"].is_none()) j["bass"] = d["bass"].cast<int>();
  if (d.contains("duration") && !d["duration"].is_none()) j["duration"] = d["duration"].cast<int>();
  return chord_from_json(j);
}

voicing::Params params_from_dict(const py::dict& d) {
  voicing::Params p;
  if (d.contains("style")) {
    const auto name = d["style"].cast<std::string>();
    if (!voicing::style_from_string(name, p.style))
      throw py::value_error("unknown voicing style " + name);
  }
  auto get_int = [&](const char* k, int& v) {
    if (d.contains(k)) v = d[k].cast<int>();
  };
  auto get_dbl = [&](const char* k, double& v) {
    if (d.contains(k)) v = d[k].cast<double>();
  };
  get_int("voices", p.voices);
  get_dbl("density", p.density);
  get_int("register_center", p.register_center);
  get_int("range_low", p.range_low);
  get_int("range_high", p.range_high);
  get_int("bass_low", p.bass_low);
  get_int("bass_high", p.bass_high);
  get_dbl("spread", p.spread);
  get_int("complexity", p.complexity);
  if (d.contains("melodic_top")) p.melodic_top = d["melodic_top"].cast<bool>();
  get_dbl("smoothness", p.smoothness);
  if (d.contains("inversions")) p.inversions = d["inversions"].cast<bool>();
  get_dbl("bass_inversions", p.bass_inversions);
  return p;
}

// params["overrides"]: [{"bass": "auto|root|third|fifth|seventh", "shift": int}, ...]
std::vector<voicing::ChordOverride> overrides_from_dict(const py::dict& d) {
  std::vector<voicing::ChordOverride> out;
  if (!d.contains("overrides") || d["overrides"].is_none()) return out;
  for (const auto& item : d["overrides"].cast<py::list>()) {
    voicing::ChordOverride o;
    if (!item.is_none()) {
      const auto od = item.cast<py::dict>();
      if (od.contains("bass")) {
        const auto b = od["bass"].cast<std::string>();
        if (b == "root")
          o.bass = voicing::BassChoice::Root;
        else if (b == "third")
          o.bass = voicing::BassChoice::Third;
        else if (b == "fifth")
          o.bass = voicing::BassChoice::Fifth;
        else if (b == "seventh")
          o.bass = voicing::BassChoice::Seventh;
        else if (b != "auto")
          throw py::value_error("unknown bass choice " + b);
      }
      if (od.contains("shift"))
        o.shift = static_cast<std::int8_t>(std::clamp(od["shift"].cast<int>(), -4, 4));
    }
    out.push_back(o);
  }
  return out;
}

py::list voice(const py::list& chords, int tonic, const py::dict& params) {
  std::vector<Chord> cs;
  for (const auto& c : chords) cs.push_back(chord_from_dict(c.cast<py::dict>()));
  if (cs.size() > voicing::kMaxChords) throw py::value_error("at most 16 chords");
  static thread_local auto engine = std::make_unique<voicing::VoicingEngine>();
  std::vector<voicing::Voicing> out(cs.size());
  const auto ov = overrides_from_dict(params);
  engine->voice(cs, tonic, params_from_dict(params), out, nullptr, ov);
  py::list result;
  for (const auto& v : out) {
    py::dict d;
    d["notes"] = std::vector<int>(v.upper().begin(), v.upper().end());
    d["bass"] = static_cast<int>(v.bass);
    d["style"] = std::string(voicing::to_string(v.style));
    result.append(d);
  }
  return result;
}

template <typename E, std::size_t N>
E enum_from(const py::dict& d, const char* key, const std::array<const char*, N>& names,
            E fallback) {
  if (!d.contains(key)) return fallback;
  const auto v = d[key].cast<std::string>();
  for (std::size_t i = 0; i < N; ++i)
    if (v == names[i]) return static_cast<E>(i);
  throw py::value_error(std::string("bad ") + key + ": " + v);
}

rhythm::PerformParams perform_from_dict(const py::dict& d) {
  rhythm::PerformParams p;
  auto dbl = [&](const char* k, double& v) {
    if (d.contains(k)) v = d[k].cast<double>();
  };
  auto num = [&](const char* k, int& v) {
    if (d.contains(k)) v = d[k].cast<int>();
  };
  dbl("swing", p.swing);
  num("swing_grid", p.swing_grid);
  dbl("syncopation", p.syncopation);
  dbl("strum_ms", p.strum_ms);
  dbl("strum_curve", p.strum_curve);
  dbl("humanize_ms", p.humanize_ms);
  dbl("humanize_vel", p.humanize_vel);
  num("velocity", p.velocity);
  num("accent_depth", p.accent_depth);
  num("top_boost", p.top_boost);
  dbl("gate", p.gate);
  dbl("density", p.density);
  dbl("variation", p.variation);
  dbl("tempo_bpm", p.tempo_bpm);
  dbl("feel_amount", p.feel_amount);
  if (d.contains("legato")) p.legato = d["legato"].cast<bool>();
  if (d.contains("sustain_pedal")) p.sustain_pedal = d["sustain_pedal"].cast<bool>();
  if (d.contains("seed")) p.seed = d["seed"].cast<std::uint64_t>();
  p.strum_dir =
      enum_from(d, "strum_dir",
                std::array<const char*, 6>{"pattern", "none", "down", "up", "alternate", "random"},
                rhythm::StrumDir::Pattern);
  p.dynamics =
      enum_from(d, "dynamics", std::array<const char*, 4>{"flat", "build", "swell", "fade"},
                rhythm::Dynamics::Flat);
  p.feel =
      enum_from(d, "feel", std::array<const char*, 4>{"straight", "laid_back", "on_top", "pocket"},
                rhythm::Feel::Straight);
  p.bass_mode = enum_from(
      d, "bass_mode", std::array<const char*, 5>{"root", "alternate", "walking", "pedal", "off"},
      rhythm::BassMode::Root);
  return p;
}

// Render `loops` repetitions of a voiced progression with a pattern: [{ppq, type, channel, note,
// value}].
py::list render(const py::list& chords, int tonic, const py::dict& voicing_params,
                const std::string& pattern_json, const py::dict& perform,
                const py::dict& arrange_opts, int loops) {
  std::vector<Chord> cs;
  for (const auto& c : chords) cs.push_back(chord_from_dict(c.cast<py::dict>()));
  if (cs.empty() || cs.size() > voicing::kMaxChords) throw py::value_error("1 to 16 chords");
  auto venger = std::make_unique<voicing::VoicingEngine>();
  std::vector<voicing::Voicing> vs(cs.size());
  const auto ov = overrides_from_dict(voicing_params);
  venger->voice(cs, tonic, params_from_dict(voicing_params), vs, nullptr, ov);
  rhythm::ArrangeOptions opt;
  opt.tonic = tonic;
  opt.harmonic_rhythm =
      enum_from(arrange_opts, "harmonic_rhythm",
                std::array<const char*, 4>{"even", "long_short", "model", "custom"},
                rhythm::HarmonicRhythm::Even);
  if (arrange_opts.contains("bars")) opt.bars = arrange_opts["bars"].cast<int>();
  if (arrange_opts.contains("loop")) opt.loop = arrange_opts["loop"].cast<bool>();
  auto arr = std::make_unique<rhythm::Arrangement>();
  rhythm::arrange(cs, vs, rhythm::pattern_from_json(nlohmann::json::parse(pattern_json)), opt,
                  *arr);
  const auto p = perform_from_dict(perform);
  auto perf = std::make_unique<rhythm::Performer>();
  std::vector<rhythm::Event> ev(65536);
  const int n = perf->render(*arr, p, 0.0, arr->loop_length * std::max(1, loops), ev);
  rhythm::NoteTracker tracker;
  std::array<rhythm::Event, 4> tmp{};
  py::list out;
  auto add = [&](const rhythm::Event& e) {
    py::dict d;
    d["ppq"] = e.ppq;
    d["type"] = e.type == rhythm::EventType::NoteOn    ? "on"
                : e.type == rhythm::EventType::NoteOff ? "off"
                                                       : "cc";
    d["channel"] = static_cast<int>(e.channel);
    d["note"] = static_cast<int>(e.data1);
    d["value"] = static_cast<int>(e.data2);
    out.append(d);
  };
  for (int i = 0; i < n; ++i) {
    const int k = tracker.process(ev[static_cast<std::size_t>(i)], tmp);
    for (int j = 0; j < k; ++j) add(tmp[static_cast<std::size_t>(j)]);
  }
  std::array<rhythm::Event, 2048> offs{};  // release anything still sounding at the end
  const int m = tracker.all_off(arr->loop_length * std::max(1, loops), offs);
  for (int j = 0; j < m; ++j) add(offs[static_cast<std::size_t>(j)]);
  return out;
}

}  // namespace

PYBIND11_MODULE(chordgen_engine, m) {
  m.doc() = "chordgen C++ engine (voicing, display) for the harness";
  m.def("params", [] {
    // The device parameter table (device/params.hpp): the .amxd builder's source of truth.
    py::list out;
    for (const auto& spec : device::kParams) {
      py::dict d;
      d["id"] = std::string(spec.id);
      d["label"] = std::string(spec.label);
      d["kind"] = spec.kind == device::Kind::Continuous ? "continuous"
                  : spec.kind == device::Kind::Int      ? "int"
                  : spec.kind == device::Kind::Toggle   ? "toggle"
                                                        : "enum";
      d["min"] = spec.min;
      d["max"] = spec.max;
      d["default"] = spec.def;
      d["options"] = std::string(spec.options);
      out.append(d);
    }
    return out;
  });
  m.def("voice", &voice, py::arg("chords"), py::arg("tonic"), py::arg("params") = py::dict(),
        "Voice a key-relative progression; returns [{notes, bass, style}].");
  m.def("chord_symbol", [](const py::dict& c, int tonic, const std::string& mode) {
    return chord_symbol(chord_from_dict(c),
                        Key{tonic, mode_from_string(mode).value_or(Mode::Major)});
  });
  m.def("roman_numeral", [](const py::dict& c, int tonic, const std::string& mode) {
    return roman_numeral(chord_from_dict(c),
                         Key{tonic, mode_from_string(mode).value_or(Mode::Major)});
  });
  m.def("render", &render, py::arg("chords"), py::arg("tonic"), py::arg("voicing"),
        py::arg("pattern_json"), py::arg("perform"), py::arg("arrange"), py::arg("loops") = 1,
        "Voice and perform a progression with a rhythm pattern; returns MIDI events in PPQ.");
  py::list styles;
  for (int i = 0; i < voicing::kNumStyles; ++i)
    styles.append(std::string(voicing::to_string(static_cast<voicing::Style>(i))));
  m.attr("VOICING_STYLES") = styles;
}
