#pragma once
#include <cstdlib>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "../../../core/engine/common/InterfaceMessages.h"
namespace Interface {
inline auto Path() {
  auto dir = std::getenv("XDG_CONFIG_HOME");
  auto home = std::getenv("HOME");
  return (dir && *dir ? std::filesystem::path(dir) : std::filesystem::path(home ? home : "/") / ".config") / "projectkey/interface-language";
}
inline int Read() {
  int value;
  return std::ifstream(Path()) >> value && value >= 0 && value <= 4 ? value : 0;
}
inline int selection = Read();
inline auto Directory() {
  auto dir = Path().parent_path();
  std::error_code error;
  std::filesystem::create_directories(dir, error);
  return dir;
}
inline void Set(int value) {
  std::error_code error;
  // Publish a complete preference before other windows receive the directory notification.
  auto pending = Directory() / ("interface-language." + std::to_string(getpid()));
  std::ofstream out(pending);
  out << value;
  out.close();
  if (out) std::filesystem::rename(pending, Path(), error);
  if (out && !error) selection = value;
  else std::filesystem::remove(pending, error);
}
inline int Language() {
  if (selection) return selection - 1;
  for (auto key : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    auto env = std::getenv(key);
    if (!env || !*env) continue;
    std::string_view locale(env);
    if (locale.substr(0,2) == "ja") return 3;
    if (locale.substr(0,2) != "zh") return 2;
    return locale.find("CN") != locale.npos || locale.find("SG") != locale.npos || locale.find("Hans") != locale.npos;
  }
  return 2;
}
inline const char* Tr(const char* source) {
  return Translate(source, Language());
}
inline std::string Label(const std::string& source) {
  return FormatLabel(source, Language());
}
inline std::string Format(const char* source, std::string_view a, std::string_view b = {}) {
  std::string out = Tr(source);
  auto p = out.find("%s");
  if (p != std::string::npos) out.replace(p, 2, a);
  if (!b.empty()) {
    p = out.find("%s");
    if (p != std::string::npos) out.replace(p, 2, b);
  }
  return out;
}
}
