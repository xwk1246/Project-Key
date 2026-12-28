#include "model/PinyinIndex.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "model/Big5.h"
#include "model/InputMacro.h"
#include "model/LatticeDecoder.h"
#include "model/Lexicon.h"
#include "model/UserChoices.h"

namespace ProjectKey {

namespace {

constexpr const char* kRomanizationTableText =
#include "model/RomanizationTable.inc"
    ;

constexpr std::array<std::string_view, 21> kInitials = {
    "ㄅ", "ㄆ", "ㄇ", "ㄈ", "ㄉ", "ㄊ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ",
    "ㄐ", "ㄑ", "ㄒ", "ㄓ", "ㄔ", "ㄕ", "ㄖ", "ㄗ", "ㄘ", "ㄙ",
};

constexpr std::pair<std::string_view, std::string_view> kFuzzyInitialPairs[] = {
    {"ㄓ", "ㄗ"}, {"ㄔ", "ㄘ"}, {"ㄕ", "ㄙ"},
};
constexpr std::pair<std::string_view, std::string_view> kFuzzyFinalPairs[] = {
    {"ㄣ", "ㄥ"}, {"ㄢ", "ㄤ"},
};

uint8_t InitialIdOfSyllable(std::string_view zhuyin) {
  for (size_t i = 0; i < kInitials.size(); i++) {
    if (zhuyin.starts_with(kInitials[i])) return static_cast<uint8_t>(i + 1);
  }
  return 0;
}

std::vector<std::string> FuzzyVariantsOf(std::string_view toneless) {
  std::vector<std::string> variants{std::string(toneless)};
  for (const auto& [a, b] : kFuzzyInitialPairs) {
    for (size_t i = 0, n = variants.size(); i < n; i++) {
      std::string_view from = variants[i].starts_with(a) ? a : variants[i].starts_with(b) ? b : "";
      if (!from.empty()) variants.push_back(std::string(from == a ? b : a) + variants[i].substr(from.size()));
    }
  }
  for (const auto& [a, b] : kFuzzyFinalPairs) {
    for (size_t i = 0, n = variants.size(); i < n; i++) {
      std::string_view from = variants[i].ends_with(a) ? a : variants[i].ends_with(b) ? b : "";
      if (!from.empty()) {
        variants.push_back(variants[i].substr(0, variants[i].size() - from.size()) + std::string(from == a ? b : a));
      }
    }
  }
  variants.erase(variants.begin());  // exclude self
  return variants;
}

uint32_t PackTones(const uint8_t* tones, size_t count) {
  uint32_t packed = 0;
  for (size_t i = 0; i < count && i < 8; i++) packed |= static_cast<uint32_t>(tones[i] & 0xFu) << (4 * i);
  return packed;
}

bool MatchesTones(uint32_t packed, const uint8_t* required, size_t count) {
  for (size_t i = 0; i < count && i < 8; i++) {
    if (required[i] != 0 && (((packed >> (4 * i)) & 0xFu) != required[i])) return false;
  }
  return true;
}

uint8_t DigitToTone(char c) {
  return (c >= '1' && c <= '5') ? static_cast<uint8_t>(c - '0') : 0;
}

std::string MakeCanonicalReading(const std::vector<SyllableOption>& exact, const std::vector<uint8_t>& initials,
                                 uint8_t initialTone, bool isInitial, const SyllableTable& table) {
  std::string out;
  if (isInitial) {
    for (uint8_t init : initials) {
      if (init >= 1 && init <= kInitials.size()) {
        if (!out.empty()) out += Reading::kOr;
        out += kInitials[init - 1];
      }
    }
    if (initialTone >= 2 && initialTone <= 5) {
      out += SyllableTable::ToneMark(initialTone);
    } else if (initialTone == 0) {
      out += Reading::kInitialSuffix;
    }
    return out;
  }
  uint8_t commonTone = exact.empty() ? 0 : exact[0].tone;
  for (const auto& opt : exact) {
    if (!out.empty()) out += Reading::kOr;
    out += table.zhuyinOf(opt.sid);
  }
  if (commonTone == 0) {
    out += LatticeDecoder::kAnyTone;
  } else if (commonTone >= 2 && commonTone <= 5) {
    out += SyllableTable::ToneMark(commonTone);
  }
  return out;
}

}  // namespace

// MARK: SyllableTable

const SyllableTable& SyllableTable::Instance() {
  static const SyllableTable instance;
  return instance;
}

SyllableTable::SyllableTable() {
  entries_.push_back({"", 0, {}});  // index 0 = invalid
  std::unordered_map<std::string, SyllableId> map;

  auto add = [&](const std::string& syl) {
    if (syl.empty() || map.count(syl)) return;
    SyllableId id = static_cast<SyllableId>(entries_.size());
    map.emplace(syl, id);
    entries_.push_back({syl, InitialIdOfSyllable(syl), {}});
  };

  std::istringstream rows(kRomanizationTableText);
  for (std::string row; std::getline(rows, row);) {
    std::istringstream fields(row);
    std::string syl;
    if (!(fields >> syl) || syl.empty() || syl[0] == '*') continue;
    add(syl);
  }
  for (const char* extra : {"ㄆㄨㄥ", "ㄌㄛ", "ㄎㄟ", "ㄧㄜ"}) add(extra);

  // Precompute fuzzy syllable neighbors.
  for (size_t i = 1; i < entries_.size(); i++) {
    for (const std::string& variant : FuzzyVariantsOf(entries_[i].zhuyin)) {
      auto it = map.find(variant);
      if (it != map.end() && it->second != static_cast<SyllableId>(i)) {
        entries_[i].fuzzy.push_back(it->second);
      }
    }
  }

  // Precompute fuzzy initial neighbors (1..21).
  fuzzyInitials_.resize(kInitials.size() + 1);
  for (const auto& [a, b] : kFuzzyInitialPairs) {
    uint8_t ia = initialIdOf(a), ib = initialIdOf(b);
    if (ia && ib) {
      fuzzyInitials_[ia].push_back(ib);
      fuzzyInitials_[ib].push_back(ia);
    }
  }
}

SyllableId SyllableTable::idOf(std::string_view tonelessZhuyin) const {
  static const std::unordered_map<std::string_view, SyllableId> kLookup = [&] {
    std::unordered_map<std::string_view, SyllableId> m;
    m.reserve(entries_.size() * 2);
    for (size_t i = 1; i < entries_.size(); i++) m.emplace(entries_[i].zhuyin, static_cast<SyllableId>(i));
    return m;
  }();
  auto it = kLookup.find(tonelessZhuyin);
  return it != kLookup.end() ? it->second : 0;
}

const std::string& SyllableTable::zhuyinOf(SyllableId id) const {
  static const std::string kEmpty;
  return id > 0 && id < entries_.size() ? entries_[id].zhuyin : kEmpty;
}

uint8_t SyllableTable::initialOf(SyllableId id) const {
  return id > 0 && id < entries_.size() ? entries_[id].initialId : 0;
}

uint8_t SyllableTable::initialIdOf(std::string_view initialZhuyin) const {
  for (size_t i = 0; i < kInitials.size(); i++) {
    if (kInitials[i] == initialZhuyin) return static_cast<uint8_t>(i + 1);
  }
  return 0;
}

const std::vector<SyllableId>& SyllableTable::fuzzyNeighbors(SyllableId id) const {
  static const std::vector<SyllableId> kEmpty;
  return id > 0 && id < entries_.size() ? entries_[id].fuzzy : kEmpty;
}

const std::vector<uint8_t>& SyllableTable::fuzzyInitials(uint8_t initialId) const {
  static const std::vector<uint8_t> kEmpty;
  return initialId < fuzzyInitials_.size() ? fuzzyInitials_[initialId] : kEmpty;
}

std::pair<std::string_view, uint8_t> SyllableTable::SplitTone(std::string_view tonedSyllable) {
  if (tonedSyllable.ends_with("ˊ")) return {tonedSyllable.substr(0, tonedSyllable.size() - 2), 2};
  if (tonedSyllable.ends_with("ˇ")) return {tonedSyllable.substr(0, tonedSyllable.size() - 2), 3};
  if (tonedSyllable.ends_with("ˋ")) return {tonedSyllable.substr(0, tonedSyllable.size() - 2), 4};
  if (tonedSyllable.ends_with("˙")) return {tonedSyllable.substr(0, tonedSyllable.size() - 2), 5};
  return {tonedSyllable, 1};
}

const char* SyllableTable::ToneMark(uint8_t tone) {
  static constexpr const char* kMarks[] = {"", "", "ˊ", "ˇ", "ˋ", "˙"};
  return tone >= 2 && tone <= 5 ? kMarks[tone] : "";
}

// MARK: Syllable DAG

SyllableDAG BuildSyllableDAG(std::string_view keys, Romanization scheme, bool abbreviated, size_t cursorPos) {
  const SyllableTable& table = SyllableTable::Instance();
  SyllableDAG dag;
  dag.length = keys.size();
  dag.edgesFrom.resize(keys.size());
  if (keys.empty() || scheme == Romanization::kNone) return dag;

  const bool isShuangpin = Reading::IsShuangpin(scheme);
  const bool isGwoyeu = scheme == Romanization::kGwoyeu;
  const size_t maxLen = Reading::MaxSpellingLength(scheme);
  const size_t L = keys.size();

  // For tone-digit and explicit barrier-apostrophe binding: find positions t where a tone digit or
  // non-spelling barrier `'` sits at keys[t], and record the earliest start s < t such that keys[s..t)
  // is a whole syllable without crossing a barrier. A shorter split starting strictly inside (s, t)
  // is blocked from binding to that tone digit or barrier (e.g. `yue4` binds 4 to `yue`, not `yu`+`e4`;
  // `fang'an` binds `'` to `fang`, not `fan`+`g'`).
  std::vector<size_t> barrierWholeStart(L, SIZE_MAX);
  if (!isShuangpin) {
    for (size_t t = 0; t < L; t++) {
      bool isDigit = !isGwoyeu && DigitToTone(keys[t]) != 0;
      bool isApos = keys[t] == '\'';
      if (!isDigit && !isApos) continue;
      for (size_t len = std::min(maxLen, t); len >= 1; len--) {
        size_t s = t - len;
        std::string sub(keys.substr(s, len));
        if (isApos && Reading::IsPrefix(scheme, sub + '\'')) continue;
        if (!Reading::WholeSyllables(scheme, sub).empty()) {
          bool ok = true;
          for (size_t k = s; k < t; k++) {
            if (DigitToTone(keys[k])) {
              ok = false;
              break;
            }
          }
          if (ok) {
            barrierWholeStart[t] = s;
            break;
          }
        }
      }
    }
  }

  auto makeOptions = [&](const std::vector<std::string>& zhuyinList, uint8_t forcedTone) {
    std::vector<SyllableOption> opts;
    opts.reserve(zhuyinList.size());
    for (const std::string& z : zhuyinList) {
      auto [base, inherentTone] = SyllableTable::SplitTone(z);
      SyllableId sid = table.idOf(base);
      if (!sid) continue;
      // In RomanizationTable, non-Gwoyeu entries have no tone mark (inherentTone == 1 -> any tone 0).
      // Gwoyeu tones 2..4 carry ˊ/ˇ/ˋ (exact tone); Gwoyeu tone 1 has no mark (any tone 0, matching Reading.cpp).
      uint8_t tone = forcedTone != 0 ? forcedTone : (inherentTone >= 2 ? inherentTone : 0);
      opts.push_back({sid, tone});
    }
    return opts;
  };

  auto emitEdge = [&](size_t from, size_t endOfSpelling, std::vector<SyllableOption> exact,
                      std::vector<uint8_t> initials, uint8_t tone, bool isInitial, bool isCompletion,
                      bool hasExplicitTone, double penalty) {
    size_t to = endOfSpelling;
    std::string raw(keys.substr(from, endOfSpelling - from));
    // Absorb an immediately following explicit barrier apostrophe (not part of spelling) so no zero-width gap remains.
    if (to < L && keys[to] == '\'' && !Reading::IsPrefix(scheme, std::string(keys.substr(from, to - from + 1)))) {
      to++;
    }
    SyllableEdge edge;
    edge.from = from;
    edge.to = to;
    edge.exact = std::move(exact);
    edge.initials = std::move(initials);
    edge.initialTone = isInitial ? tone : 0;
    edge.isInitial = isInitial;
    edge.isCompletion = isCompletion;
    edge.hasExplicitTone = hasExplicitTone;
    edge.penalty = penalty;
    edge.rawKeys = std::move(raw);
    edge.displaySpelling = Reading::DisplaySpelling(scheme, edge.rawKeys);
    edge.canonicalReading = MakeCanonicalReading(edge.exact, edge.initials, edge.initialTone, isInitial, table);
    dag.edgesFrom[from].push_back(std::move(edge));
  };

  if (isShuangpin) {
    // Shuangpin parses strictly left-to-right in 2-key pairs (or 1-key lone initial/completion at end or before ').
    std::vector<bool> reachable(L + 1, false);
    reachable[0] = true;
    for (size_t from = 0; from < L; from++) {
      if (!reachable[from]) continue;
      if (keys[from] == '\'' || DigitToTone(keys[from])) continue;
      // Try 2-key whole syllable first.
      bool matchedTwo = false;
      if (from + 2 <= L && !DigitToTone(keys[from + 1]) && keys[from + 1] != '\'') {
        std::string pair(keys.substr(from, 2));
        const auto& whole = Reading::WholeSyllables(scheme, pair);
        if (!whole.empty()) {
          size_t end = from + 2;
          uint8_t tone = 0;
          bool hasTone = false;
          if (end < L && DigitToTone(keys[end])) {
            tone = DigitToTone(keys[end]);
            hasTone = true;
            end++;
          }
          auto opts = makeOptions(whole, tone);
          if (!opts.empty()) {
            emitEdge(from, end, std::move(opts), {}, tone, false, false, hasTone, 0.0);
            reachable[dag.edgesFrom[from].back().to] = true;
            matchedTwo = true;
          }
        }
      }
      if (matchedTwo) continue;
      // Otherwise 1-key lone initial or completion (at end, before barrier ', or before a non-pairing key).
      std::string one(keys.substr(from, 1));
      if (!Reading::IsPrefix(scheme, one)) continue;
      size_t end = from + 1;
      uint8_t tone = 0;
      bool hasTone = false;
      if (end < L && DigitToTone(keys[end])) {
        tone = DigitToTone(keys[end]);
        hasTone = true;
        end++;
      }
      auto inits = Reading::InitialsFor(scheme, one);
      if (abbreviated && !inits.empty()) {
        std::vector<uint8_t> initIds;
        for (const std::string& in : inits) {
          if (uint8_t id = table.initialIdOf(in)) initIds.push_back(id);
        }
        if (!initIds.empty()) {
          emitEdge(from, end, {}, std::move(initIds), tone, true, false, hasTone, -1.5);
          reachable[dag.edgesFrom[from].back().to] = true;
          continue;
        }
      }
      auto comps = Reading::CompletionSyllables(scheme, one);
      auto opts = makeOptions(comps, tone);
      if (!opts.empty()) {
        emitEdge(from, end, std::move(opts), {}, tone, false, true, hasTone, -0.5);
        reachable[dag.edgesFrom[from].back().to] = true;
      }
    }
    return dag;
  }

  // Variable-length romanizations (11 schemes: Hanyu, Secondary, Yale, Hualuo, Universal,
  // Wade-Giles, Gwoyeu, Latinxua, Postal, EFEO, Lessing).
  for (size_t from = 0; from < L; from++) {
    if (keys[from] == '\'' || DigitToTone(keys[from])) continue;
    for (size_t len = 1; len <= std::min(maxLen, L - from); len++) {
      char lastChar = keys[from + len - 1];
      if (DigitToTone(lastChar)) break;
      std::string sub(keys.substr(from, len));
      if (lastChar == '\'' && !Reading::IsPrefix(scheme, sub)) break;
      if (!Reading::IsPrefix(scheme, sub)) break;

      const size_t end = from + len;
      const bool nextIsTone = !isGwoyeu && end < L && DigitToTone(keys[end]) != 0;
      const bool nextIsBarrier = end < L && keys[end] == '\'' && !Reading::IsPrefix(scheme, std::string(keys.substr(from, len + 1)));
      const bool nextContinues = end < L && !nextIsTone && !nextIsBarrier &&
                                 Reading::IsPrefix(scheme, std::string(keys.substr(from, len + 1)));

      const auto& whole = Reading::WholeSyllables(scheme, sub);
      if (!whole.empty()) {
        bool spelledTone = std::any_of(whole.begin(), whole.end(), [](const std::string& z) {
          return SyllableTable::SplitTone(z).second >= 2;
        });
        if (nextIsTone && !spelledTone) {
          // Enforce tone-digit binding rule: don't allow a shorter sub-syllable to steal a tone digit
          // when a longer whole syllable ending right before the digit exists.
          if (barrierWholeStart[end] == SIZE_MAX || from <= barrierWholeStart[end]) {
            uint8_t tone = DigitToTone(keys[end]);
            auto opts = makeOptions(whole, tone);
            if (!opts.empty()) {
              emitEdge(from, end + 1, std::move(opts), {}, tone, false, false, true, 0.0);
            }
          }
        } else if (!nextIsTone) {
          if (!nextIsBarrier || barrierWholeStart[end] == SIZE_MAX || from <= barrierWholeStart[end]) {
            auto opts = makeOptions(whole, 0);
            if (!opts.empty()) {
              emitEdge(from, end, std::move(opts), {}, 0, false, false, spelledTone, 0.0);
            }
          }
        }
        continue;
      }

      // Not a whole syllable: only emit an initial or completion edge when no next character continues this prefix
      // (or we are right at the cursor position / end / before a barrier or tone digit).
      bool atBoundary = (end == L) || (end == cursorPos) || nextIsTone || nextIsBarrier || !nextContinues;
      if (!atBoundary) continue;

      auto inits = Reading::InitialsFor(scheme, sub);
      if (abbreviated && !inits.empty()) {
        if ((nextIsTone || nextIsBarrier) && barrierWholeStart[end] != SIZE_MAX && from > barrierWholeStart[end]) {
          continue;
        }
        std::vector<uint8_t> initIds;
        for (const std::string& in : inits) {
          if (uint8_t id = table.initialIdOf(in)) initIds.push_back(id);
        }
        if (!initIds.empty()) {
          if (nextIsTone) {
            uint8_t tone = DigitToTone(keys[end]);
            emitEdge(from, end + 1, {}, std::move(initIds), tone, true, false, true, -1.5);
          } else {
            emitEdge(from, end, {}, std::move(initIds), 0, true, false, false, -1.5);
          }
          continue;
        }
      }

      // Prefix completions (e.g. `tia` -> tian/tiao, or `b`/`g`/`l` when !abbreviated):
      // keeps incomplete prefixes from losing letters or splitting into nonsense syllables.
      if (!nextIsTone) {
        auto comps = Reading::CompletionSyllables(scheme, sub);
        auto opts = makeOptions(comps, 0);
        if (!opts.empty()) {
          // Slightly smaller penalty at cursor/end so `tia` stays 1 syllable over `ti`+`a`.
          double pen = (end == L || end == cursorPos) ? -0.5 : -2.0;
          emitEdge(from, end, std::move(opts), {}, 0, false, true, false, pen);
        }
      }
    }
  }
  return dag;
}

// MARK: TonelessIndex

std::shared_ptr<TonelessIndex> TonelessIndex::Build(const Lexicon& lexicon) {
  const SyllableTable& table = SyllableTable::Instance();
  auto index = std::make_shared<TonelessIndex>();

  struct BuildNode {
    std::vector<std::pair<SyllableId, uint32_t>> children;
    std::vector<Posting> postings;
  };
  std::vector<BuildNode> buildNodes(1);
  buildNodes.reserve(240000);

  auto findOrAddChild = [&](uint32_t nodeIdx, SyllableId sid) -> uint32_t {
    auto& children = buildNodes[nodeIdx].children;
    for (const auto& [k, target] : children) {
      if (k == sid) return target;
    }
    uint32_t next = static_cast<uint32_t>(buildNodes.size());
    buildNodes.emplace_back();
    buildNodes[nodeIdx].children.emplace_back(sid, next);
    return next;
  };

  auto parseReadingIds = [&](std::string_view reading, SyllableId* sids, uint8_t* tones) -> size_t {
    if (reading.empty() || reading[0] == '_') return 0;
    size_t count = 0;
    for (size_t s = 0;;) {
      if (count >= kMaxWordSyllables) return 0;
      size_t dash = reading.find('-', s);
      std::string_view part = reading.substr(s, dash == std::string_view::npos ? std::string_view::npos : dash - s);
      auto [base, tone] = SyllableTable::SplitTone(part);
      SyllableId sid = table.idOf(base);
      if (!sid) return 0;
      sids[count] = sid;
      tones[count] = tone;
      count++;
      if (dash == std::string_view::npos) break;
      s = dash + 1;
    }
    return count;
  };

  // Build excluded set from excludedPhrasesText_.
  std::unordered_set<std::string> excluded;
  if (!lexicon.excludedPhrasesText_.empty()) {
    std::istringstream lines(lexicon.excludedPhrasesText_);
    for (std::string line; std::getline(lines, line);) {
      std::istringstream cols(line);
      std::string word, reading;
      if (!(cols >> word >> reading) || word.empty() || word[0] == '#') continue;
      excluded.insert(reading + '\t' + word);
    }
  }

  SyllableId sids[kMaxWordSyllables];
  uint8_t tones[kMaxWordSyllables];

  std::vector<std::pair<uint32_t, Posting>> simplified;  // characters left out, with their nodes

  // 1. Keep binary reading and word IDs in each posting, or a legacy
  // line offset for an uncompiled dictionary.
  lexicon.scanDictionary([&](std::string_view reading, std::string_view word, double rawScore,
                             uint32_t source, uint32_t wordId) {
    if (word == reading) return;
    if (!excluded.empty() && excluded.count(std::string(reading) + '\t' + std::string(word))) return;
    size_t count = parseReadingIds(reading, sids, tones);
    if (count == 0) return;
    float score = static_cast<float>(rawScore);
    if (!std::isfinite(score)) return;
    if (IsOutsideBig5Character(word)) score -= static_cast<float>(kOutsideBig5Penalty);
    uint32_t cur = 0;
    for (size_t i = 0; i < count; i++) cur = findOrAddChild(cur, sids[i]);
    Posting p;
    p.lineOffset = source;
    p.extraIndex = wordId;
    p.score = score;
    p.packedTones = PackTones(tones, count);
    if (IsMacro(word)) p.flags |= kFlagMacro;
    if (IsSimplifiedCharacter(word)) simplified.emplace_back(cur, p);
    else buildNodes[cur].postings.push_back(p);
  });
  lexicon.releasePages();

  // 2. Overlay user phrases (score 0.0, kFlagUser so they win over dictionary entries).
  if (!lexicon.userPhrasesText_.empty()) {
    std::istringstream lines(lexicon.userPhrasesText_);
    for (std::string line; std::getline(lines, line);) {
      std::istringstream cols(line);
      std::string word, reading;
      if (!(cols >> word >> reading) || word.empty() || word[0] == '#' || reading[0] == '_') continue;
      if (!excluded.empty() && excluded.count(reading + '\t' + word)) continue;
      size_t count = parseReadingIds(reading, sids, tones);
      if (count == 0) continue;
      uint32_t cur = 0;
      for (size_t i = 0; i < count; i++) cur = findOrAddChild(cur, sids[i]);
      uint32_t extraIdx = static_cast<uint32_t>(index->extras_.size());
      index->extras_.push_back({reading, word, word});
      Posting p;
      p.lineOffset = UINT32_MAX;
      p.extraIndex = extraIdx;
      p.score = 0.0f;
      p.packedTones = PackTones(tones, count);
      p.flags = kFlagUser;
      buildNodes[cur].postings.push_back(p);
    }
  }

  // As in Lexicon::getUnigrams(), a reading left with no other word keeps its Simplified characters.
  std::string reading, value, raw;
  std::erase_if(simplified, [&](const auto& entry) {
    const auto& words = buildNodes[entry.first].postings;
    return std::any_of(words.begin(), words.end(), [&](const Posting& word) {
      return word.packedTones == entry.second.packedTones && index->decodePosting(word, lexicon, reading, value, raw);
    });
  });
  for (const auto& [node, posting] : simplified) buildNodes[node].postings.push_back(posting);

  // 3. Overlay emoji by reading (score -10.0, kFlagEmoji).
  for (const auto& entry : lexicon.emojiEntries_) {
    std::string_view reading = lexicon.emojiSlice(entry.keyOff, entry.keyLen);
    size_t count = parseReadingIds(reading, sids, tones);
    if (count == 0) continue;
    uint32_t cur = 0;
    for (size_t i = 0; i < count; i++) cur = findOrAddChild(cur, sids[i]);
    uint32_t packed = PackTones(tones, count);
    std::string readingStr(reading);
    std::string_view vals = lexicon.emojiSlice(entry.valOff, entry.valLen);
    for (size_t s = 0; s < vals.size();) {
      size_t sp = vals.find(' ', s);
      std::string_view emoji = vals.substr(s, sp == std::string_view::npos ? std::string_view::npos : sp - s);
      s = sp == std::string_view::npos ? vals.size() : sp + 1;
      if (emoji.empty()) continue;
      uint32_t extraIdx = static_cast<uint32_t>(index->extras_.size());
      std::string emojiStr(emoji);
      index->extras_.push_back({readingStr, emojiStr, emojiStr});
      Posting p;
      p.lineOffset = UINT32_MAX;
      p.extraIndex = extraIdx;
      p.score = -10.0f;
      p.packedTones = packed;
      p.flags = kFlagEmoji;
      buildNodes[cur].postings.push_back(p);
    }
  }

  // 4. Compact into flat CSR arrays.
  index->nodes_.resize(buildNodes.size());
  size_t totalEdges = 0, totalPostings = 0;
  for (const auto& bn : buildNodes) {
    totalEdges += bn.children.size();
    totalPostings += bn.postings.size();
  }
  index->edges_.reserve(totalEdges);
  index->postings_.reserve(totalPostings);

  for (size_t i = 0; i < buildNodes.size(); i++) {
    auto& bn = buildNodes[i];
    TrieNode& out = index->nodes_[i];

    out.childStart = static_cast<uint32_t>(index->edges_.size());
    out.childCount = static_cast<uint16_t>(std::min<size_t>(bn.children.size(), UINT16_MAX));
    std::vector<TrieEdge> localEdges;
    localEdges.reserve(bn.children.size());
    for (const auto& [sid, target] : bn.children) {
      localEdges.push_back({table.initialOf(sid), sid, target});
    }
    std::sort(localEdges.begin(), localEdges.end(), [](const TrieEdge& a, const TrieEdge& b) {
      if (a.initialId != b.initialId) return a.initialId < b.initialId;
      return a.sid < b.sid;
    });
    for (size_t k = 0; k < out.childCount; k++) index->edges_.push_back(localEdges[k]);

    out.postingStart = static_cast<uint32_t>(index->postings_.size());
    out.postingCount = static_cast<uint16_t>(std::min<size_t>(bn.postings.size(), UINT16_MAX));
    std::stable_sort(bn.postings.begin(), bn.postings.end(), [](const Posting& a, const Posting& b) {
      bool aUser = (a.flags & kFlagUser) != 0, bUser = (b.flags & kFlagUser) != 0;
      if (aUser != bUser) return aUser > bUser;
      bool aEmoji = (a.flags & kFlagEmoji) != 0, bEmoji = (b.flags & kFlagEmoji) != 0;
      if (aEmoji != bEmoji) return aEmoji < bEmoji;
      return a.score > b.score;
    });
    for (size_t k = 0; k < out.postingCount; k++) index->postings_.push_back(bn.postings[k]);
  }
  return index;
}

uint32_t TonelessIndex::findChild(uint32_t nodeIdx, SyllableId sid) const {
  if (nodeIdx >= nodes_.size()) return 0;
  const TrieNode& node = nodes_[nodeIdx];
  const uint8_t init = SyllableTable::Instance().initialOf(sid);
  uint32_t lo = node.childStart, hi = node.childStart + node.childCount;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    const TrieEdge& e = edges_[mid];
    if (e.initialId < init || (e.initialId == init && e.sid < sid)) {
      lo = mid + 1;
    } else if (e.initialId == init && e.sid == sid) {
      return e.target;
    } else {
      hi = mid;
    }
  }
  return 0;
}

