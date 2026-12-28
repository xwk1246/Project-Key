// PKLX0001, produced by tools/compile-lexicon.py. All offsets are section
// relative, all integers little endian. Records are not necessarily aligned.
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "MemoryMappedFile.h"
#include "common/FileReads.h"

namespace ProjectKey {

class FlatLexicon {
 public:
  struct Range {
    uint32_t first, end;
  };
  struct Entry {
    uint32_t word;
    std::string_view value;
    double score;
  };

  bool loaded() const { return file_.data() != nullptr; }
  void release() const { pages_.release(0, file_.length()); }

  void load(const std::string& path, std::string_view source, const FileReads& sourcePages) {
    pages_.close();
    file_.close();
    if (std::endian::native != std::endian::little || source.empty() || !file_.open(path.c_str())) return;
    pages_.open(path.c_str(), file_.data());
    if (!parse(source, sourcePages)) {
      pages_.close();
      file_.close();
    } else {
      release();
    }
  }

  Range find(std::string_view reading) const {
    if (!loaded()) return {};
    std::vector<uint16_t> key;
    if (!encode(reading, key, false)) return {};
    const size_t group = lowerBound(key);
    if (group == groupCount() || compare(group, key) != 0) return {};
    Range range{read<uint32_t>(groups_, group * 8 + 4), read<uint32_t>(groups_, group * 8 + 12)};
    if (range.first > range.end || range.end > entries_.size() / 6) return {};
    return range;
  }

  // All complete syllables before the final partial syllable match exactly.
  // Bound the last one by its range of symbol IDs, skipping other lengths
  // before materializing any spelling.
  void readings(std::string_view prefix, size_t length, std::vector<std::string>& out) const {
    if (!loaded() || !length) return;
    std::vector<uint16_t> key;
    if (!encode(prefix, key, true)) return;
    const size_t first = lowerBound(key);
    const size_t last = prefix.rfind('-');
    std::string upper(prefix.substr(last == std::string_view::npos ? 0 : last + 1));
    upper.push_back(static_cast<char>(0xff));
    key.back() = symbolLowerBound(upper);
    const size_t end = lowerBound(key);
    for (size_t group = first; group < end; ++group) {
      const auto ids = groupKey(group);
      if (ids.size() / 2 != length) continue;
      std::string reading;
      if (!decodeReading(group, reading)) return;
      out.push_back(std::move(reading));
    }
  }

  bool decodeReading(size_t group, std::string& reading) const {
    if (!loaded() || group >= groupCount()) return false;
    const auto ids = groupKey(group);
    reading.clear();
    for (size_t i = 0; i < ids.size() / 2; ++i) {
      const auto id = read<uint16_t>(ids, i * 2);
      if (id >= symbols_) return false;
      if (i) reading += '-';
      reading += stringAt(symbolsTable_, symbols_, id);
    }
    return !reading.empty();
  }

  std::string_view word(uint32_t id) const {
    if (!loaded() || id >= words_) return {};
    return stringAt(wordsTable_, words_, id);
  }

  template <class Visit>
  void scan(Visit visit) const {
    if (!loaded()) return;
    std::string reading;
    for (size_t group = 0; group < groupCount(); ++group) {
      if (!decodeReading(group, reading) || reading.front() == '_') continue;
      const auto begin = read<uint32_t>(groups_, group * 8 + 4);
      const auto end = read<uint32_t>(groups_, group * 8 + 12);
      if (end > entries_.size() / 6) return;
      for (auto i = begin; i < end; ++i) {
        const Entry item = entry(i);
        if (!item.value.empty()) visit(reading, item.value, item.score, static_cast<uint32_t>(group), item.word);
      }
    }
  }

  Entry entry(uint32_t index) const {
    const size_t pos = size_t{index} * 6;
    if (pos + 6 > entries_.size()) return {};
    const auto word = read<uint32_t>(entries_, pos);
    const size_t score = read<uint16_t>(entries_, pos + 4);
    if (word >= words_ || score >= scores_.size() / 8) return {};
    const auto value = read<double>(scores_, score * 8);
    return {word, stringAt(wordsTable_, words_, word), value};
  }

 private:
  uint16_t symbolLowerBound(std::string_view text) const {
    uint32_t lo = 0, hi = symbols_;
    while (lo < hi) {
      const auto mid = lo + (hi - lo) / 2;
      if (stringAt(symbolsTable_, symbols_, mid) < text) lo = mid + 1;
      else hi = mid;
    }
    return static_cast<uint16_t>(lo);
  }

  bool encode(std::string_view reading, std::vector<uint16_t>& key, bool partial) const {
    for (;;) {
      const size_t sep = reading.find('-');
      const auto syllable = reading.substr(0, sep);
      const auto id = symbolLowerBound(syllable);
      if (id == symbols_) return false;
      if ((!partial || sep != std::string_view::npos) && stringAt(symbolsTable_, symbols_, id) != syllable) return false;
      key.push_back(id);
      if (sep == std::string_view::npos) return true;
      reading.remove_prefix(sep + 1);
    }
  }

