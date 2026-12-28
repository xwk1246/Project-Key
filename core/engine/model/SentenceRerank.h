// Lets the sentence model choose between the paths of a walk, the joins of their differences and the words the walk
// left out. Internal to LatticeDecoder.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "model/LatticeWalk.h"

namespace ProjectKey {

// The token of text[i], which the sentence model does not know. Its training text ends a sentence at digits
// (tools/lm-trainer/prepare.py), so a run of them ends one and its last digit, with text after it, starts the
// next; still a token for each character, as positions in the text are positions in the tokens.
uint32_t UnreadToken(std::u32string_view text, size_t i);

// Where the tokens before the caret start, of the `prefix` there are, for `text` more to fit the model's `context`.
size_t PrefixStart(size_t prefix, size_t text, int context);

class LatticeDecoder::Rerank {
 public:
  // `prefix`: the tokens before the caret.
  Rerank(LatticeDecoder& decoder, Walk& walk, const std::vector<uint32_t>& prefix);

  // Sets the walk's path to the one the model prefers. What a close alternative differs in is marked in `doubtful`,
  // by unit, unless it is empty, and listed in `alternatives`.
  void run(std::vector<bool>& doubtful, std::vector<SentenceAlternative>& alternatives);

 private:
  using Path = std::vector<int>;  // indices in Walk::choices()
  using Tokens = std::vector<uint32_t>;
  struct CandidatePath {
    double adjusted;  // the walk's score, with what the rerank holds against it
    Path indices;
    std::u32string text;
  };
  // Paths the model has yet to score, with their tokens.
  struct Trials {
    std::vector<CandidatePath> paths;
    std::vector<Tokens> tokens;
  };
  struct ProtectedSpan {
    size_t start, length;
    std::string value;
  };
  // A word in place of the one at `place` of the best path: a choice of the walk's, or -1 for one it left out.
  struct Proposal {
    double gain;  // infinite for a function word, tried whatever the model says of it
    size_t place;
    int choice;
    std::string value;
    double score;
  };
  // Where two paths differ: walked_[walkedFrom, walkedTo) against current[currentFrom, currentTo).
  struct Difference {
    size_t walkedFrom, walkedTo, currentFrom, currentTo;
  };

  const Walk::Choice& choice(int index) const { return walk_.choices()[index]; }

  // The walk backwards: what is left to score after each word, in each state it was reached in.
  void scoreRemainders();
  // The best path through every word of the walk, best first.
  std::vector<std::pair<double, Path>> pathsThroughWords();
  void protectSettledWords();
  bool honorsProtected(const Path& path) const;
  void gatherPaths();

  double adjustedWalk(double walkScore, const Path& path) const;
  double walkScoreOf(const Path& path) const;
  double rareSwaps(const Path& path) const;
  std::u32string textOf(const Path& path) const;
  std::optional<Tokens> encode(std::u32string_view text) const;
  void addPrefix(Tokens& tokens) const;

  // Scores the walk's best paths. False when there is nothing for the model to choose.
  bool scorePaths();
  // Scores the trials and keeps the best if it beats the best so far by `margin`, which it then becomes.
  bool acceptBest(Trials& trials, double margin);
  void prune(Trials& trials, double margin) const;

  void joinDifferences();
  std::vector<Difference> differences(const Path& current) const;
  void addJoin(Trials& trials, Path joined) const;

  void tryProposals();
  void applyBidirectional();
  bool applyLocalSpanBidirectional(const SentenceModel& bidir, const std::vector<size_t>& allCands,
                                   const std::vector<uint32_t>& leftPrefix);
  std::vector<Proposal> proposals(const Path& current, const Tokens& currentTokens);
  // The try that proposal makes; false when it only reads a path already scored, which may become the best.
  void addTry(Trials& trials, const Proposal& proposal, const Path& current, size_t& functionBest);
  void limitTries(Trials& trials, const Tokens& currentTokens) const;

  bool weakReplacement() const;
  void markAlternatives(size_t chosen, std::vector<bool>& doubtful, std::vector<SentenceAlternative>& alternatives) const;
  std::vector<uint32_t> unitMarks(const Path& path) const;

  LatticeDecoder& decoder_;
  Walk& walk_;
  const SentenceModel& sentences_;
  const Tokens& prefix_;
  const double weight_;
  std::vector<std::vector<int>> startingAt_;
  std::vector<int> longWordAt_;  // the walk's words of three units or more, by where they start

  // For each word and the state it was reached in, the best score to the end and the word that follows.
  std::vector<int> slot_;
  std::vector<std::vector<double>> rest_;
  std::vector<std::vector<int>> following_;
  std::vector<double> throughTotal_;

  std::vector<ProtectedSpan> protectedSpans_;
  std::unordered_set<uint32_t> unread_;  // characters of the walk the model does not know
  std::vector<CandidatePath> uniquePaths_;
  std::unordered_map<std::u32string, size_t> seenText_;

  // The paths the model scored: their indices in uniquePaths_, its scores, and those with the walk's.
  std::vector<size_t> scored_;
  std::vector<double> lm_;
  std::vector<double> fused_;
  std::vector<bool> runnerUp_;  // retained below unidirectional margin; only bidirectional preference may promote it
  size_t best_ = 0;
  size_t walkScored_ = 0;  // the walk's own, whose words and tokens are kept too
  Path walked_;
  Tokens walkedTokens_;
  size_t prefixFrom_ = 0;
  size_t longest_ = 0;
  bool skipModel_ = false;  // the walk leads by so much that only function words are tried
};

}  // namespace ProjectKey
