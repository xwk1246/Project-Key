#pragma once

#include <fstream>
#include "common/LearningFile.h"
#include "common/Utf8.h"

namespace ProjectKey {

inline std::string ReadWholeFile(const std::string& path) {
  if (LearningFile::Enabled()) {
    std::string text;
    LearningFile::Read(path, text, true, LearningFile::Format::Phrases);
    return text;
  }
  std::ifstream in(Path(path), std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Whether the file's text has `line` (which ends in a newline) as one of its lines, the last one
// even without its newline, as a file saved by hand may end.
inline bool HasLine(const std::string& text, const std::string& line) {
  std::string lines = "\n" + text + (text.ends_with('\n') ? "" : "\n");
  return lines.find('\n' + line) != std::string::npos;
}

// Adds `line` at the end of the file, which is made, with its folder, when missing. A last line
// without its newline gets one first, or the two would run together.
inline bool AppendLine(const std::string& path, const std::string& line) {
  if (LearningFile::Enabled()) {
    std::string text;
    if (!LearningFile::Read(path, text, true, LearningFile::Format::Phrases)) return false;
    return LearningFile::UpdatePhrases(path, text, text + (!text.empty() && !text.ends_with('\n') ? "\n" : "") + line);
  }
  std::error_code error;
  std::filesystem::create_directories(Path(path).parent_path(), error);
  std::string text = ReadWholeFile(path);
  std::ofstream out(Path(path), std::ios::binary | std::ios::app);
  if (!text.empty() && !text.ends_with('\n')) out << '\n';
  out << line;
  out.close();
  return out.good();
}

// Never truncate a file edited since the append, or a suffix of another word.
inline bool RemoveLastLine(const std::string& path, const std::string& line) {
  const std::string text = ReadWholeFile(path);
  if (line.empty() || !text.ends_with(line)) return false;
  const auto start = text.size() - line.size();
  if (start && text[start - 1] != '\n') return false;
  if (LearningFile::Enabled()) {
    return LearningFile::UpdatePhrases(path, text, text.substr(0, start));
  }
  std::error_code error;
  std::filesystem::resize_file(Path(path), start, error);
  return !error;
}

}  // namespace ProjectKey
