// Where the device finds its data and keeps the user's own files (ADR 0030, 0033).
#pragma once

#include <filesystem>

namespace chordgen::device {

// The platform's folder for application data: ~/Library/Application Support on macOS,
// %APPDATA% on Windows. Empty when the environment doesn't say.
std::filesystem::path app_data_folder();

// Where exported .mid files go: ~/Music/sus, or %USERPROFILE%\Music\sus. Empty when unknown.
std::filesystem::path music_folder();

// The user's own files (ratings, favourites): always <app data>/sus, so they survive upgrades
// and re-downloads of the device.
std::filesystem::path user_folder(const std::filesystem::path& app_data);

// The folder a packaged device was unpacked into, from the external's binary:
// .../sus~.mxo/Contents/MacOS/sus~ (a macOS bundle) or .../sus~.mxe64 (Windows).
std::filesystem::path package_folder(const std::filesystem::path& module);

// The model and tables. A packaged device ships them in "sus-data" beside its external: that
// copy wins, as the data made for this build. Otherwise (a developer install,
// `make device-install`) the user folder holds them. Empty when neither has markov.json.
std::filesystem::path data_folder(const std::filesystem::path& app_data,
                                  const std::filesystem::path& module);

// The device was called chordgen before it was named sus (ADR 0031). The first time sus finds
// no ratings or favourites of its own, it copies them (and archived ratings) from the old
// folder; the originals stay. Returns the number of files copied. Never throws.
int adopt_old_user_files(const std::filesystem::path& app_data);

}  // namespace chordgen::device
