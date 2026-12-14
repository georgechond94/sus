#include <filesystem>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "device/paths.hpp"
#include "tests/temp_dir.hpp"

using namespace chordgen::device;
namespace fs = std::filesystem;

namespace {
void touch(const fs::path& p) {
  fs::create_directories(p.parent_path());
  std::ofstream(p) << "{}";
}
}  // namespace

TEST_CASE("paths: bundled data wins, else the user folder; user files always there", "[paths]") {
  const auto root = chordgen::test::temp_dir() / "paths";
  fs::remove_all(root);
  const auto app_data = root / "AppData";
  const auto pack = root / "Downloads/sus";
  const auto user = app_data / "sus";
  CHECK(user_folder(app_data) == user);
  // The external's binary on each platform: inside the macOS bundle, or the bare .mxe64.
  for (const auto& module : {pack / "sus~.mxo/Contents/MacOS/sus~", pack / "sus~.mxe64"}) {
    INFO(module.string());
    CHECK(package_folder(module) == pack);
    fs::remove_all(root);
    CHECK(data_folder(app_data, module).empty());  // nothing installed anywhere
    touch(user / "markov.json");                   // a developer install
    CHECK(data_folder(app_data, module) == user);
    touch(pack / "sus-data/markov.json");  // a packaged device
    CHECK(data_folder(app_data, module) == pack / "sus-data");
    CHECK(data_folder(app_data, {}) == user);  // no module path known
    fs::remove(user / "markov.json");
    CHECK(data_folder({}, module) == pack / "sus-data");
  }
  // A folder that merely ends in MacOS is not a bundle.
  CHECK(package_folder(root / "MacOS/sus~.mxe64") == root / "MacOS");
  CHECK(user_folder({}).empty());
  fs::remove_all(root);
}

TEST_CASE("paths: the platform's app data and music folders", "[paths]") {
  const auto app = app_data_folder();
  const auto music = music_folder();
  REQUIRE_FALSE(app.empty());  // HOME or APPDATA is always set where tests run
  REQUIRE_FALSE(music.empty());
  CHECK(music.filename() == "sus");
  CHECK(music.parent_path().filename() == "Music");
#if defined(_WIN32)
  CHECK(app.is_absolute());
#else
  CHECK(app.filename() == "Application Support");
  CHECK(app.parent_path().filename() == "Library");
#endif
}

TEST_CASE("paths: ratings and favourites from the chordgen days are adopted once", "[paths]") {
  const auto home = chordgen::test::temp_dir() / "adopt_app_data";
  fs::remove_all(home);
  const auto old = home / "chordgen";
  const auto now = home / "sus";
  CHECK(adopt_old_user_files(home) == 0);  // nothing to adopt
  touch(old / "ratings.jsonl");
  touch(old / "favourites.jsonl");
  touch(old / "ratings-20261214-153530.jsonl");
  touch(old / "markov.json");  // data, not the user's
  touch(old / "model/weights.bin");
  CHECK(adopt_old_user_files(home) == 3);
  CHECK(fs::exists(now / "ratings.jsonl"));
  CHECK(fs::exists(now / "favourites.jsonl"));
  CHECK(fs::exists(now / "ratings-20261214-153530.jsonl"));
  CHECK_FALSE(fs::exists(now / "markov.json"));
  CHECK_FALSE(fs::exists(now / "model"));
  CHECK(fs::exists(old / "ratings.jsonl"));  // copied, not moved
  // Once sus has its own files, the old folder is left alone (a reset must not bring them back).
  touch(old / "ratings-20261215-000000.jsonl");
  fs::remove(now / "favourites.jsonl");  // ratings only
  CHECK(adopt_old_user_files(home) == 0);
  touch(now / "favourites.jsonl");
  fs::remove(now / "ratings.jsonl");  // favourites only
  CHECK(adopt_old_user_files(home) == 0);
  CHECK_FALSE(fs::exists(now / "ratings-20261215-000000.jsonl"));
  CHECK(adopt_old_user_files({}) == 0);
  fs::remove_all(home);
}
