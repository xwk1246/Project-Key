#include "model/EnglishWords.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>

#include "common/Utf8.h"

namespace ProjectKey {

namespace {

constexpr size_t kPageChunk = 4096;

std::string_view TrimCR(std::string_view line) {
  if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
  return line;
}

}  // namespace

bool EnglishWords::load(const std::string& path) {
  file_.close();
  reads_.close();
  dataStart_ = dataEnd_ = 0;
  mappedSorted_ = false;
  fallbackText_.clear();
  fallbackWords_.clear();

  if (file_.open(path.c_str()) && file_.data() && file_.length() > 0) {
    reads_.open(path.c_str(), file_.data());
    const char* base = file_.data();
    const size_t total = file_.length();
    size_t pos = 0;
    size_t released = 0;
    bool foundFirst = false;
    bool sorted = true;
    bool anyWord = false;
    std::string prev;
    size_t lastWordEnd = 0;

    while (pos < total) {
      if (pos - released >= (1u << 20)) {
        reads_.release(released, 1u << 20);
        released += (1u << 20);
      }
      const char* nl = static_cast<const char*>(std::memchr(base + pos, '\n', total - pos));
      size_t end = nl ? static_cast<size_t>(nl - base) : total;
      std::string_view line = TrimCR(std::string_view(base + pos, end - pos));
      size_t next = nl ? end + 1 : total;

      if (line.empty() || line[0] == '#') {
        if (foundFirst) {
          // Comments or blank lines interspersed in the word list: fall back to in-memory index.
          // Trailing blank lines at EOF are fine because we stop at lastWordEnd.
          size_t look = next;
          while (look < total && (base[look] == '\n' || base[look] == '\r')) look++;
          if (look < total) {
            sorted = false;
            break;
          }
          break;
        }
        pos = next;
        continue;
      }

      if (!foundFirst) {
        dataStart_ = pos;
        foundFirst = true;
      } else if (line < prev) {
        sorted = false;
        break;
      }
      prev.assign(line);
      anyWord = true;
      lastWordEnd = next;
      pos = next;
    }

    reads_.release(0, total);
    if (sorted && anyWord) {
      dataEnd_ = lastWordEnd;
      mappedSorted_ = true;
      return true;
    }
    file_.close();
    reads_.close();
  }

  std::ifstream file(Path(path), std::ios::binary);
  if (!file) return false;
  fallbackText_.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  for (size_t start = 0; start < fallbackText_.size();) {
    size_t end = std::min(fallbackText_.find('\n', start), fallbackText_.size());
    std::string_view line = TrimCR(std::string_view(fallbackText_.data() + start, end - start));
    if (!line.empty() && line[0] != '#') fallbackWords_.push_back(line);
    start = end + 1;
  }
  std::sort(fallbackWords_.begin(), fallbackWords_.end());
  return !fallbackWords_.empty();
}

bool EnglishWords::readLineContaining(size_t offset, size_t lo, size_t hi, size_t& lineStart, size_t& nextLineStart,
                                      std::string& line) const {
  const char* base = file_.data();
  const size_t total = file_.length();
  char buf[kPageChunk];

  auto readBlock = [&](size_t blockStart, size_t& blockLen) -> const char* {
    blockLen = std::min(kPageChunk, total - blockStart);
    return reads_.at(base + blockStart, blockLen, buf);
  };

  // Scan backward from offset to find the start of this line (after previous '\n', or lo).
  size_t cur = offset;
  lineStart = lo;
  while (cur > lo) {
    size_t blockStart = (cur - 1) & ~(kPageChunk - 1);
    size_t scanFrom = std::max(blockStart, lo);
    size_t blockLen = 0;
    const char* data = readBlock(blockStart, blockLen);
    bool found = false;
    for (size_t i = cur; i > scanFrom; --i) {
      if (data[i - 1 - blockStart] == '\n') {
        lineStart = i;
        found = true;
        break;
      }
    }
    if (found) break;
    cur = scanFrom;
  }

  // Scan forward from lineStart to collect the line up to '\n' or hi.
  line.clear();
  cur = lineStart;
  while (cur < hi) {
    size_t blockStart = cur & ~(kPageChunk - 1);
    size_t blockLen = 0;
    const char* data = readBlock(blockStart, blockLen);
    size_t inBlock = cur - blockStart;
    size_t avail = std::min(blockLen - inBlock, hi - cur);
    const char* nl = static_cast<const char*>(std::memchr(data + inBlock, '\n', avail));
    if (nl) {
      size_t take = static_cast<size_t>(nl - (data + inBlock));
      line.append(data + inBlock, take);
      nextLineStart = cur + take + 1;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      return true;
    }
    line.append(data + inBlock, avail);
    cur += avail;
  }
  nextLineStart = hi;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  return true;
}

bool EnglishWords::containsMapped(std::string_view word) const {
  size_t lo = dataStart_;
  size_t hi = dataEnd_;
  std::string line;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    size_t lineStart = lo, nextLineStart = hi;
    readLineContaining(mid, lo, hi, lineStart, nextLineStart, line);
    int cmp = line.compare(word);
    if (cmp == 0) return true;
    if (cmp < 0) {
      lo = nextLineStart;
    } else {
      hi = lineStart;
    }
  }
  return false;
}

bool EnglishWords::hasPrefixMapped(std::string_view prefix) const {
  if (prefix.empty()) return false;
  size_t lo = dataStart_;
  size_t hi = dataEnd_;
  std::string line;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    size_t lineStart = lo, nextLineStart = hi;
    readLineContaining(mid, lo, hi, lineStart, nextLineStart, line);
    if (line.compare(prefix) < 0) {
      lo = nextLineStart;
    } else {
      hi = lineStart;
    }
  }
  if (lo >= dataEnd_) return false;
  size_t lineStart = lo, nextLineStart = dataEnd_;
  readLineContaining(lo, dataStart_, dataEnd_, lineStart, nextLineStart, line);
  return line.starts_with(prefix);
}

bool EnglishWords::contains(std::string_view text) const {
  bool any = false;
  std::string word;
  for (size_t start = 0; start <= text.size();) {
    size_t end = std::min(text.find(' ', start), text.size());
    if (end > start) {
      word.assign(text.substr(start, end - start));
      for (char& c : word) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      bool found = mappedSorted_
                       ? containsMapped(word)
                       : std::binary_search(fallbackWords_.begin(), fallbackWords_.end(), std::string_view(word));
      if (!found) return false;
      any = true;
    }
    start = end + 1;
  }
  return any;
}

bool EnglishWords::hasPrefix(std::string_view prefix) const {
  if (prefix.empty() || prefix.find(' ') != std::string_view::npos) return false;
  std::string lower(prefix);
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (mappedSorted_) return hasPrefixMapped(lower);
  auto it = std::lower_bound(fallbackWords_.begin(), fallbackWords_.end(), std::string_view(lower));
  return it != fallbackWords_.end() && it->starts_with(lower);
}

void EnglishWords::forEachWord(const std::function<void(std::string_view)>& fn) const {
  if (!fn) return;
  if (!mappedSorted_) {
    for (std::string_view w : fallbackWords_) fn(w);
    return;
  }
  size_t pos = dataStart_;
  std::string line;
  while (pos < dataEnd_) {
    size_t lineStart = pos, nextLineStart = dataEnd_;
    readLineContaining(pos, dataStart_, dataEnd_, lineStart, nextLineStart, line);
    if (!line.empty() && line[0] != '#') fn(line);
    pos = nextLineStart;
  }
}

}  // namespace ProjectKey
