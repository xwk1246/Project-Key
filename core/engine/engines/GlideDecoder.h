// Shared geometric + language-model glide (swipe) typing decoder for Zhuyin,
// Pinyin/Shuangpin, and English QWERTY. Platform-independent (C++20).
#pragma once

#include <array>
#include <cstddef>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "model/CharModel.h"
#include "model/EnglishWords.h"
#include "model/Lexicon.h"
#include "model/MixedWords.h"
#include "model/Reading.h"

namespace ProjectKey {

struct GlidePoint {
  float x = 0.0f;
  float y = 0.0f;
  double t = 0.0;  // monotonic timestamp in seconds (optional, 0 when unavailable)
};

struct GlideKey {
  char key = 0;    // ASCII key character sent to the engine (lowercase for letters)
  float x = 0.0f;  // key center X in keyboard view coordinates
  float y = 0.0f;  // key center Y in keyboard view coordinates
  float w = 0.0f;
  float h = 0.0f;
};

struct GlideCandidate {
  std::string text;  // key sequence for Zhuyin/Pinyin, or decoded word for English
  double score = 0.0;
};

class GlideDecoder {
 public:
  GlideDecoder(std::shared_ptr<Lexicon> lm, std::shared_ptr<const CharModel> chars = nullptr,
               std::shared_ptr<const EnglishWords> english = nullptr,
               std::shared_ptr<const MixedWords> mixed = nullptr);

  // Pre-builds English and Zhuyin lookup tables off the main thread.
  void warmUp();

  // Decodes a Daqian Zhuyin swipe into ranked ASCII key sequences (single syllable or abbreviated multi-syllable).
  std::vector<GlideCandidate> decodeZhuyin(const std::vector<GlidePoint>& points,
                                           const std::vector<GlideKey>& keys,
                                           bool abbreviated,
                                           const std::string& hanBefore = "",
                                           size_t maxResults = 5);

  // Decodes a Pinyin or Shuangpin swipe into ranked lowercase key sequences for `romanization`.
  std::vector<GlideCandidate> decodePinyin(const std::vector<GlidePoint>& points,
                                           const std::vector<GlideKey>& keys,
                                           Romanization romanization,
                                           bool abbreviated,
                                           size_t maxResults = 5);

  // Decodes an English QWERTY swipe into ranked English words (official casing preserved for known brands/acronyms).
  std::vector<GlideCandidate> decodeEnglish(const std::vector<GlidePoint>& points,
                                            const std::vector<GlideKey>& keys,
                                            size_t maxResults = 5);

 private:
  struct ZhuyinEntry {
    std::string keys;
    std::string reading;
    double dictScore = -10.0;
    std::vector<uint32_t> topChars;
  };
  struct PinyinEntry {
    std::string keys;
    double dictScore = -10.0;
  };
  struct EnglishEntry {
    std::string lower;
    std::string collapsed;  // consecutive duplicate letters collapsed (e.g. "hello" -> "helo")
    std::string display;    // official casing when known, else lower
    double prior = 0.0;
  };

  void ensureZhuyinIndex();
  const std::vector<PinyinEntry>& ensurePinyinIndex(Romanization r);
  void ensureEnglishIndex();

  std::shared_ptr<Lexicon> lm_;
  std::shared_ptr<const CharModel> chars_;
  std::shared_ptr<const EnglishWords> english_;
  std::shared_ptr<const MixedWords> mixed_;

  std::mutex mutex_;
  bool zhuyinBuilt_ = false;
  std::vector<ZhuyinEntry> zhuyinEntries_;

  std::unordered_map<int, std::vector<PinyinEntry>> pinyinTables_;

  bool englishBuilt_ = false;
  std::array<std::vector<EnglishEntry>, 26 * 26> englishBuckets_;
};

}  // namespace ProjectKey
