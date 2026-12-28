// Persistent user correction memory with 14-day exponential decay, single-char
// anti-pollution gating, automatic 2-4 char new-word learning, and single-entry forget.
// Stored as a UTF-8 TSV file (choices.txt) written atomically with mode 0600 on POSIX.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ProjectKey {

class UserChoices {
 public:
  static constexpr double kHalfLifeDays = 14.0;
  static constexpr double kMinWeight = 0.05;
  static constexpr double kMaxBoost = 2.0;
  static constexpr double kBoostScale = 1.4;
  static constexpr size_t kMaxEntries = 4096;
  static constexpr const char* kNewWordKey = "#";
  static constexpr const char* kGlobalKey = "*";

  struct Entry {
    std::string contextKey;
    std::string reading;
    std::string word;
    double weight = 0.0;
    int64_t day = 0;
  };

  // Current Unix day number (seconds since epoch / 86400).
  static int64_t Today();

  bool load(const std::string& path);
  bool save(const std::string& path) const;
  void clear();
  void shareWith(const std::shared_ptr<UserChoices>& peer) { if (peer_.lock() != peer) peer_ = peer; }
  bool empty() const {
    auto peer = peer_.lock();
    return entries_.empty() && (!peer || peer->entries_.empty());
  }
  size_t size() const { return entries_.size(); }
  uint64_t version() const { auto peer = peer_.lock(); return version_ + (peer ? peer->version_ : 0); }

  // Records a user candidate choice:
  // - Single Han chars require 2-char Han left context or sentence-initial `^><nextSyllable>`
  //   so a single-character pick never pollutes unrelated contexts.
  // - Multi-char words record both context-specific and mild global weights.
  // - If `displacedWord` differs from `chosenWord`, its weight for the same (contextKey, reading)
  //   is halved so repeated overrides switch smoothly.
  void observe(const std::string& hanBefore, const std::string& nextSyllable, const std::string& reading,
               const std::string& chosenWord, const std::string& displacedWord = "", int64_t day = Today());

  // 日: records the word picked for a kana reading after the reading `previous` (empty at the start), over any other
  // word picked there. A reading, since the pick itself can change the word shown before it. kanaChoice gives it
  // back to be used as it is: the word classes and the sentence model outweigh what boost() adds.
  void observeKana(const std::string& previous, const std::string& reading, const std::string& word,
                   int64_t day = Today());
  std::string kanaChoice(const std::string& previous, const std::string& reading, int64_t day = Today()) const;

  // Automatically learns a 2-4 Han character phrase assembled from consecutive single-char
  // corrections when it contains no function words and does not shadow a strong dictionary word.
  bool learnNewWord(const std::string& reading, const std::string& word, bool shadowsStrongDictionaryWord = false,
                    int64_t day = Today());

  // Log10 score boost (>= 0, capped at kMaxBoost) for `word` at `reading` in this context.
  double boost(const std::string& hanBefore, const std::string& nextSyllable, const std::string& reading,
               const std::string& word, int64_t day = Today()) const;

  // Learned new words (`#`) matching `reading`, ordered by decayed weight descending.
  std::vector<std::string> newWordsFor(const std::string& reading, int64_t day = Today()) const;
  // All non-decayed user-preferred words recorded under `reading` (including single chars in context),
  // so LatticeDecoder can admit learned homophones ranked past kWordsPerNode into the Viterbi lattice.
  std::vector<std::string> preferredWordsFor(const std::string& reading, int64_t day = Today()) const;

  // Every stored record, in no order.
  std::vector<Entry> entries() const;
  // Adds entries() of another memory to the weights here. Of 日's picks for one place, the later day's stays, and
  // the other memory's on the same day.
  void merge(const std::vector<Entry>& entries, int64_t day = Today());

  // Removes every stored record for `(reading, word)` across all context keys. Returns true if any removed.
  bool forget(const std::string& reading, const std::string& word);

  // Recently learned new words (`#`), newest/strongest first, for feeding into speech dictation biasing.
  std::vector<std::string> recentNewWords(size_t limit = 32, int64_t day = Today()) const;

 private:
  std::weak_ptr<UserChoices> peer_;
  std::vector<std::string> localNewWords(const std::string& reading, int64_t day) const;
  static double DecayedWeight(const Entry& entry, int64_t day);
  static bool ContainsFunctionWord(const std::string& word);
  static std::string BuildContextKey(const std::string& hanBefore, const std::string& nextSyllable, bool isSingleChar);
  void upsert(const std::string& contextKey, const std::string& reading, const std::string& word, double delta,
              int64_t day);
  // Removes the other words picked in a kana context; false, removing none, if one was picked after `day`.
  bool replaceKana(const std::string& context, const std::string& reading, const std::string& word, int64_t day);
  void halve(const std::string& contextKey, const std::string& reading, const std::string& word, int64_t day);
  void prune(int64_t day);
  void rebuildNewWordsIndex();

  // Keyed by contextKey + '\t' + reading + '\t' + word.
  std::unordered_map<std::string, Entry> entries_;
  // Secondary indexes keyed by reading for O(1) hot-path lookups.
  std::unordered_map<std::string, std::vector<std::string>> newWordsByReading_;
  std::unordered_map<std::string, std::vector<std::string>> wordsByReading_;
  std::unordered_map<std::string, std::vector<std::string>> toneless_;
  uint64_t version_ = 0;
};

}  // namespace ProjectKey
