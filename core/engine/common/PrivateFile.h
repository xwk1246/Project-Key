#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "common/Utf8.h"

namespace ProjectKey {

// Creates a missing folder for its owner alone. Never changes an existing one's permissions: it may be shared.
inline bool CreatePrivateFolder(const std::filesystem::path& folder) {
  std::error_code error;
  if (!folder.empty() && std::filesystem::create_directories(folder, error)) {
#ifndef _WIN32
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, error);
#endif
  }
  return !error;
}

// Stage on the destination filesystem. Never expose learned text before restricting access.
template <class Write>
bool SavePrivateFile(const std::string& path, Write write) {
  namespace fs = std::filesystem;
  if (path.empty()) return false;
  const auto target = Path(path);
  if (!CreatePrivateFolder(target.parent_path())) return false;
  std::error_code error;
  std::random_device rd;
  fs::path stage;
  bool created = false;
  for (int attempt = 0; attempt < 8; attempt++) {
    uint64_t token = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    stage = target;
    stage += ".tmp-" + std::to_string(token);
#ifndef _WIN32
    if (::mkdir(stage.c_str(), 0700) == 0) {
      created = true;
      break;
    }
#else
    error.clear();
    if (fs::create_directory(stage, error) && !error) {
      created = true;
      break;
    }
#endif
  }
  if (!created) return false;
  const auto file = stage / "data";
  error.clear();
#ifndef _WIN32
  int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    error = std::make_error_code(std::errc::io_error);
  } else {
    ::close(fd);
  }
#endif
  if (!error) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (out) write(out);
    out.close();  // disk full may only surface when the final buffer is flushed
    if (!out) error = std::make_error_code(std::errc::io_error);
  }
  if (!error) fs::rename(file, target, error);
  std::error_code ignored;
  fs::remove(file, ignored);
  fs::remove(stage, ignored);
  return !error;
}

}  // namespace ProjectKey