std::pair<uint32_t, uint32_t> TonelessIndex::findInitialRange(uint32_t nodeIdx, uint8_t initialId) const {
  if (nodeIdx >= nodes_.size()) return {0, 0};
  const TrieNode& node = nodes_[nodeIdx];
  uint32_t begin = node.childStart, end = node.childStart + node.childCount;
  auto it1 = std::lower_bound(edges_.begin() + begin, edges_.begin() + end, initialId,
                              [](const TrieEdge& e, uint8_t init) { return e.initialId < init; });
  auto it2 = std::upper_bound(it1, edges_.begin() + end, initialId,
                              [](uint8_t init, const TrieEdge& e) { return init < e.initialId; });
  return {static_cast<uint32_t>(it1 - edges_.begin()), static_cast<uint32_t>(it2 - edges_.begin())};
}

bool TonelessIndex::decodePosting(const Posting& p, const Lexicon& lexicon, std::string& readingOut,
                                  std::string& wordOut, std::string& rawOut) const {
  if (p.lineOffset == UINT32_MAX) {
    if (p.extraIndex >= extras_.size()) return false;
    const ExtraEntry& e = extras_[p.extraIndex];
    readingOut = e.reading;
    wordOut = e.word;
    rawOut = e.rawValue;
    return true;
  }
  if (p.extraIndex != UINT32_MAX) {
    if (!lexicon.flat_.decodeReading(p.lineOffset, readingOut)) return false;
    rawOut.assign(lexicon.flat_.word(p.extraIndex));
    if (p.flags & kFlagMacro) {
      wordOut = lexicon.convertMacro(rawOut);
      if (wordOut == rawOut) return false;
    } else {
      wordOut = rawOut;
    }
    return !rawOut.empty();
  }
  if (!lexicon.file_.data() || p.lineOffset >= lexicon.file_.length()) return false;
  const char* base = lexicon.file_.data() + p.lineOffset;
  size_t rem = lexicon.file_.length() - p.lineOffset;
  std::string_view slice(base, rem);
  size_t eol = slice.find('\n');
  if (eol != std::string_view::npos) slice = slice.substr(0, eol);
  if (!slice.empty() && slice.back() == '\r') slice.remove_suffix(1);
  size_t sp1 = slice.find(' ');
  if (sp1 == std::string_view::npos) return false;
  size_t sp2 = slice.find(' ', sp1 + 1);
  if (sp2 == std::string_view::npos) return false;
  readingOut.assign(slice.substr(0, sp1));
  rawOut.assign(slice.substr(sp1 + 1, sp2 - sp1 - 1));
  if (p.flags & kFlagMacro) {
    wordOut = lexicon.convertMacro(rawOut);
    if (wordOut == rawOut) return false;
  } else {
    wordOut = rawOut;
  }
  return true;
}

