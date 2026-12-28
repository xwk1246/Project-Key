// Which dictionary and context models (tools/bigram-trainer) to use: the ones installed with the
// input method, or a newer release the settings window downloaded. Header-only so the Linux
// settings windows, which do not link the engine, show the version the engine uses.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace ProjectKey {

// GitHub release tag prefix for downloadable dictionary and context models (tools/bigram-trainer/fetch-models.sh).
// Bumped from "models-" to "modelsv2-" (not starting with "models-") for the PKSM0003 (Group-32 INT4) sentence
// model format so older installed releases (including v0.4.0-v0.13.0 without date validation) never match it.
inline constexpr const char* kModelsReleasePrefix = "modelsv2-";

inline bool IsModelsReleaseDate(std::string_view date) {
  if (date.size() != 10) return false;
  for (size_t i = 0; i < date.size(); ++i) {
    const bool hyphen = (i == 4 || i == 7);
    if (hyphen ? date[i] != '-' : (date[i] < '0' || date[i] > '9')) return false;
  }
  return true;
}

// The date the models in dir were released or trained (models-version.txt, from
// fetch-models.sh or train.sh), or empty when dir has none.
inline std::string ModelsVersion(const std::filesystem::path& dir) {
  std::ifstream file(dir / "models-version.txt");
  std::string version;
  file >> version;
  return version;
}

// The newest complete YYYY-MM-DD release under downloaded, or empty when there is none.
inline std::filesystem::path NewestDownload(const std::filesystem::path& downloaded) {
  std::filesystem::path newest;
  std::string newestVersion;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(downloaded, error)) {
    std::string version = ModelsVersion(entry.path());
    if (IsModelsReleaseDate(version) && version == entry.path().filename().string() && version > newestVersion) {
      newest = entry.path();
      newestVersion = version;
    }
  }
  return newest;
}

// The folder to load data.txt, bigram.bin and chars.bin from: the newest release under downloaded
// when it is newer than bundled's, else bundled. The settings windows download a release into
// downloaded/<date>.partial, write models-version.txt last and rename the folder to <date>, so a
// folder named by its own version is complete.
inline std::filesystem::path ModelsDirectory(const std::filesystem::path& bundled, const std::filesystem::path& downloaded) {
  std::filesystem::path newest = NewestDownload(downloaded);
  return !newest.empty() && ModelsVersion(newest) > ModelsVersion(bundled) ? newest : bundled;
}

}  // namespace ProjectKey
