#include "device/fallback.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace chordgen::device {
namespace {

// "deg,qual,ext+ext,bass" -> Chord (the Markov state format).
std::optional<Chord> parse_state(const std::string& s) {
  std::vector<std::string> f;
  std::stringstream ss(s);
  std::string part;
  while (std::getline(ss, part, ',')) f.push_back(part);
  while (f.size() < 4) f.emplace_back();
  if (f[0].empty() || !std::isdigit(static_cast<unsigned char>(f[0][0]))) return std::nullopt;
  const auto q = quality_from_string(f[1]);
  if (!q) return std::nullopt;
  ExtensionSet ext;
  std::stringstream es(f[2]);
  while (std::getline(es, part, '+'))
    if (!part.empty())
      if (auto e = extension_from_string(part)) ext.insert(*e);
  std::optional<int> bass;
  if (!f[3].empty()) bass = std::stoi(f[3]);
  return Chord::make(std::stoi(f[0]), *q, ext, bass);
}

std::uint64_t mix(std::uint64_t& s) {
  std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}
double uniform(std::uint64_t& s) {
  return static_cast<double>(mix(s) >> 11) * 0x1.0p-53;
}

}  // namespace

MarkovFallback MarkovFallback::load(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path.string());
  const auto j = nlohmann::json::parse(in);
  if (j.value("format", "") != "chordgen-markov")
    throw std::runtime_error("not a chordgen Markov table");
  MarkovFallback m;
  for (const auto& s : j.at("states")) {
    auto c = parse_state(s.get<std::string>());
    m.valid_.push_back(c.has_value());
    m.states_.push_back(c.value_or(Chord::make(0, Quality::Maj)));
  }
  m.eos_ = j.value("eos", 1);
  for (const auto& [name, t] : j.at("tables").items()) {
    const auto mode = mode_from_string(name);
    if (!mode) continue;
    Table tab;
    for (const auto& e : t.at("start")) tab.start.emplace_back(e[0].get<int>(), e[1].get<float>());
    for (const auto& [ctx, row] : t.at("next").items()) {
      auto& r = tab.next[std::stoi(ctx)];
      for (const auto& e : row) r.emplace_back(e[0].get<int>(), e[1].get<float>());
    }
    m.tables_[static_cast<int>(*mode)] = std::move(tab);
  }
  if (m.tables_.empty()) throw std::runtime_error("Markov table has no modes");
  auto read_row = [](const nlohmann::json& row) {
    Row r;
    for (const auto& e : row) r.emplace_back(e[0].get<int>(), e[1].get<float>());
    return r;
  };
  if (j.contains("cells")) {
    for (const auto& [key, cell] : j.at("cells").items()) {
      Table t;
      t.start = read_row(cell.at("start"));
      for (const auto& [ctx, row] : cell.at("next").items()) t.next[std::stoi(ctx)] = read_row(row);
      m.cells_[key] = std::move(t);
    }
  }
  if (j.contains("order2")) {
    for (const auto& [mode, rows] : j.at("order2").items()) {
      auto& dst = mode == "minor" ? m.order2_minor_ : m.order2_major_;
      for (const auto& [ctx, row] : rows.items()) {
        const auto comma = ctx.find(',');
        const auto a = static_cast<std::uint64_t>(std::stoul(ctx.substr(0, comma)));
        const auto b = static_cast<std::uint64_t>(std::stoul(ctx.substr(comma + 1)));
        dst[(a << 32) | b] = read_row(row);
      }
    }
  }
  return m;
}

const MarkovFallback::Table* MarkovFallback::cell(std::string_view style, int complexity,
                                                  Mode mode) const {
  if (style.empty() || complexity <= 0) return nullptr;
  const auto it = cells_.find(std::string(style) + "|" + std::to_string(complexity) + "|" +
                              std::string(to_string(mode)));
  return it != cells_.end() ? &it->second : nullptr;
}

const MarkovFallback::Row& MarkovFallback::row_for(Mode mode, const Table* cell, int prev2,
                                                   int prev) const {
  const Table& t = table(mode);
  if (prev < 0) return cell && !cell->start.empty() ? cell->start : t.start;
  if (cell) {
    const auto it = cell->next.find(prev);
    if (it != cell->next.end()) return it->second;
  }
  const bool minor_family = mode == Mode::Minor || mode == Mode::Dorian;
  const auto& order2 = minor_family ? order2_minor_ : order2_major_;
  if (prev2 >= 0) {
    const auto it =
        order2.find((static_cast<std::uint64_t>(prev2) << 32) | static_cast<std::uint64_t>(prev));
    if (it != order2.end()) return it->second;
  }
  const auto it = t.next.find(prev);
  return it != t.next.end() ? it->second : t.start;
}

int MarkovFallback::index_of(const Chord& c) const {
  for (std::size_t i = 0; i < states_.size(); ++i)
    if (valid_[i] && states_[i].harmony_equals(c)) return static_cast<int>(i);
  return -1;
}