void TonelessIndex::collectPostings(uint32_t nodeIdx, const uint8_t* tones, size_t depth, bool ignoreTones,
                                    double penalty, bool isFuzzy, size_t maxWords, const Lexicon& lexicon,
                                    std::vector<MatchedWord>& out) const {
  if (nodeIdx >= nodes_.size()) return;
  const TrieNode& node = nodes_[nodeIdx];
  size_t added = 0;
  std::string reading, word, raw;
  for (uint32_t i = node.postingStart, end = node.postingStart + node.postingCount; i < end; i++) {
    const Posting& p = postings_[i];
    if (!ignoreTones && !MatchesTones(p.packedTones, tones, depth)) continue;
    if (!decodePosting(p, lexicon, reading, word, raw)) continue;
    bool isUser = (p.flags & kFlagUser) != 0;
    double sc = static_cast<double>(p.score) - penalty;
    out.push_back({std::move(word), std::move(raw), std::move(reading), sc, isUser, isFuzzy});
    if (++added >= maxWords) break;
  }
}

bool TonelessIndex::hasWordsForEdge(const SyllableEdge& edge, bool fuzzy, const Lexicon& /*lexicon*/,
                                    const UserChoices* userChoices) const {
  const SyllableTable& table = SyllableTable::Instance();
  auto nodeHas = [&](uint32_t nodeIdx, uint8_t tone) {
    if (!nodeIdx || nodeIdx >= nodes_.size()) return false;
    const TrieNode& node = nodes_[nodeIdx];
    for (uint32_t i = node.postingStart, end = node.postingStart + node.postingCount; i < end; i++) {
      if (tone == 0 || ((postings_[i].packedTones & 0xFu) == tone)) return true;
    }
    return false;
  };
  if (edge.isInitial) {
    for (uint8_t init : edge.initials) {
      auto [b, e] = findInitialRange(0, init);
      for (uint32_t k = b; k < e; k++) {
        if (nodeHas(edges_[k].target, edge.initialTone)) return true;
      }
      if (fuzzy) {
        for (uint8_t fi : table.fuzzyInitials(init)) {
          auto [fb, fe] = findInitialRange(0, fi);
          for (uint32_t k = fb; k < fe; k++) {
            if (nodeHas(edges_[k].target, edge.initialTone)) return true;
          }
        }
      }
    }
  } else {
    for (const auto& opt : edge.exact) {
      if (nodeHas(findChild(0, opt.sid), opt.tone)) return true;
      if (fuzzy) {
        for (SyllableId fsid : table.fuzzyNeighbors(opt.sid)) {
          if (nodeHas(findChild(0, fsid), opt.tone)) return true;
        }
      }
    }
  }
  if (userChoices && !edge.canonicalReading.empty() && !userChoices->newWordsFor(edge.canonicalReading).empty()) {
    return true;
  }
  return false;
}

