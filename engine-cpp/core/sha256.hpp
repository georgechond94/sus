// Minimal SHA-256 (FIPS 180-4), used for vocab and model hashes.
#pragma once

#include <string>
#include <string_view>

namespace chordgen {

// Lower-case hex digest of the bytes of `data`.
std::string sha256_hex(std::string_view data);

}  // namespace chordgen
