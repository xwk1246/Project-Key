// State machine for the keyboard-style symbol table (#257), owned by Controller.
#pragma once

#include <algorithm>
#include <memory>
#include <string>

#include "common/Client.h"
#include "common/SymbolKeyboard.h"

namespace ProjectKey {

class SymbolKeyboardController {
 public:
  enum class Action { Update, Close, Commit, CommitAndStay, Beep, PassThrough };

  explicit SymbolKeyboardController(std::shared_ptr<const SymbolTable> table)
      : table_(std::move(table)) {
    if (!table_ || table_->pages.empty()) {
      table_ = std::make_shared<SymbolTable>(DefaultSymbolTable());
    }
  }

  Action handle(const KeyEvent& event, std::string& committed) {
    committed.clear();
    if (event.key == Key::kEscape || (event.key == Key::kBackspace && !event.control && !event.alt && !event.win)) {
      return Action::Close;
    }
    if (event.control || event.alt || event.win || event.dead) {
      return Action::PassThrough;
    }
    switch (event.key) {
      case Key::kTab:
      case Key::kPageDown:
      case Key::kPageUp: {
        const int count = static_cast<int>(table_->pages.size());
        if (count > 1) {
          bool back = event.key == Key::kPageUp || (event.key == Key::kTab && event.shift);
          activeTab_ = (activeTab_ + (back ? count - 1 : 1)) % count;
        }
        return Action::Update;
      }
      case Key::kLeft:
      case Key::kRight:
      case Key::kUp:
      case Key::kDown:
        selectedSlot_ = MoveSymbolSlot(selectedSlot_, event.key);
        return Action::Update;
      case Key::kHome:
        selectedSlot_ = 0;
        return Action::Update;
      case Key::kEnd:
        selectedSlot_ = kSymbolSlotCount - 1;
        return Action::Update;
      case Key::kReturn:
        return commitSlot(selectedSlot_, committed);
      case Key::kSpace:
        if (event.shift) return Action::PassThrough;
        return commitSlot(selectedSlot_, committed);
      case Key::kCharacter: {
        int slot = SymbolSlotFromEvent(event);
        if (slot < 0) return Action::Beep;
        selectedSlot_ = slot;
        return commitSlot(slot, committed);
      }
      default:
        return Action::Beep;
    }
  }

  Action clickTab(int tab) {
    if (tab < 0 || tab >= static_cast<int>(table_->pages.size())) return Action::Update;
    activeTab_ = tab;
    return Action::Update;
  }

  Action clickSlot(int slot, std::string& committed) {
    committed.clear();
    if (slot < 0 || slot >= kSymbolSlotCount) return Action::Beep;
    selectedSlot_ = slot;
    return commitSlot(slot, committed);
  }

  Action togglePin() {
    pinned_ = !pinned_;
    return Action::Update;
  }

  Action nextTab(bool backwards = false) {
    const int count = static_cast<int>(table_->pages.size());
    if (count > 1) activeTab_ = (activeTab_ + (backwards ? count - 1 : 1)) % count;
    return Action::Update;
  }

  Action confirmSelected(std::string& committed) {
    committed.clear();
    return commitSlot(selectedSlot_, committed);
  }

  SymbolKeyboardView view() const {
    SymbolKeyboardView v;
    v.tabs.reserve(table_->pages.size());
    for (const auto& page : table_->pages) v.tabs.push_back(page.name);
    v.activeTab = std::clamp(activeTab_, 0, static_cast<int>(table_->pages.size()) - 1);
    v.symbols = table_->pages[v.activeTab].symbols;
    v.selectedSlot = selectedSlot_;
    v.pinned = pinned_;
    return v;
  }

 private:
  Action commitSlot(int slot, std::string& committed) const {
    if (slot < 0 || slot >= kSymbolSlotCount) return Action::Beep;
    const auto& sym = table_->pages[activeTab_].symbols[slot];
    if (sym.empty()) return Action::Beep;
    committed = sym;
    return pinned_ ? Action::CommitAndStay : Action::Commit;
  }

  std::shared_ptr<const SymbolTable> table_;
  int activeTab_ = 0;
  int selectedSlot_ = 1;  // starts at '1', matching reference screenshots
  bool pinned_ = false;
};

}  // namespace ProjectKey