std::vector<MatchedWord> TonelessIndex::lookupExactPath(const std::vector<const SyllableEdge*>& path, bool fuzzy,
                                                        bool ignoreTones, size_t maxWords, const Lexicon& lexicon,
                                                        const UserChoices* userChoices) const {
  std::vector<MatchedWord> found;
  if (path.empty() || path.size() > kMaxWordSyllables) return found;
  const SyllableTable& table = SyllableTable::Instance();
  uint8_t tones[kMaxWordSyllables]{};

  struct State {
    uint32_t node;
    bool usedFuzzy;
  };
  std::vector<State> cur{{0, false}};
  std::vector<State> next;
  constexpr size_t kMaxBranchStates = 256;

  for (size_t d = 0; d < path.size(); d++) {
    const SyllableEdge& edge = *path[d];
    next.clear();
    if (edge.isInitial) {
      tones[d] = edge.initialTone;
      for (const State& st : cur) {
        for (uint8_t init : edge.initials) {
          auto [b, e] = findInitialRange(st.node, init);
          for (uint32_t k = b; k < e && next.size() < kMaxBranchStates; k++) {
            next.push_back({edges_[k].target, st.usedFuzzy});
          }
          if (fuzzy) {
            for (uint8_t fi : table.fuzzyInitials(init)) {
              auto [fb, fe] = findInitialRange(st.node, fi);
              for (uint32_t k = fb; k < fe && next.size() < kMaxBranchStates; k++) {
                next.push_back({edges_[k].target, true});
              }
            }
          }
        }
      }
    } else {
      // All options in a non-initial edge share tone (except possibly mixed Gwoyeu, handled per option).
      tones[d] = edge.exact.empty() ? 0 : edge.exact[0].tone;
      for (const State& st : cur) {
        for (const auto& opt : edge.exact) {
          if (uint32_t target = findChild(st.node, opt.sid)) {
            if (next.size() < kMaxBranchStates) next.push_back({target, st.usedFuzzy});
          }
          if (fuzzy) {
            for (SyllableId fsid : table.fuzzyNeighbors(opt.sid)) {
              if (uint32_t target = findChild(st.node, fsid)) {
                if (next.size() < kMaxBranchStates) next.push_back({target, true});
              }
            }
          }
        }
      }
    }
    if (next.empty()) return found;
    cur.swap(next);
  }

  for (const State& st : cur) {
    collectPostings(st.node, tones, path.size(), ignoreTones, st.usedFuzzy ? kFuzzyPenalty : 0.0,
                    st.usedFuzzy, maxWords, lexicon, found);
  }

  // Merge learned new words from UserChoices.
  if (userChoices) {
    std::string canonical;
    for (size_t i = 0; i < path.size(); i++) {
      if (i > 0) canonical += '-';
      canonical += path[i]->canonicalReading;
    }
    for (const std::string& w : userChoices->newWordsFor(canonical)) {
      found.push_back({w, w, canonical, -1.0, false, false});
    }
  }

  // Sort best-first and deduplicate by word (keeping best score).
  std::stable_sort(found.begin(), found.end(), [](const MatchedWord& a, const MatchedWord& b) {
    if (a.isUser != b.isUser) return a.isUser > b.isUser;
    return a.score > b.score;
  });
  std::unordered_set<std::string> seen;
  std::erase_if(found, [&](const MatchedWord& m) { return !seen.insert(m.word).second; });
  if (found.size() > maxWords) found.resize(maxWords);
  return found;
}

