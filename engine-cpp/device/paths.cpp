#include "device/paths.hpp"

#include <cstdlib>
#include <string>

namespace chordgen::device {

namespace {

// An environment variable as a path, read as UTF-16 on Windows so non-ASCII user names work.
std::filesystem::path env_path(const char* name) {
#if defined(_WIN32)
  const std::wstring wide(name, name + std::char_traits<char>::length(name));
  wchar_t* value = nullptr;
  std::size_t len = 0;
  if (_wdupenv_s(&value, &len, wide.c_str()) != 0 || value == nullptr) return {};
  std::filesystem::path out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(name);
  return value && *value ? std::filesystem::path(value) : std::filesystem::path();
#endif
}

}  // namespace

std::filesystem::path app_data_folder() {
#if defined(_WIN32)
  return env_path("APPDATA");
#else
  const auto home = env_path("HOME");
  return home.empty() ? home : home / "Library" / "Application Support";
#endif
}

std::filesystem::path music_folder() {
#if defined(_WIN32)
  const auto home = env_path("USERPROFILE");
#else
  const auto home = env_path("HOME");
#endif
  return home.empty() ? home : home / "Music" / "sus";
}

std::filesystem::path user_folder(const std::filesystem::path& app_data) {
  return app_data.empty() ? std::filesystem::path() : app_data / "sus";
}

std::filesystem::path package_folder(const std::filesystem::path& module) {
  const auto dir = module.parent_path();
  // .../sus~.mxo/Contents/MacOS/sus~ -> the folder holding sus~.mxo
  if (dir.filename() == "MacOS" && dir.parent_path().filename() == "Contents")
    return dir.parent_path().parent_path().parent_path();
  return dir;  // .../sus~.mxe64 -> its folder
}

std::filesystem::path data_folder(const std::filesystem::path& app_data,
                                  const std::filesystem::path& module) {
  std::error_code ec;
  if (!module.empty()) {
    const auto bundled = package_folder(module) / "sus-data";
    if (std::filesystem::exists(bundled / "markov.json", ec)) return bundled;
  }
  const auto user = user_folder(app_data);
  if (!user.empty() && std::filesystem::exists(user / "markov.json", ec)) return user;
  return {};
}

int adopt_old_user_files(const std::filesystem::path& app_data) {
  if (app_data.empty()) return 0;
  std::error_code ec;
  const auto old = app_data / "chordgen";
  const auto now = user_folder(app_data);
  if (std::filesystem::exists(now / "ratings.jsonl", ec) ||
      std::filesystem::exists(now / "favourites.jsonl", ec) ||
      !std::filesystem::is_directory(old, ec))
    return 0;
  int copied = 0;
  for (const auto& entry : std::filesystem::directory_iterator(old, ec)) {
    const auto name = entry.path().filename().string();
    const bool mine = name == "ratings.jsonl" || name == "favourites.jsonl" ||
                      (name.rfind("ratings-", 0) == 0 && entry.path().extension() == ".jsonl");
    if (!mine || !entry.is_regular_file(ec)) continue;
    std::filesystem::create_directories(now, ec);
    if (std::filesystem::copy_file(entry.path(), now / name,
                                   std::filesystem::copy_options::skip_existing, ec))
      ++copied;
  }
  return copied;
}

}  // namespace chordgen::device
