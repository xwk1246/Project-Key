// Character trigram probabilities P(next | two characters before), trained by
// tools/bigram-trainer from the same text as Bigram. Word pairs the text never
// shows (候選 then 字) still get a probability from their characters (選字).
// Read-only at runtime.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/FileReads.h"
#include "common/Utf8.h"
#include "MemoryMappedFile.h"

namespace ProjectKey {

class CharModel {
 public:
#pragma pack(push, 4)
  struct Record {
    // Code points of 21 bits: c, b << 21 | c or a << 42 | b << 21 | c, or a context without its last.
    uint64_t key;
    float value;  // a probability, or for a context its backoff weight
  };
#pragma pack(pop)

  // File layout, little endian: magic, then five tables of (uint32 count, Records sorted
  // by key): character probabilities, bigram contexts, bigrams, trigram contexts, trigrams.
  // Probabilities are interpolated absolute discounting: P(c | a b) is the trigram's
  // discounted probability plus its context's backoff weight times P(c | b), and likewise
  // down to P(c). Code point 0 stands for the start and end of a run of Han characters.
  static constexpr char kMagic[8] = {'P', 'K', 'C', 'H', '0', '0', '0', '1'};
  static constexpr int kBits = 21;
  static constexpr uint32_t kBoundary = 0;

  struct Tables {
    std::vector<Record> unigrams, bigramContexts, bigrams, trigramContexts, trigrams;
  };

  bool load(const std::string& path);
  static bool save(const std::string& path, const Tables& tables);

  // Records in the mapped file, and the first key of each group of kGroup of them, so a lookup
  // reads the one group its key is in rather than pages all over the table.
  static constexpr size_t kGroup = 4096 / sizeof(Record);
  struct Table {
    const char* data = nullptr;
    size_t count = 0;
    std::vector<uint64_t> groups;
    const FileReads* reads = nullptr;  // how a lookup reads its group
  };

  bool isLoaded() const { return unigrams_.count > 0; }
  // Unmaps the pages lookups have read, so this process holds only the pages the lookups after
  // it read (mapping a page also maps its neighbours in the file cache).
  void releasePages() const;
  // Asks the system to read the whole file in, so lookups do not each wait on storage the first
  // time. Takes a moment; call it off the main thread.
  void readAhead() const;
  // Sparse continuation term returned by continuations(). A codePoint may appear up to twice
  // (once from bigrams and once from trigrams); their deltas add.
  struct Continuation {
    uint32_t codePoint = 0;
    double delta = 0.0;
  };
  // P(next | first, second).
  double probability(uint32_t first, uint32_t second, uint32_t next) const;
  // Unigram probability P(next), matching probability()'s base term.
  double unigramProbability(uint32_t next) const { return probability(next); }
  // Exact decomposition of probability(first, second, next) for all characters at once:
  //   probability(first, second, c) == unigramScale * unigramProbability(c) + sum(delta for matching c).
  // Clears `deltas` and fills it with only the non-zero bigram/trigram continuation terms.
  double continuations(uint32_t first, uint32_t second, std::vector<Continuation>& deltas) const;
  static std::vector<uint32_t> CodePoints(const std::string& utf8) {
    std::vector<uint32_t> result;
    for (size_t i = 0; i < utf8.size();) result.push_back(NextCodePoint(utf8, i));
    return result;
  }
  // The characters the model counts; a run of them is what it scores, start and end included.
  static bool IsHan(uint32_t c) { return (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0x20000 && c <= 0x2FFFF); }

 private:
  double probability(uint32_t second, uint32_t next) const;
  double probability(uint32_t next) const;

  // Per character: its probability and bigram backoff weight.
  struct Entry {
    uint32_t codePoint = 0;
    float probability = 0;
    float backoff = -1;  // none: the character keeps no pairs
  };
  const Entry* findEntry(uint32_t c) const;

  McBopomofo::MemoryMappedFile file_;
  FileReads reads_;
  Table unigrams_, bigramContexts_, bigrams_, trigramContexts_, trigrams_;
  std::vector<Entry> entries_;  // sorted by codePoint
};

}  // namespace ProjectKey
