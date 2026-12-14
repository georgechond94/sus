#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "rhythm/rhythm.hpp"

namespace chordgen::rhythm {
namespace {

template <typename E, std::size_t N>
E pick(const std::string& s, const std::array<std::string_view, N>& names, const char* what) {
  for (std::size_t i = 0; i < N; ++i)
    if (names[i] == s) return static_cast<E>(i);
  throw std::invalid_argument(std::string("unknown ") + what + ": " + s);
}

constexpr std::array<std::string_view, 3> kKinds = {"hits", "sustain", "arp"};
constexpr std::array<std::string_view, 5> kVoices = {"all", "upper", "top", "bass", "nobass"};
constexpr std::array<std::string_view, 5> kArp = {"up", "down", "updown", "random", "as_played"};
// StrumDir::Pattern (index 0) is not a file value.
constexpr std::array<std::string_view, 6> kStrum = {"pattern", "none",      "down",
                                                    "up",      "alternate", "random"};

}  // namespace

Pattern pattern_from_json(const nlohmann::json& j) {
  Pattern p;
  const auto name = j.at("name").get<std::string>();
  std::copy_n(name.begin(), std::min(name.size(), p.name.size() - 1), p.name.begin());
  p.kind = pick<PatternKind>(j.at("kind").get<std::string>(), kKinds, "pattern kind");
  p.steps_per_bar = j.at("steps_per_bar").get<int>();
  if (p.steps_per_bar != 12 && p.steps_per_bar != 16 && p.steps_per_bar != 24)
    throw std::invalid_argument("steps_per_bar must be 12, 16 or 24");
  p.bars = j.value("bars", 1);
  if (p.bars < 1 || p.bars > 2 || p.steps_per_bar * p.bars > 48)
    throw std::invalid_argument("a pattern is one or two bars of at most 48 steps");
  p.swing_grid = j.value("swing_grid", 8);
  p.strum = pick<StrumDir>(j.value("strum", std::string("none")), kStrum, "strum");
  if (j.contains("arp")) {
    const auto& a = j.at("arp");
    p.arp_order = pick<ArpOrder>(a.at("order").get<std::string>(), kArp, "arp order");
    p.arp_octaves = a.value("octaves", 1);
    p.arp_bass = a.value("include_bass", false);
  }
  for (const auto& s : j.value("steps", nlohmann::json::array())) {
    if (p.n_steps >= static_cast<int>(p.steps.size()))
      throw std::invalid_argument("too many steps");
    Step st;
    st.step = static_cast<std::int16_t>(s.at("step").get<int>());
    if (st.step < 0 || st.step >= p.steps_per_bar * p.bars)
      throw std::invalid_argument("step out of range");
    st.p = s.value("p", 1.0f);
    st.vel = static_cast<std::uint8_t>(std::clamp(s.value("vel", 96), 1, 127));
    st.accent = s.value("accent", false);
    st.len = s.value("len", 1.0f);
    st.voices = pick<Voices>(s.value("voices", std::string("all")), kVoices, "voices");
    st.tie = s.value("tie", false);
    st.push = s.value("push", false);
    st.nudge = s.value("nudge", 0.0f);
    p.steps[static_cast<std::size_t>(p.n_steps++)] = st;
  }
  if (p.n_steps == 0) {  // a sustain pattern may omit its single step
    p.steps[0] = Step{};
    p.n_steps = 1;
  }
  return p;
}

}  // namespace chordgen::rhythm
