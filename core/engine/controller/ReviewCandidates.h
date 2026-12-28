#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/Client.h"

namespace ProjectKey {

// Candidate order follows the language model. Number keys address the visible page.
class ReviewCandidates {
 public:
  enum class Action { Update, Cancel, Confirm, Ignore, PassThrough };

  bool empty() const { return words_.empty(); }
  const std::string& selected() const { return words_.at(selection_); }
  bool selectedMacro() const { return macros_.at(selection_) != 0; }

  void add(const std::string& word, const std::string& original, bool macro = false) {
    if (full() || word.empty() || word.size() > kMaxWordBytes || word == original ||
        std::find(words_.begin(), words_.end(), word) != words_.end()) return;
    words_.push_back(word);
    macros_.push_back(static_cast<uint8_t>(macro));
  }

  bool full() const { return words_.size() == kMaxChoices; }

  Action handle(const KeyEvent& event) {
    if (empty()) return Action::PassThrough;
    switch (event.key) {
      case Key::kEscape: return Action::Cancel;
      case Key::kLeft:
      case Key::kUp:
        selection_ = (selection_ + words_.size() - 1) % words_.size();
        return Action::Update;
      case Key::kRight:
      case Key::kDown:
        selection_ = (selection_ + 1) % words_.size();
        return Action::Update;
      case Key::kPageUp:
        selection_ = pageStart() ? pageStart() - width_ : (words_.size() - 1) / width_ * width_;
        return Action::Update;
      case Key::kPageDown:
        selection_ = pageStart() + width_ < words_.size() ? pageStart() + width_ : 0;
        return Action::Update;
      case Key::kReturn: return Action::Confirm;
      case Key::kCharacter: {
        if (event.characters.size() != 1) return Action::PassThrough;
        auto offset = labels_.find(event.characters.front());
        if (offset == std::string_view::npos) return Action::PassThrough;
        if (pageStart() + offset >= words_.size()) return Action::Ignore;
        selection_ = pageStart() + offset;
        return Action::Confirm;
      }
      default: return Action::PassThrough;
    }
  }

  PanelContent panel(const std::string& sent, size_t start, size_t length) const {
    PanelContent panel;
    panel.showsProof = true;
    panel.segments = {sent.substr(0, start), selected(), sent.substr(start + length)};
    panel.doubtful = {false, false, false};
    panel.activeSegment = 1;
    const auto first = pageStart();
    const auto last = std::min(first + width_, words_.size());
    panel.rows.emplace_back(words_.begin() + static_cast<std::ptrdiff_t>(first),
                            words_.begin() + static_cast<std::ptrdiff_t>(last));
    panel.selection = static_cast<int>(selection_ % width_);
    panel.labels = labels_;
    if (words_.size() > width_)
      panel.pageLabel = std::to_string(first / width_ + 1) + "/" + std::to_string((words_.size() + width_ - 1) / width_);
    return panel;
  }

 private:
  static constexpr size_t kMaxChoices = 60;
  static constexpr size_t kMaxWordBytes = 256;
  static constexpr std::string_view labels_ = "123456";
  static constexpr size_t width_ = labels_.size();
  size_t pageStart() const { return selection_ / width_ * width_; }

  std::vector<std::string> words_;
  std::vector<uint8_t> macros_;
  size_t selection_ = 0;
};

}  // namespace ProjectKey
