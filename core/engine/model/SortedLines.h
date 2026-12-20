#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ParselessPhraseDB.h"
#include "common/FileReads.h"

namespace ProjectKey {

// Lines sorted by their bytes, in a mapped file, looked up as ParselessPhraseDB does but read a block at a time
// through FileReads: a binary search through the mapping put megabytes of the file in the process, since a page
// fault maps the 2 MB of file around it. Keys end at or before a line's first tab.
class SortedLines {
 public:
  // [begin, end) of the file `reads` reads, mapped at `mapping`; the mapping is walked once, then given back.
  void open(const FileReads& reads, const char* mapping, const char* begin, const char* end) {
    reads_ = &reads;
    starts_.clear();
    keyEnds_.clear();
    keys_.clear();
    begin_ = begin;
    end_ = end;
    for (const char* at = begin; at < end;) {
      starts_.push_back(at - begin);
      const char* line = std::find(at, end, '\n');
      const char* key = std::find(at, line, '\t');
      keys_.append(at, key == line ? line : key + 1);
      keyEnds_.push_back(keys_.size());
      // Every block ends at the end of the line past kBlockBytes, so it holds whole lines.
      const char* next = at + kBlockBytes < end ? std::find(at + kBlockBytes, end, '\n') : end;
      at = next < end ? next + 1 : end;
      if (starts_.size() % 256 == 0) reads.release(0, at - mapping);  // not the whole file in memory at once
    }
    keys_.shrink_to_fit();
    reads.release(0, end - mapping);
  }

  // The lines that start with `key`.
  std::vector<std::string> findRows(std::string_view key) const {
    std::vector<std::string> rows;
    std::string lines = blocksWith(key);
    if (lines.empty()) return rows;
    McBopomofo::ParselessPhraseDB db(lines.data(), lines.size());
    for (auto row : db.findRows(key)) rows.emplace_back(row);
    return rows;
  }

  bool hasPrefix(std::string_view key) const {
    std::string lines = blocksWith(key);
    if (lines.empty()) return false;
    McBopomofo::ParselessPhraseDB db(lines.data(), lines.size());
    return db.findFirstMatchingLine(key) != nullptr;
  }

 private:
  static constexpr size_t kBlockBytes = 2048;

  std::string_view key(size_t block) const {
    size_t from = block ? keyEnds_[block - 1] : 0;
    return std::string_view(keys_).substr(from, keyEnds_[block] - from);
  }

  // The blocks the lines starting with `key` can be in: from the last one whose first line is below it, through
  // those whose first line starts with it.
  std::string blocksWith(std::string_view key) const {
    std::string lines;
    if (starts_.empty()) return lines;
    size_t low = 0, high = starts_.size();
    while (low < high) {
      size_t middle = low + (high - low) / 2;
      if (this->key(middle) < key) low = middle + 1;
      else high = middle;
    }
    for (size_t block = low ? low - 1 : 0; block < starts_.size(); ++block) {
      if (block >= low && this->key(block).substr(0, key.size()) > key) break;
      size_t from = starts_[block], to = block + 1 < starts_.size() ? starts_[block + 1] : end_ - begin_;
      size_t at = lines.size();
      lines.resize(at + (to - from));
      const char* read = reads_->at(begin_ + from, to - from, lines.data() + at);
      if (read != lines.data() + at) std::copy(read, read + (to - from), lines.data() + at);
    }
    return lines;
  }

  const FileReads* reads_ = nullptr;
  const char *begin_ = nullptr, *end_ = nullptr;
  std::vector<size_t> starts_;   // where each block starts, from begin_
  std::vector<size_t> keyEnds_;  // where each block's first key ends in keys_
  std::string keys_;             // each block's first line, through its first tab
};

}  // namespace ProjectKey