std::vector<HarvestedSpan> TonelessIndex::harvestFrom(const SyllableDAG& dag, size_t startPos, size_t maxEnd,
                                                      bool fuzzy, size_t maxWordsPerSpan, const Lexicon& lexicon,
                                                      const UserChoices* userChoices) const {
  std::vector<HarvestedSpan> results;
  if (startPos >= dag.length || startPos >= maxEnd) return results;

  const SyllableTable& table = SyllableTable::Instance();
  constexpr size_t kMaxStatesPerDepth = 128;

  struct TrieState {
    uint32_t node;
    bool usedFuzzy;
  };

  std::vector<const SyllableEdge*> edgeStack;
  uint8_t toneStack[kMaxWordSyllables]{};

  auto dfs = [&](auto&& self, size_t pos, size_t depth, double penaltyAcc, const std::vector<TrieState>& states) -> void {
    if (pos >= dag.length || pos >= maxEnd || depth >= kMaxWordSyllables) return;
    for (const SyllableEdge& edge : dag.edgesFrom[pos]) {
      if (edge.to > maxEnd) continue;

      std::vector<TrieState> nextStates;
      nextStates.reserve(16);
      if (edge.isInitial) {
        toneStack[depth] = edge.initialTone;
        for (const TrieState& st : states) {
          for (uint8_t init : edge.initials) {
            auto [b, e] = findInitialRange(st.node, init);
            for (uint32_t k = b; k < e && nextStates.size() < kMaxStatesPerDepth; k++) {
              nextStates.push_back({edges_[k].target, st.usedFuzzy});
            }
            if (fuzzy) {
              for (uint8_t fi : table.fuzzyInitials(init)) {
                auto [fb, fe] = findInitialRange(st.node, fi);
                for (uint32_t k = fb; k < fe && nextStates.size() < kMaxStatesPerDepth; k++) {
                  nextStates.push_back({edges_[k].target, true});
                }
              }
            }
          }
        }
      } else {
        toneStack[depth] = edge.exact.empty() ? 0 : edge.exact[0].tone;
        for (const TrieState& st : states) {
          for (const auto& opt : edge.exact) {
            if (uint32_t target = findChild(st.node, opt.sid)) {
              if (nextStates.size() < kMaxStatesPerDepth) nextStates.push_back({target, st.usedFuzzy});
            }
            if (fuzzy) {
              for (SyllableId fsid : table.fuzzyNeighbors(opt.sid)) {
                if (uint32_t target = findChild(st.node, fsid)) {
                  if (nextStates.size() < kMaxStatesPerDepth) nextStates.push_back({target, true});
                }
              }
            }
          }
        }
      }

      if (nextStates.empty()) continue;

      edgeStack.push_back(&edge);
      double nextPenalty = penaltyAcc + edge.penalty;

      // Collect postings at this depth (if any state has postings).
      std::vector<MatchedWord> words;
      for (const TrieState& st : nextStates) {
        if (nodes_[st.node].postingCount > 0) {
          collectPostings(st.node, toneStack, depth + 1, /*ignoreTones=*/false,
                          st.usedFuzzy ? kFuzzyPenalty : 0.0, st.usedFuzzy, maxWordsPerSpan, lexicon, words);
        }
      }

      // Check learned new words from UserChoices.
      std::string canonical;
      for (size_t i = 0; i < edgeStack.size(); i++) {
        if (i > 0) canonical += '-';
        canonical += edgeStack[i]->canonicalReading;
      }
      if (userChoices) {
        for (const std::string& w : userChoices->newWordsFor(canonical)) {
          words.push_back({w, w, canonical, -1.0, false, false});
        }
      }

      if (!words.empty()) {
        std::stable_sort(words.begin(), words.end(), [](const MatchedWord& a, const MatchedWord& b) {
          if (a.isUser != b.isUser) return a.isUser > b.isUser;
          return a.score > b.score;
        });
        std::unordered_set<std::string> seen;
        std::erase_if(words, [&](const MatchedWord& m) { return !seen.insert(m.word).second; });
        if (words.size() > maxWordsPerSpan) words.resize(maxWordsPerSpan);

        HarvestedSpan span;
        span.from = startPos;
        span.to = edge.to;
        span.syllableCount = depth + 1;
        span.splitPenalty = nextPenalty;
        span.canonicalReading = std::move(canonical);
        span.syllableLetters.reserve(edgeStack.size());
        span.syllableEnds.reserve(edgeStack.size());
        for (const SyllableEdge* e : edgeStack) {
          span.syllableLetters.push_back(e->displaySpelling);
          span.syllableEnds.push_back(e->to);
        }
        span.words = std::move(words);
        results.push_back(std::move(span));
      }

      self(self, edge.to, depth + 1, nextPenalty, nextStates);
      edgeStack.pop_back();
    }
  };

  dfs(dfs, startPos, 0, 0.0, {{0, false}});
  return results;
}

