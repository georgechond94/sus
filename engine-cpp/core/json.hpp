// JSON (de)serialisation of the core types, matching schemas/chord.schema.json.
// Off the audio thread only.
#pragma once

#include <nlohmann/json.hpp>

#include "core/chord.hpp"

namespace chordgen {

// Strict: throws ChordError on a wrong type, unknown name or duplicate extension.
Chord chord_from_json(const nlohmann::json& j);
nlohmann::json chord_to_json(const Chord& c);

Key key_from_json(const nlohmann::json& j);
nlohmann::json key_to_json(const Key& k);

}  // namespace chordgen