  size_t groupCount() const { return groups_.size() / 8 - 1; }
  std::string_view groupKey(size_t group) const {
    const uint32_t from = read<uint32_t>(groups_, group * 8);
    const uint32_t to = read<uint32_t>(groups_, group * 8 + 8);
    if (from > to || to > keys_.size()) return {};
    return keys_.substr(from, to - from);
  }
  int compare(size_t group, const std::vector<uint16_t>& key) const {
    const auto ids = groupKey(group);
    const size_t count = ids.size() / 2;
    for (size_t i = 0; i < std::min(count, key.size()); ++i) {
      const int delta = static_cast<int>(read<uint16_t>(ids, 2 * i)) - key[i];
      if (delta) return delta;
    }
    return (count > key.size()) - (count < key.size());
  }
  size_t lowerBound(const std::vector<uint16_t>& key) const {
    size_t lo = 0, hi = groupCount();
    while (lo < hi) {
      const auto mid = lo + (hi - lo) / 2;
      if (compare(mid, key) < 0) lo = mid + 1;
      else hi = mid;
    }
    return lo;
  }

  // Borrow a bounded cache page for sparse reads. Consume the returned
  // spelling before the next lookup, including a lookup in another file.
  const char* view(const char* p, size_t size) const {
    const size_t offset = static_cast<size_t>(p - file_.data());
    const size_t inPage = offset % 4096;
    if (size > 4096 - inPage) return pages_.view(p, size);
    const size_t length = std::min<size_t>(4096, file_.length() - (offset - inPage));
    return pages_.view(p - inPage, length) + inPage;
  }
  template <class T>
  T read(std::string_view bytes, size_t pos) const {
    if (pos > bytes.size() || sizeof(T) > bytes.size() - pos) return T{};
    T value;
    std::memcpy(&value, view(bytes.data() + pos, sizeof value), sizeof value);
    return value;
  }
  std::string_view stringAt(std::string_view table, uint32_t count, uint32_t id) const {
    const auto begin = read<uint32_t>(table, size_t{id} * 4);
    const auto end = read<uint32_t>(table, size_t{id} * 4 + 4);
    const auto pool = table.substr((size_t{count} + 1) * 4);
    if (begin > end || end > pool.size()) return {};
    if (begin == end) return {};
    return {view(pool.data() + begin, end - begin), end - begin};
  }

  // Adler-32 binds the optional index to the exact source and detects damaged
  // builds. Release checked pages incrementally to bound startup residency.
  static uint32_t checksum(std::string_view data, const FileReads& pages, size_t offset) {
    uint32_t a = 1, b = 0;
    size_t released = 0;
    while (!data.empty()) {
      const size_t n = std::min<size_t>(5552, data.size());
      for (unsigned char c : data.substr(0, n)) {
        a += c;
        b += a;
      }
      a %= 65521;
      b %= 65521;
      data.remove_prefix(n);
      offset += n;
      constexpr size_t chunk = 1 << 20;
      if (offset - released >= chunk) {
        pages.release(released, chunk);
        released += chunk;
      }
    }
    return (b << 16) | a;
  }

  bool parse(std::string_view source, const FileReads& sourcePages) {
    std::string_view data(file_.data(), file_.length());
    if (data.size() < 52 || !data.starts_with("PKLX0001") ||
        read<uint32_t>(data, 8) != source.size() ||
        read<uint32_t>(data, 12) != checksum(source, sourcePages, 0) ||
        read<uint32_t>(data, 16) != checksum(data.substr(20), pages_, 20)) return false;
    symbols_ = read<uint32_t>(data, 20);
    words_ = read<uint32_t>(data, 24);
    size_t pos = 52, sizeAt = 28;
    for (auto part : {&symbolsTable_, &groups_, &keys_, &entries_, &wordsTable_, &scores_}) {
      const auto size = read<uint32_t>(data, sizeAt);
      if (size > data.size() - pos) return false;
      *part = data.substr(pos, size);
      sizeAt += 4;
      pos += size;
    }
    return pos == data.size() && symbols_ <= UINT16_MAX && symbols_ < symbolsTable_.size() / 4 &&
           words_ < wordsTable_.size() / 4 && groups_.size() >= 8 && groups_.size() % 8 == 0 &&
           keys_.size() % 2 == 0 && entries_.size() % 6 == 0 && scores_.size() % 8 == 0;
  }

  McBopomofo::MemoryMappedFile file_;
  FileReads pages_;
  uint32_t symbols_ = 0, words_ = 0;
  std::string_view symbolsTable_, groups_, keys_, entries_, wordsTable_, scores_;
};

}  // namespace ProjectKey
