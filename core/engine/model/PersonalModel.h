// What the user typed, learned on the device: counts of the character triples in the
// Han text they committed, which move the character model's probabilities toward the
// user's own phrasing. Kept in one local file of counts, never the sentences themselves.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "model/PersonalCounts.h"

namespace ProjectKey {

class PersonalModel {
 public:
  // Counts every run of Han characters in text, its start and end included (CharModel::kBoundary).
  void learn(const std::string& text);
  // Adds counts() of another model, as if what it learned had been typed here.
  void merge(const std::vector<std::pair<std::string, uint32_t>>& counts);
  void clear();
  bool empty() const { return triples_.empty(); }
  // `base`, P(next | first, second) without what the user typed, moved toward how often the
  // user typed next after second, then after first second: each the more, the more often the
  // user typed that context.
  double blend(double base, uint32_t first, uint32_t second, uint32_t next) const;
  // Changes whenever the counts do, so scores kept elsewhere can be dropped.
  uint64_t version() const {
    std::lock_guard<std::mutex> lock(countsMutex_);
    return version_;
  }

  // One "count<TAB>three characters" line per triple, '^' for the boundary, after a "#<TAB>number"
  // line of the triples learned since the last halving. A missing file loads as empty; unreadable
  // lines, such as that first one to a version from before it, are skipped.
  bool load(const std::string& path);
  // Written to a temporary file and renamed over the old one; missing folders are made.
  bool save(const std::string& path) const;

  // Each triple as the file writes it, '^' for the boundary, with its count; the most counted first.
  std::vector<std::pair<std::string, uint32_t>> counts() const;
  // Drops the triples written as in counts(); false when none was there.
  bool forget(const std::vector<std::string>& triples);

  // How many times the user typed a context before what they typed after it counts as much
  // as the model. Tuned on held-out personal text against everyday text by others
  // (tools/corpus-evaluator/results/2026-11-06-sources.md): lower learns faster but costs
  // more on text unlike the user's.
  static constexpr double kConfidence = 32;
  // Above this many triples, the ones typed once are dropped.
  static constexpr size_t kMaxTriples = 200000;
  // Every count is halved, and the ones left at zero dropped, each time this many triples have
  // been learned since the last time, so what the user stopped typing fades. Counted in what is
  // typed, not in time, so a pause does not fade anything (as RIME and libchewing count their
  // updates). Roughly a month of typing; a judgment, not tuned.
  static constexpr uint64_t kHalfLife = 100000;

 private:
  // Commits may learn while a cancelled worker finishes a blend. Other edits require an idle worker.
  mutable std::mutex countsMutex_;
  void add(uint64_t triple, uint32_t count);
  void rebuild(uint32_t divisor = 1, uint32_t minimum = 0);
  void halve();
  void fade(uint64_t learned);  // after adding that many triples

  PersonalCounts<uint64_t> triples_;   // a << 42 | b << 21 | c
  PersonalCounts<uint64_t> pairs_;     // b << 21 | c, over every a
  PersonalCounts<uint64_t> contexts_;  // a << 21 | b, over every c
  PersonalCounts<uint32_t> singles_;   // b, over every b c
  uint64_t version_ = 0;
  uint64_t sinceHalving_ = 0;  // triples learned since the counts were last halved; saved with them
};

}  // namespace ProjectKey
