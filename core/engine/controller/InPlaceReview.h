#pragma once

#include <cstddef>
#include <string>
#include <utility>

#include "common/Settings.h"
#include "common/Utf8.h"
#include "controller/Controller.h"

namespace ProjectKey {

// Reselecting a word of the Zhuyin sentence just sent (Setting::kZhuyinReconversion), for a front end whose
// Client itself reads and replaces the text before the caret: it stands between the front end's keys and clicks
// and the Controller. The Windows text service has an anchor of its own in the document instead.
class InPlaceReview {
 public:
  InPlaceReview(Controller& controller, Client& client, const Settings& settings)
      : controller_(controller), client_(client), settings_(settings) {}

  // A key press; true when the input method takes it, as Controller::handleKey.
  bool handleKey(const KeyEvent& event) {
    if (take(event)) return true;
    return on() ? controller_.handleReviewableCommit(event) : controller_.handleKey(event);
  }
  // A button's key, which only the review may take: it ends when it does not.
  void press(const KeyEvent& event) {
    if (!take(event)) controller_.finishReview(false);
  }
  void open() { press(Shortcut()); }
  // A click on the candidate window, as Controller::clickCandidate.
  void clickCandidate(int row, int index) {
    if (!controller_.reviewing()) {
      controller_.finishReview(false);
      controller_.clickCandidate(row, index);
    } else if (row == 0 && index >= 0 && index < 9) {
      KeyEvent digit;
      digit.characters = static_cast<char>('1' + index);
      press(digit);
    }
  }
  // A touch screen's pick, as Controller::chooseAndCommit.
  void chooseAndCommit(int index) {
    on() ? controller_.chooseReviewableCommit(index) : controller_.chooseAndCommit(index);
  }

 private:
  bool on() const { return settings_.flag(Setting::kZhuyinReconversion); }

  static KeyEvent Shortcut() {
    KeyEvent event;
    event.key = Key::kBackspace;
    event.shift = true;
    return event;
  }

  bool take(KeyEvent event) {
    const bool shortcut = event.key == Key::kBackspace && event.shift && !event.control && !event.alt && !event.win;
    if (controller_.reviewing()) {
      if (shortcut) {  // held down or again, it must not go on to delete the text
        controller_.handleOtherModifier();  // nor its Shift to switch modes
        return true;
      }
#ifdef __APPLE__
      // Control with an arrow is for Spaces; Option moves by word.
      if (event.alt && (event.key == Key::kLeft || event.key == Key::kRight)) std::swap(event.alt, event.control);
#endif
    } else if (!shortcut || !on()) {
      return false;
    }
    // Copied: the review is over by the time the text is replaced.
    const std::string sent = controller_.reviewText();
    // shortcut: a sentence longer than the front end reads back is not offered; have it read more if long ones
    // matter. Nor is the same sentence elsewhere told apart; compare caret positions if that matters.
    if (sent.empty() || !client_.knowsTextBeforeCaret() || client_.hasSelection() ||
        !client_.textBeforeCaret().ends_with(sent)) return false;
    std::string replacement;
    if (!controller_.reviewKey(event, replacement)) return false;
    if (!replacement.empty()) replace(sent, replacement);
    return true;
  }

  // Only from the word changed on, up to the caret; a whole word, as part of an emoji cannot be deleted on iOS.
  void replace(const std::string& sent, const std::string& replacement) {
    const size_t start = controller_.reviewStart();
    Composition composition;
    composition.text = replacement.substr(start);
    composition.caret = Utf16Length(composition.text);
    composition.replaceBefore = Utf16Length(sent.substr(start));
    // Before the text is sent: the app can end the session while it receives it, which would drop the correction.
    controller_.finishReview(true);
    client_.setComposition(composition);
    client_.insertText(composition.text);
  }

  Controller& controller_;
  Client& client_;
  const Settings& settings_;
};

}  // namespace ProjectKey
