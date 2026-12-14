// A temp folder of this test process's own, so parallel test runs (and CI shards) never share
// a file.
#pragma once

#include <chrono>
#include <filesystem>
#include <random>
#include <string>

namespace chordgen::test {

// Removed when the test program exits.
struct TempDir {
  std::filesystem::path path;
  TempDir() {
    std::random_device rd;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           ("chordgen_test_" + std::to_string(now) + "_" + std::to_string(rd()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

inline const std::filesystem::path& temp_dir() {
  static const TempDir dir;
  return dir.path;
}

}  // namespace chordgen::test