std::string TonelessIndex::ownReading(const std::string& canonicalReading, const std::string& word,
                                      const Lexicon& lexicon) const {
  if (canonicalReading.empty() || word.empty()) return "";
  const SyllableTable& table = SyllableTable::Instance();

  // Parse '-' separated canonical syllables (e.g. "ㄅㄢ*-ㄍ**-ㄙ/ㄕ**" or "ㄋㄧ*-ㄏㄠ*").
  struct Part {
    std::vector<SyllableOption> exact;
    std::vector<uint8_t> initials;
    uint8_t initialTone = 0;
    bool isInitial = false;
  };
  std::vector<Part> parts;
  for (size_t s = 0;;) {
    size_t dash = canonicalReading.find('-', s);
    std::string piece = canonicalReading.substr(s, dash == std::string::npos ? std::string::npos : dash - s);
    if (piece.empty() || piece[0] == '_') return "";
    Part p;
    if (piece.ends_with(Reading::kInitialSuffix)) {
      p.isInitial = true;
      piece.resize(piece.size() - 2);
      for (size_t a = 0;;) {
        size_t bar = piece.find(Reading::kOr, a);
        std::string item = piece.substr(a, bar == std::string::npos ? std::string::npos : bar - a);
        if (uint8_t init = table.initialIdOf(item)) p.initials.push_back(init);
        if (bar == std::string::npos) break;
        a = bar + 1;
      }
    } else {
      bool anyTone = piece.back() == LatticeDecoder::kAnyTone;
      if (anyTone) piece.pop_back();
      auto [withoutTail, tailTone] = SyllableTable::SplitTone(piece);
      uint8_t tone = anyTone ? 0 : tailTone;
      std::string body(withoutTail);
      for (size_t a = 0;;) {
        size_t bar = body.find(Reading::kOr, a);
        std::string item = body.substr(a, bar == std::string::npos ? std::string::npos : bar - a);
        if (SyllableId sid = table.idOf(item)) p.exact.push_back({sid, tone});
        if (bar == std::string::npos) break;
        a = bar + 1;
      }
    }
    if (p.exact.empty() && p.initials.empty()) return "";
    parts.push_back(std::move(p));
    if (dash == std::string::npos) break;
    s = dash + 1;
  }
  if (parts.empty() || parts.size() > kMaxWordSyllables) return "";

  uint8_t tones[kMaxWordSyllables]{};
  std::vector<uint32_t> cur{0}, next;
  for (size_t d = 0; d < parts.size(); d++) {
    next.clear();
    const Part& p = parts[d];
    if (p.isInitial) {
      tones[d] = p.initialTone;
      for (uint32_t node : cur) {
        for (uint8_t init : p.initials) {
          auto [b, e] = findInitialRange(node, init);
          for (uint32_t k = b; k < e && next.size() < 256; k++) next.push_back(edges_[k].target);
        }
      }
    } else {
      tones[d] = p.exact[0].tone;
      for (uint32_t node : cur) {
        for (const auto& opt : p.exact) {
          if (uint32_t target = findChild(node, opt.sid)) next.push_back(target);
        }
      }
    }
    if (next.empty()) return "";
    cur.swap(next);
  }

  std::string bestReading;
  double bestScore = -std::numeric_limits<double>::infinity();
  std::string reading, decodedWord, raw;
  for (uint32_t nodeIdx : cur) {
    const TrieNode& node = nodes_[nodeIdx];
    for (uint32_t i = node.postingStart, end = node.postingStart + node.postingCount; i < end; i++) {
      const Posting& p = postings_[i];
      if (!MatchesTones(p.packedTones, tones, parts.size())) continue;
      if (!decodePosting(p, lexicon, reading, decodedWord, raw)) continue;
      if (decodedWord == word && static_cast<double>(p.score) > bestScore) {
        bestScore = static_cast<double>(p.score);
        bestReading = reading;
      }
    }
  }
  return bestReading;
}

}  // namespace ProjectKey
