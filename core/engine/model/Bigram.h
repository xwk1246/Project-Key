// Word bigram probabilities P(next | previous) and trigram probabilities
// P(next | first, second), trained by tools/bigram-trainer from segmented
// text. Read-only at runtime.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/FileReads.h"
#include "MemoryMappedFile.h"

namespace ProjectKey {

class Bigram {
 public:
  struct Pair {
    uint64_t key;  // bigram: previous id << 32 | next id; trigram: TripleKey(first, second, next)
    float log10Probability;
  };

  // File layout, little endian: magic, word count, words as (uint16 length,
  // UTF-8 bytes), pair count, pairs sorted by key, then optionally a triple
  // count and triples (also Pair records) sorted by key.
  // The empty word stands for the start and end of a run of Han characters:
  // P(word | kBoundary) is how often a phrase starts with word, and
  // P(kBoundary | word) how often word ends one.
  static constexpr const char* kBoundary = "";

  static constexpr char kMagic[8] = {'P', 'K', 'B', 'G', '0', '0', '0', '1'};

  static constexpr int kTripleIdBits = 21;
  static uint64_t TripleKey(uint64_t first, uint64_t second, uint64_t next) {
    return first << (2 * kTripleIdBits) | second << kTripleIdBits | next;
  }

  bool load(const std::string& path);
  static bool save(const std::string& path, const std::vector<std::string>& words, const std::vector<Pair>& pairs,
                   const std::vector<Pair>& triples = {});

  // Records in the mapped file, and the first key of each group of kGroup of them, so a lookup
  // reads the one group its key is in rather than pages all over the table.
  static constexpr size_t kGroup = 4096 / sizeof(Pair);
  struct Table {
    const char* data = nullptr;
    size_t count = 0;
    std::vector<uint64_t> groups;
    const FileReads* reads = nullptr;  // how a lookup reads its group
  };

  bool isLoaded() const { return pairs_.count > 0; }
  // Unmaps the pages lookups have read, so this process holds only the pages the lookups after
  // it read (mapping a page also maps its neighbours in the file cache).
  void releasePages() const;
  // Asks the system to read the whole file in, so lookups do not each wait on storage the first
  // time. Takes a moment; call it off the main thread.
  void readAhead() const;
  std::optional<uint32_t> id(const std::string& word) const;
  std::optional<double> log10Probability(uint32_t previous, uint32_t next) const;
  std::optional<double> log10Probability(uint32_t first, uint32_t second, uint32_t next) const;
  // Top next words following `previous` (sorted by descending probability), excluding kBoundary.
  std::vector<std::string> nextWords(const std::string& previous, size_t maxCount = 12) const;

 private:
  std::string_view word(uint32_t id) const;
  uint32_t tag(size_t hash) const;

  McBopomofo::MemoryMappedFile file_;
  FileReads reads_;
  // The words stay in the mapped file. Each hash bucket is a contiguous
  // slice of tagged ids in entries_, with no empty slots between words.
  std::vector<uint32_t> offsets_, buckets_, entries_;
  Table pairs_, triples_;
};

}  // namespace ProjectKey
