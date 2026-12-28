// Shared dictionary layer wrapping McBopomofoLM with user/excluded phrase loading,
// emoji lists, polyphone reading priors, page release, and lazy Pinyin toneless index.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/FileReads.h"
#include "McBopomofoLM.h"
#include "MemoryMappedFile.h"
#include "model/JapaneseContext.h"
#include "model/FlatLexicon.h"
#include "model/JapaneseNames.h"
#include "ParselessPhraseDB.h"
#include "model/Reading.h"

namespace ProjectKey {

class TonelessIndex;

class Lexicon : public McBopomofo::McBopomofoLM {
 public:
  // With McBopomofo's input macros (InputMacro.h) as the local date and time they stand for.
  Lexicon();
  bool hasFlatLexicon() const { return flat_.loaded(); }
  // Hides McBopomofoLM's own, which loads only the exact lookups.
  void loadLanguageModel(const char* path);
  // The user's own words, one "word reading" line each (小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ), '#' starting a
  // comment; they win over the dictionary's words of the same reading. The words of the excluded
  // file, in the same form, are never offered. A missing file has none. With a romanization, a reading
  // may be spelled in it instead (xiao3-jian4), a syllable without a tone digit standing for any tone.
  void loadUserPhrases(const std::string& path, const std::string& excludedPath,
                       Romanization romanization = Romanization::kNone, const std::string& aliases = {});
  // What is wrong with the first line of those files that has no effect, for the user; empty for none.
  const std::string& userPhrasesProblem() const { return userPhrasesProblem_; }
  // The emoji (core/data/emoji.txt; a missing file has none): each word's reading offers its emoji
  // after the dictionary's words, and the table's groups stand for the readings _emoji_groups (what
  // ~ types, ～, then the groups' names) and _emoji_list_<n> (the n-th group's emoji), which ~ opens.
  void loadEmoji(const std::string& path);
  std::string emojiGroupName(size_t group) const { return group < emojiGroups_.size() ? emojiGroups_[group].first : ""; }
  size_t emojiGroupCount() const { return emojiGroups_.size(); }
  std::vector<Formosa::Gramambular2::LanguageModel::Unigram> getUnigrams(const std::string& key) override;
  bool hasUnigrams(const std::string& key) override;
  // The "reading word score" rows whose reading starts with `prefix`, then the user's
  // readings that do, each a row of the reading alone.
  std::vector<std::string_view> rowsStartingWith(const std::string& prefix) const;
  std::vector<std::string> matchingReadings(const std::string& prefix, size_t length) const;
  // Single-syllable reading keys in dictionary order, followed by user keys.
  std::vector<std::string_view> singleReadingsStartingWith(const std::string& prefix) const;
  // Whether `value` is one of the user's own words (loadUserPhrases) for the exact `reading`.
  bool isUserPhrase(const std::string& reading, const std::string& value);
  // Log10 reading-prior penalty (<= 0) for a single-character polyphone secondary reading,
  // normalized per syllable with multi-char reading-mass estimation and sandhi exemptions.
  struct ReadingPrior {
    double penalty = 0;
    bool rare = false;  // uncommon both alone and across phrases, e.g. 說 read ㄕㄨㄟˋ
  };
  ReadingPrior readingPrior(const std::string& reading, const std::string& value) const;
  double readingPenalty(const std::string& reading, const std::string& value) const {
    return readingPrior(reading, value).penalty;
  }
  // The lexicon is 日's, its readings kana: each word's reading is offered after its words as hiragana and as
  // katakana, and the reading penalties are not Mandarin's but the file's (japanese.py).
  void setJapanese(const std::string& penaltiesPath = "");
  bool hasNamePrefix(const std::string& kana) const { return names_.hasPrefix(kana) || japaneseContext_.hasLongPrefix(kana); }
  std::vector<JapaneseNames::Name> japaneseNames(const std::string& reading);
  const JapaneseContext& japaneseContext() const { return japaneseContext_; }
  bool isJapanese() const { return japanese_; }
  // 主體 (Setting::kJuche): each date and year of a Japanese era is followed by North Korea's (InputMacro.h).
  void setJuche(bool on) { juche_ = on; }
  // Unmaps the pages lookups have read, as Bigram::releasePages.
  void releasePages() const;
  // Lazily-built compact toneless syllable-ID trie for the independent Pinyin composer (0 RAM for Zhuyin).
  std::shared_ptr<const TonelessIndex> tonelessIndex() const;

 private:
  friend class TonelessIndex;
  // Binary records supply reading/word IDs. Legacy records supply a line
  // offset and UINT32_MAX. Both views are borrowed for one callback only.
  using VisitEntry = std::function<void(std::string_view, std::string_view, double, uint32_t, uint32_t)>;
  void scanDictionary(const VisitEntry& visit) const;
  void ensureReadingPriors() const;
  void buildReadingPriors() const;
  struct EmojiEntry {
    uint32_t keyOff = 0;
    uint32_t keyLen = 0;
    uint32_t valOff = 0;
    uint32_t valLen = 0;
  };
  struct PackedPrior {
    uint64_t key = 0;  // bit 63: rare, bits [21..41]: syllable id, bits [0..20]: Han code point
    float penalty = 0;
  };
  std::string_view emojiSlice(uint32_t off, uint32_t len) const {
    return std::string_view(emojiData_.data() + off, len);
  }
  const EmojiEntry* findEmoji(std::string_view reading) const;

  FlatLexicon flat_;
  McBopomofo::MemoryMappedFile file_;
  FileReads pages_;
  std::unique_ptr<McBopomofo::ParselessPhraseDB> rows_;
  std::string userPhrasesText_;
  std::string excludedPhrasesText_;
  std::vector<std::string> userReadings_;
  std::string userPhrasesProblem_;
  std::vector<std::pair<std::string, std::vector<std::string>>> emojiGroups_;
  std::string emojiData_;
  std::vector<EmojiEntry> emojiEntries_;  // sorted by key
  JapaneseNames names_;
  JapaneseContext japaneseContext_;
  bool japanese_ = false;
  std::atomic<bool> juche_{false};
  // The decoder reads the priors on the main thread and in a background rerank at once (LatticeDecoder::decode).
  mutable std::unique_ptr<std::once_flag> readingPriorsOnce_ = std::make_unique<std::once_flag>();
  mutable std::vector<std::string> singleReadings_;  // distinct one-syllable keys, in dictionary order
  mutable std::string priorSyllablePool_;
  mutable std::vector<uint32_t> priorSyllableOffsets_;  // sorted syllables: [offsets[i], offsets[i+1])
  mutable std::vector<PackedPrior> readingPriors_;      // sorted by (key & kPriorKeyMask)
  mutable std::vector<std::pair<std::string, float>> japanesePriors_;  // sorted, Japanese mode only
  mutable std::shared_ptr<const TonelessIndex> tonelessIndex_;
};

}  // namespace ProjectKey
