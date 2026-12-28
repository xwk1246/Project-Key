#pragma once

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/Client.h"

namespace ProjectKey {

class PhraseLookup {
 public:
  using Index = std::unordered_map<std::string, std::vector<std::string>>;
  enum class Action { Update, Cancel, PassThrough, Commit, NoMatch };

  explicit PhraseLookup(Index index) : index_(std::move(index)) {}

  Action handle(const KeyEvent& event) {
    if (event.key == Key::kEscape) return Action::Cancel;
    if (event.control || event.alt || event.win || event.dead) return Action::PassThrough;
    switch (event.key) {
      case Key::kBackspace:
        if (keys_.empty()) return Action::Cancel;
        keys_.pop_back();
        selection_ = 0;
        break;
      case Key::kCharacter: {
        if (event.characters.size() != 1) return Action::PassThrough;
        char ch = event.characters.front();
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch < 'a' || ch > 'z') return Action::PassThrough;
        if (keys_.size() < 64) keys_ += ch;
        selection_ = 0;
        break;
      }
      case Key::kTab:
        if (auto count = matches().size()) selection_ = (selection_ + 1) % count;
        break;
      case Key::kReturn:
      case Key::kSpace:
        return matches().empty() ? Action::NoMatch : Action::Commit;
      default:
        return Action::PassThrough;
    }
    return Action::Update;
  }

  bool empty() const { return keys_.empty(); }

  std::string selected() const { return matches().at(selection_); }

  std::string markedText() const {
    std::string marked = "詞庫 " + keys_;
    const auto& words = matches();
    if (!words.empty()) marked += "  " + words[selection_];
    if (words.size() > 1) marked += "  " + std::to_string(selection_ + 1) + "/" + std::to_string(words.size());
    return marked;
  }

 private:
  const std::vector<std::string>& matches() const {
    static const std::vector<std::string> empty;
    auto it = index_.find(keys_);
    return it == index_.end() ? empty : it->second;
  }

  Index index_;
  std::string keys_;
  size_t selection_ = 0;
};

}  // namespace ProjectKey
