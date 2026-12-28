#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "controller/ReviewCandidates.h"
#include "controller/ReviewTarget.h"
#include "model/InputMacro.h"

namespace ProjectKey {

// A correction is provisional until the host acknowledges the replacement.
class CommitReview {
 public:
  using Clock = std::chrono::steady_clock;
  using Action = ReviewCandidates::Action;
  static constexpr int kOpenSeconds = 10;  // after the commit, that it can be opened

  CommitReview(std::string original, std::string sent, std::string previous, std::vector<Segment> segments,
               Clock::time_point now = Clock::now())
      : original_(std::move(original)), sent_(std::move(sent)), previous_(std::move(previous)),
        segments_(std::move(segments)), expires_(now + std::chrono::seconds(kOpenSeconds)) {}

  bool expired(Clock::time_point now) const { return now >= expires_; }
  const std::string& sent() const { return sent_; }
  bool showing() const { return !choices_.empty(); }

  template <typename Lookup>
  Action handle(const KeyEvent& event, Lookup lookup) {
    pending_.reset();
    if (!showing()) {
      if (!event.shift || event.key != Key::kBackspace) return Action::PassThrough;
      targets_ = FindReviewTargets(original_, sent_, segments_);
      index_ = targets_.size();
      return moveTarget(false, lookup);
    }
    if (event.control) {
      if (event.shift || event.alt || event.win || (event.key != Key::kLeft && event.key != Key::kRight))
        return Action::PassThrough;
      return moveTarget(event.key == Key::kRight, lookup);
    }
    auto action = choices_.handle(event);
    if (action == Action::Confirm) {
      pending_ = sent_;
      pending_->replace(targets_[index_].sentStart, targets_[index_].length, choices_.selected());
    }
    return action;
  }

  PanelContent panel() const { return choices_.panel(sent_, targets_[index_].sentStart, targets_[index_].length); }
  const std::string& replacement() const { return pending_.value(); }
  // Where in sent() the word being reselected starts.
  size_t start() const { return targets_[index_].sentStart; }

  struct Result {
    std::string learningText;
    std::string previous;
    std::optional<std::string> corrected;
  };

  Result finish(bool applied) && {
    auto pending = std::exchange(pending_, std::nullopt);
    auto original = std::exchange(original_, {});
    auto segments = std::exchange(segments_, {});
    if (!applied || !pending) return {learningText(original, segments), {}, std::nullopt};
    original.replace(targets_[index_].rawStart, targets_[index_].length, choices_.selected());
    if (targets_[index_].segmentIndex < segments.size()) {
      segments[targets_[index_].segmentIndex].text = choices_.selected();
      segments[targets_[index_].segmentIndex].macro = choices_.selectedMacro();
    }
    return {learningText(original, segments), std::move(previous_), std::move(pending)};
  }

 private:
  static std::string learningText(const std::string& fallback, const std::vector<Segment>& segments) {
    if (segments.empty()) return fallback;
    std::string text;
    for (const Segment& segment : segments) text += segment.macro ? " " : segment.text;
    return text;
  }

  // Only replace the visible choices once a different word has alternatives.
  template <typename Lookup>
  Action moveTarget(bool forward, Lookup& lookup) {
    size_t i = index_;
    while (forward ? i + 1 < targets_.size() : i > 0) {
      if (forward) ++i;
      else --i;
      const auto& target = targets_[i];
      const auto word = original_.substr(target.rawStart, target.length);
      ReviewCandidates next;
      for (const auto& unigram : lookup(target.reading)) {
        bool macro = false;
        if constexpr (requires { unigram.rawValue(); }) macro = IsMacro(unigram.rawValue());
        next.add(unigram.value(), word, macro);
        if (next.full()) break;
      }
      if (next.empty()) continue;
      choices_ = std::move(next);
      index_ = i;
      return Action::Update;
    }
    return showing() ? Action::Ignore : Action::PassThrough;
  }

  std::string original_, sent_, previous_;
  std::vector<Segment> segments_;
  Clock::time_point expires_;
  std::vector<ReviewTarget> targets_;
  size_t index_ = 0;
  ReviewCandidates choices_;
  std::optional<std::string> pending_;
};

}  // namespace ProjectKey