std::vector<Chord> MarkovFallback::by_root(Mode mode, std::span<const Chord> history,
                                           std::string_view style, int complexity) const {
  const Table* cel = cell(style, complexity, mode);
  const int prev = history.empty() ? -1 : index_of(history.back());
  const int prev2 = history.size() >= 2 ? index_of(history[history.size() - 2]) : -1;
  // Rows from the most to the least specific: after the history, then the start.
  const std::array<const Row*, 2> rows = {&row_for(mode, cel, prev2, prev),
                                          &row_for(mode, cel, -1, -1)};
  std::vector<Chord> out;
  for (int d = 0; d < 12; ++d) {
    std::optional<Chord> pick;
    for (const Row* r : rows) {
      float best = -1;
      for (const auto& [s, p] : *r) {
        if (s == eos_ || !valid_[static_cast<std::size_t>(s)] || p <= best) continue;
        const Chord& c = states_[static_cast<std::size_t>(s)];
        if (c.degree() != d || c.quality() == Quality::Power) continue;
        best = p;
        pick = c;
      }
      if (pick) break;
    }
    if (!pick) {  // the scale's triad on this degree; a major triad off the scale
      const auto in = [&](int x) { return in_scale(mode, (d + x) % 12); };
      Quality q = Quality::Maj;
      if (in_scale(mode, d)) {
        if (in(3) && in(7))
          q = Quality::Min;
        else if (in(3) && in(6))
          q = Quality::Dim;
      }
      pick = Chord::make(d, q);
    }
    out.push_back(Chord::make(pick->degree(), pick->quality(), pick->extensions()));
  }
  return out;
}

std::vector<Chord> MarkovFallback::next(Mode mode, std::span<const Chord> history, int k,
                                        std::string_view style, int complexity) const {
  const Table* cel = cell(style, complexity, mode);
  const int prev = history.empty() ? -1 : index_of(history.back());
  const int prev2 = history.size() >= 2 ? index_of(history[history.size() - 2]) : -1;
  std::vector<Chord> out;
  for (const Row* r : {&row_for(mode, cel, prev2, prev), &row_for(mode, cel, -1, -1)}) {
    Row sorted = *r;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const auto& a, const auto& b) { return a.second > b.second; });
    for (const auto& [s, p] : sorted) {
      if (static_cast<int>(out.size()) >= k) return out;
      if (s == eos_ || !valid_[static_cast<std::size_t>(s)]) continue;
      const Chord& c = states_[static_cast<std::size_t>(s)];
      if (c.quality() == Quality::Power) continue;
      const Chord root = Chord::make(c.degree(), c.quality(), c.extensions());
      if (std::find(out.begin(), out.end(), root) == out.end()) out.push_back(root);
    }
  }
  return out;
}

const MarkovFallback::Table& MarkovFallback::table(Mode m) const {
  auto it = tables_.find(static_cast<int>(m));
  if (it == tables_.end()) it = tables_.find(static_cast<int>(Mode::Major));
  if (it == tables_.end()) it = tables_.begin();
  return it->second;
}

std::vector<Chord> MarkovFallback::generate(int n, Mode mode, bool loop, std::uint64_t seed,
                                            std::span<const Chord> current,
                                            std::span<const bool> locked, std::string_view style,
                                            int complexity) const {
  const Table* cel = cell(style, complexity, mode);
  auto next_row = [&](int prev2, int prev) -> const Row& {
    return row_for(mode, cel, prev2, prev);
  };
  std::uint64_t rng = seed ^ 0xFA11BACCull;
  auto sample = [&](const std::vector<std::pair<int, float>>& row, int avoid) {
    double total = 0;
    for (const auto& [s, p] : row)
      if (s != avoid && s != eos_ && valid_[static_cast<std::size_t>(s)]) total += p;
    double u = uniform(rng) * total;
    for (const auto& [s, p] : row) {
      if (s == avoid || s == eos_ || !valid_[static_cast<std::size_t>(s)]) continue;
      if ((u -= p) <= 0) return s;
    }
    return row.empty() ? 2 : row.front().first;
  };
  std::vector<int> best;
  double best_closure = -1;
  for (int attempt = 0; attempt < (loop ? 50 : 1); ++attempt) {
    std::vector<int> seq;
    for (int i = 0; i < n; ++i) {
      const auto ui = static_cast<std::size_t>(i);
      if (ui < locked.size() && locked[ui] && ui < current.size()) {
        seq.push_back(index_of(current[ui]));
        continue;
      }
      const int prev = seq.empty() ? -1 : seq.back();
      const int prev2 = seq.size() >= 2 ? seq[seq.size() - 2] : -1;
      seq.push_back(sample(next_row(prev2, prev), prev));
    }
    if (!loop) {
      best = seq;
      break;
    }
    double closure = 0;
    for (const auto& [s, p] : next_row(seq.size() >= 2 ? seq[seq.size() - 2] : -1, seq.back()))
      if (s == seq.front()) closure = p;
    if (closure > best_closure) best_closure = closure, best = seq;
    if (closure >= 0.05) break;
  }
  std::vector<Chord> out;
  for (std::size_t i = 0; i < best.size(); ++i) {
    if (best[i] < 0 && i < current.size())
      out.push_back(current[i]);
    else
      out.push_back(states_[static_cast<std::size_t>(std::max(best[i], 0))]);
  }
  return out;
}

}  // namespace chordgen::device
