// Where the device finds its data and keeps the user's own files (M9 packaging, ADR 0030).
#pragma once

#include <filesystem>

namespace chordgen::device {

// The user's own files (ratings, favourites): always ~/Library/Application Support/sus,
// so they survive upgrades and re-downloads of the device.
std::filesystem::path user_folder(const std::filesystem::path& home);

// The model and tables. A packaged device ships them next to its external, in
// "sus-data" beside sus~.mxo: that copy wins, as the data made for this build.
// Otherwise (a developer install, `make device-install`) the user folder holds them. Empty
// when neither has markov.json.
// `module` is the external's binary: .../sus~.mxo/Contents/MacOS/sus~.
std::filesystem::path data_folder(const std::filesystem::path& home,
                                  const std::filesystem::path& module);

// The device was called chordgen before it was named sus (ADR 0031). The first time sus finds
// no ratings or favourites of its own, it copies them (and archived ratings) from the old
// folder; the originals stay. Returns the number of files copied. Never throws.
int adopt_old_user_files(const std::filesystem::path& home);

}  // namespace chordgen::device
