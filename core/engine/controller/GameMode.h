// 遊戲模式 (Setting::kGameMode): in a game the input method takes no key until the player chats, as if an English
// keyboard were in use. Right Shift opens and closes the chat; the key pressed just before it is remembered as one of
// the game's own, which open it from then on, and Enter or Escape reaching the game closes it. A game that hides the
// pointer in play shows it with its chat: the key that brought it out is remembered too, and hidden again it closes the chat.
#pragma once

#include <chrono>
#include <string>
#include <vector>

#include "common/Client.h"
#include "common/GameApps.h"
#include "common/Settings.h"

namespace ProjectKey {

class GameMode {
 public:
  using Clock = std::chrono::steady_clock;

  // detected: the platform takes the app for a game (where it is installed, say).
  void setApp(const std::string& app, bool detected);
  // Reads the settings again. managesKeyboard: the app has itself taken the input method away between its fields,
  // so it is there only to be typed with.
  void refresh(const Settings& settings, bool managesKeyboard);
  // Whether the mode is on in an app not listed before, which it then is.
  bool firstTime(Settings& settings);
  // The input menu's: on or off in this app from now on.
  void toggle(Settings& settings);

  GameState state() const { return !offered_ ? GameState::kNotOffered : !on_ ? GameState::kOff : chatting_ ? GameState::kChatting : GameState::kSuspended; }
  bool suspended() const { return state() == GameState::kSuspended; }
  bool chatting() const { return state() == GameState::kChatting; }

  // A key pressed while suspended, which the game gets: whether it opens the chat.
  bool opensChat(const KeyEvent& event, bool pointerHidden, Clock::time_point now);
  // Whether the key before this one opened a chat this one types in, by the pointer it brought out. Only until one of
  // the game's keys is known.
  bool openedChat(const KeyEvent& event, bool pointerHidden) const;
  // Whether the game is played again without the chat having been closed, by the pointer: asked at each key while chatting.
  bool leftChat(bool pointerHidden);
  // Whether a key the game got while chatting sends or closes the chat.
  static bool ClosesChat(const KeyEvent& event);
  void startChat(Settings& settings, bool byKey, Clock::time_point now);
  // Whether its key has only now opened the chat: right Shift after it is then the habit of opening it.
  bool justOpenedByKey(Clock::time_point now) const;
  // The game opens the chat itself: the last key may only have been one in its menus, so it is not remembered.
  void forgetPressed() { pressed_.clear(); }
  // wrongKey: closed by hand; a key that had opened it is not the chat's, and is forgotten.
  void endChat(Settings& settings, bool wrongKey);

 private:
  void saveKeys(Settings& settings) const;

  std::string app_;
  bool detected_ = false, managesKeyboard_ = false;
  bool offered_ = false, on_ = false, chatting_ = false;
  std::string openedBy_;     // the key that opened the chat; empty when the user did
  bool hidden_ = false;      // the pointer, as the last key before the chat was pressed
  bool shown_ = false;       // it has been seen since the chat opened
  std::vector<std::string> chatKeys_, otherKeys_;  // GameApp's
  std::string pressed_;      // the last key, as GameApp lists it
  Clock::time_point pressedAt_;
};

}  // namespace ProjectKey