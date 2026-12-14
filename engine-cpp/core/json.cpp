#include "core/json.hpp"

#include <string>

namespace chordgen {
namespace {

int get_int(const nlohmann::json& j, const char* field) {
  // JSON booleans are not integers here (degree `true` must not become 1).
  if (!j.is_number_integer()) throw ChordError(std::string(field) + " must be an integer");
  return j.get<int>();
}

const nlohmann::json& require(const nlohmann::json& j, const char* field) {
  if (!j.is_object() || !j.contains(field)) throw ChordError(std::string("missing field ") + field);
  return j.at(field);
}

}  // namespace

Chord chord_from_json(const nlohmann::json& j) {
  const int degree = get_int(require(j, "degree"), "degree");
  const auto& q = require(j, "quality");
  if (!q.is_string()) throw ChordError("quality must be a string");
  const auto quality = quality_from_string(q.get<std::string>());
  if (!quality) throw ChordError("unknown quality " + q.get<std::string>());

  ExtensionSet exts;
  if (j.contains("extensions")) {
    const auto& arr = j.at("extensions");
    if (!arr.is_array()) throw ChordError("extensions must be an array");
    for (const auto& e : arr) {
      if (!e.is_string()) throw ChordError("extension must be a string");
      const auto ext = extension_from_string(e.get<std::string>());
      if (!ext) throw ChordError("unknown extension " + e.get<std::string>());
      if (exts.contains(*ext)) throw ChordError("duplicate extension " + e.get<std::string>());
      exts.insert(*ext);
    }
  }
  std::optional<int> bass;
  if (j.contains("bass") && !j.at("bass").is_null()) bass = get_int(j.at("bass"), "bass");
  std::optional<int> duration;
  if (j.contains("duration") && !j.at("duration").is_null())
    duration = get_int(j.at("duration"), "duration");
  return Chord::make(degree, *quality, exts, bass, duration);
}

nlohmann::json chord_to_json(const Chord& c) {
  nlohmann::json exts = nlohmann::json::array();
  c.extensions().for_each([&](Extension e) { exts.push_back(std::string(to_string(e))); });
  nlohmann::json j;
  j["degree"] = c.degree();
  j["quality"] = std::string(to_string(c.quality()));
  j["extensions"] = exts;
  j["bass"] = c.bass() ? nlohmann::json(*c.bass()) : nlohmann::json(nullptr);
  j["duration"] = c.duration() ? nlohmann::json(*c.duration()) : nlohmann::json(nullptr);
  return j;
}

Key key_from_json(const nlohmann::json& j) {
  const int tonic = get_int(require(j, "tonic"), "tonic");
  if (tonic < 0 || tonic > 11) throw ChordError("tonic must be in 0..11");
  const auto& m = require(j, "mode");
  const auto mode = m.is_string() ? mode_from_string(m.get<std::string>()) : std::nullopt;
  if (!mode) throw ChordError("unknown mode");
  return Key{tonic, *mode};
}

nlohmann::json key_to_json(const Key& k) {
  return {{"tonic", k.tonic}, {"mode", std::string(to_string(k.mode))}};
}

}  // namespace chordgen
