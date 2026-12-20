#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "MemoryMappedFile.h"
#include "common/FileReads.h"
#include "model/SortedLines.h"
#include "ParselessPhraseDB.h"
#include "common/Utf8.h"

namespace ProjectKey {

// Read-only Mozc metadata. The file contains a square byte-cost matrix
// followed by sorted (64-bit fingerprint, packed POS and category) records.
// The records are read a group at a time (as Bigram's): a binary search through the mapping put
// nearly all of their 17 MB in the process, since a page fault maps the 2 MB of file around it.
class JapaneseContext {
 public:
  struct Entry {
    uint32_t left = 0, right = 0, names = 0;
    bool known = false;
    int lexical = 0;
  };

  bool loaded() const { return size_ != 0; }

  void load(const std::string& path) {
    postal_.close();
    postal_.open(Utf8(Path(path).parent_path() / "japanese-postal.txt").c_str());
    reads_.close();
    file_.close();
    groups_.clear();
    size_ = 0;
    if (!file_.open(path.c_str()) || file_.length() < 12) return;
    auto magic = std::string_view(file_.data(), 4);
    if (magic != "JPC1" && magic != "JPC2") return;
    stride_ = magic == "JPC1" ? 12 : 14;
    uint64_t size = Read(file_.data() + 4, 4);
    count_ = Read(file_.data() + 8, 4);
    uint64_t offset = 12 + size * size + stride_ * count_;
    if (size > 4096 || offset > file_.length()) return;
    size_ = size;  // record() needs it
    reads_.open(path.c_str(), file_.data());
    groupSize_ = kGroupBytes / stride_;
    groups_.reserve((count_ + groupSize_ - 1) / groupSize_);
    char key[8];
    for (size_t i = 0; i < count_; i += groupSize_) groups_.push_back(Read(reads_.at(record(i), 8, key), 8));
    longWords_.open(reads_, file_.data(), file_.data() + offset, file_.data() + file_.length());
    releasePages();
  }

  // Gives back the pages lookups read through the mapping (the cost matrix), as a composition ends.
  void releasePages() const { reads_.release(0, file_.length()); }

  bool hasLongPrefix(const std::string& kana) const {
    return loaded() && longWords_.hasPrefix(kana);
  }

  std::vector<std::string> longWords(std::string reading) const {
    std::vector<std::string> result;
    if (!loaded() || reading.size() < 9) return result;
    std::erase(reading, '-');
    reading += '\t';
    for (const auto& row : longWords_.findRows(reading)) result.emplace_back(row.substr(reading.size()));
    return result;
  }

  std::vector<std::string> addresses(const std::string& digits) const {
    std::vector<std::string> results;
    if (digits.size() != 7 || !postal_.data()) return results;
    McBopomofo::ParselessPhraseDB rows(postal_.data(), postal_.length());
    for (auto row : rows.findRows(digits + " ")) results.emplace_back(row.substr(8));
    return results;
  }

  bool hasLexicalCosts() const { return loaded() && stride_ == 14; }

  Entry lookup(std::string_view reading, std::string_view word) const {
    Entry first;
    visit(reading, word, [&](Entry e) { if (!first.known) first = e; });
    return first;
  }

  template<class Visitor>
  void visit(std::string_view reading, std::string_view word, Visitor visitor) const {
    if (!size_) return;
    uint64_t hash = 14695981039346656037ULL;
    for (auto part : {reading, std::string_view(" "), word}) {
      for (unsigned char c : part) hash = (hash ^ c) * 1099511628211ULL;
    }
    // From the last group that starts below the hash: its records equal to it may begin in that one.
    size_t group = std::lower_bound(groups_.begin(), groups_.end(), hash) - groups_.begin();
    for (group = group ? group - 1 : 0; group < groups_.size(); ++group) {
      size_t first = group * groupSize_, count = std::min(groupSize_, count_ - first);
      char buffer[kGroupBytes];
      // count * stride_ fits the buffer (groupSize_); the min shows it to GCC 11's fortified pread.
      const char* records = reads_.at(record(first), std::min(count * stride_, sizeof buffer), buffer);
      size_t lo = 0, hi = count;
      while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (Read(records + stride_ * mid, 8) < hash) lo = mid + 1;
        else hi = mid;
      }
      for (; lo < count; ++lo) {
        const char* at = records + lo * stride_;
        if (Read(at, 8) != hash) return;
        uint32_t data = static_cast<uint32_t>(Read(at + 8, 4));
        Entry entry{data & 4095, (data >> 12) & 4095, data >> 24, true};
        if (entry.left >= size_ || entry.right >= size_) continue;
        if (hasLexicalCosts()) entry.lexical = static_cast<int16_t>(Read(at + 12, 2));
        visitor(entry);
      }
    }
  }

  int edge(uint32_t right, uint32_t left) const {
    return cost({0, right, 0, true}, {left, 0, 0, true}) * 64 - 4096;
  }

  // Mozc dictionary_oss/id.def: noun prefixes and verbal nouns (サ変).
  // Single-character prefixes are undercounted in segmented corpus text.
  double transition(uint32_t right, uint32_t left) const {
    auto connection = cost({0, right, 0, true}, {left, 0, 0, true});
    double bonus = right >= 2600 && right <= 2637 && left >= 1841 && left <= 1849 ? 1.25 : 0.0;
    return bonus + std::clamp((128.0 - connection) / 200.0, -0.25, 0.25);
  }

  int cost(Entry previous, Entry next) const {
    if (!previous.known || !next.known || previous.right >= size_ || next.left >= size_) return 0;
    return static_cast<unsigned char>(file_.data()[12 + previous.right * size_ + next.left]);
  }

 private:
  // Each lookup copies its group out: 4 KB groups made the blind set 7% slower than the mapping, 512 bytes did not.
  static constexpr size_t kGroupBytes = 512;
  static uint64_t Read(const char* at, unsigned length) {
    uint64_t n = 0;
    while (length) n = (n << 8) | static_cast<unsigned char>(at[--length]);
    return n;
  }
  const char* record(size_t index) const { return file_.data() + 12 + size_ * size_ + index * stride_; }
  McBopomofo::MemoryMappedFile file_, postal_;
  FileReads reads_;
  SortedLines longWords_;
  std::vector<uint64_t> groups_;  // the hash each group of groupSize_ records starts with
  size_t size_ = 0, count_ = 0, stride_ = 0, groupSize_ = 0;
};

}  // namespace ProjectKey
