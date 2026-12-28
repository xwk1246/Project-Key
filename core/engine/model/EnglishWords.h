// The English words letters typed among Zhuyin are taken for (core/data/english-words.txt, SCOWL's en_US list),
// the same on every platform, whatever spelling dictionaries the system has.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "MemoryMappedFile.h"
#include "common/FileReads.h"

namespace ProjectKey {

class EnglishWords {
 public:
  EnglishWords() = default;
  EnglishWords(const EnglishWords&) = delete;  // fallbackWords_ point into fallbackText_
  EnglishWords& operator=(const EnglishWords&) = delete;

  // A lowercase word a line; lines starting with # are comments.
  bool load(const std::string& path);

  // Whether each word of `text`, words separated by spaces, is one, in any case (ok, OK).
  bool contains(std::string_view text) const;

  // Whether any loaded word starts with `prefix` (ASCII case-insensitive, single word).
  bool hasPrefix(std::string_view prefix) const;

  // Iterates every loaded word in sorted order (used once to index glide-typing templates).
  void forEachWord(const std::function<void(std::string_view)>& fn) const;

 private:
  bool containsMapped(std::string_view word) const;
  bool hasPrefixMapped(std::string_view prefix) const;
  bool readLineContaining(size_t offset, size_t lo, size_t hi, size_t& lineStart, size_t& nextLineStart,
                          std::string& line) const;

  McBopomofo::MemoryMappedFile file_;
  FileReads reads_;
  size_t dataStart_ = 0;
  size_t dataEnd_ = 0;
  bool mappedSorted_ = false;

  // Fallback only for unsorted input files (the bundled english-words.txt is sorted and uses 0 heap).
  std::string fallbackText_;
  std::vector<std::string_view> fallbackWords_;
};

}  // namespace ProjectKey
