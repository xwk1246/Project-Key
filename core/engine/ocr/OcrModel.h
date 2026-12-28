// Optional downloadable on-device OCR model discovery (header-only, mirrors model/Models.h).
// Keeps the release folder name, prefix, and required files in one single source of truth for
// all settings windows and OCR helpers.
#pragma once

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace ProjectKey::OcrModel {

inline constexpr char kFolder[] = "ocr";
inline constexpr char kReleasePrefix[] = "ocr-";
inline constexpr char kRunnerName[] = "ocr-model";
inline constexpr char kWinRunnerName[] = "ocr-model.exe";
#ifdef _WIN32
inline constexpr const char* kPlatformRunnerName = kWinRunnerName;
#else
inline constexpr const char* kPlatformRunnerName = kRunnerName;
#endif
inline constexpr std::array<const char*, 4> kRequiredFiles = {
    "det.onnx",
    "rec.onnx",
    "keys.txt",
    kPlatformRunnerName,
};

inline std::string VersionIn(const std::filesystem::path& dir) {
  std::ifstream file(dir / "models-version.txt");
  std::string version;
  file >> version;
  return version;
}

inline bool HasRequiredFiles(const std::filesystem::path& dir) {
  std::error_code error;
  for (const char* name : kRequiredFiles) {
    if (!std::filesystem::is_regular_file(dir / name, error)) return false;
  }
  return true;
}

// Returns the newest complete OCR model release under <userData>/ocr, or empty when none exists.
inline std::filesystem::path FindInstalled(const std::filesystem::path& userDataDir) {
  if (userDataDir.empty()) return {};
  std::filesystem::path base = userDataDir / kFolder;
  std::filesystem::path newest;
  std::string newestVersion;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(base, error)) {
    std::string version = VersionIn(entry.path());
    if (!version.empty() && version == entry.path().filename().string() && version > newestVersion &&
        HasRequiredFiles(entry.path())) {
      newest = entry.path();
      newestVersion = version;
    }
  }
  return newest;
}

inline bool IsInstalled(const std::filesystem::path& userDataDir) {
  return !FindInstalled(userDataDir).empty();
}

}  // namespace ProjectKey::OcrModel
