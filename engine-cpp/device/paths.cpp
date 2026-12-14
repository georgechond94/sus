#include "device/paths.hpp"

namespace chordgen::device {

std::filesystem::path user_folder(const std::filesystem::path& home) {
  return home.empty() ? std::filesystem::path() : home / "Library/Application Support/sus";
}

std::filesystem::path data_folder(const std::filesystem::path& home,
                                  const std::filesystem::path& module) {
  std::error_code ec;
  if (!module.empty()) {
    // .../sus~.mxo/Contents/MacOS/sus~ -> the folder holding sus~.mxo
    const auto beside = module.parent_path().parent_path().parent_path().parent_path();
    const auto bundled = beside / "sus-data";
    if (std::filesystem::exists(bundled / "markov.json", ec)) return bundled;
  }
  const auto user = user_folder(home);
  if (!user.empty() && std::filesystem::exists(user / "markov.json", ec)) return user;
  return {};
}

int adopt_old_user_files(const std::filesystem::path& home) {
  if (home.empty()) return 0;
  std::error_code ec;
  const auto old = home / "Library/Application Support/chordgen";
  const auto now = user_folder(home);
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
