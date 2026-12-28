#include "controller/GameMode.h"

#include <algorithm>
#include <cctype>
#include <utility>

#include "controller/Typing.h"

namespace ProjectKey {

namespace {

// How long after a key right Shift still takes it for the one that opened the chat.
constexpr std::chrono::seconds kChatKeyLimit{2};

bool Plain(const KeyEvent& event) {
  return event.physicalKey && !event.repeat && !event.control && !event.alt && !event.win && !event.shift;
}

// The key as GameApp lists it; empty for one it cannot, the comma between them among those.
std::string KeyName(const KeyEvent& event) {
  if (!Plain(event)) return {};
  if (event.key == Key::kReturn) return "Enter";
  const auto character = static_cast<unsigned char>(SingleCharacter(event));
  if (!std::isgraph(character) || character == ',') return {};
  return std::string(1, static_cast<char>(std::toupper(character)));
}

// The keys most games open their chat with. Any other may be one to play with, so only the user says it opens a chat.
bool MayOpenChat(const std::string& key) {
  return key == "Enter" || key == "T" || key == "Y" || key == "/";
}

// The app's entry, added when it has none.
template <typename Change>
void ChangeApp(Settings& settings, const std::string& name, Change change) {
  std::vector<GameApp> apps = ReadGameApps(settings.gameApps());
  auto app = std::ranges::find(apps, name, &GameApp::name);
  if (app == apps.end()) app = apps.insert(app, GameApp{name, std::nullopt, {}, {}});
  change(*app);
  settings.setGameApps(WriteGameApps(apps));
}

}  // namespace

void GameMode::setApp(const std::string& app, bool detected) {
  app_ = app.find_first_of("\t\r\n") == std::string::npos ? app : std::string{};  // GameApps.h's separators
  detected_ = detected;
}

void GameMode::refresh(const Settings& settings, bool managesKeyboard) {
  managesKeyboard_ = managesKeyboard;
  offered_ = settings.flag(Setting::kGameMode) && !app_.empty();
  const std::vector<GameApp> apps = offered_ ? ReadGameApps(settings.gameApps()) : std::vector<GameApp>{};
  const auto app = std::ranges::find(apps, app_, &GameApp::name);
  const bool known = app != apps.end();
  on_ = offered_ && (known ? app->on : std::nullopt).value_or(detected_ && !managesKeyboard_);
  chatKeys_ = known ? app->chatKeys : std::vector<std::string>{};
  otherKeys_ = known ? app->otherKeys : std::vector<std::string>{};
  chatting_ = chatting_ && on_;
}

bool GameMode::firstTime(Settings& settings) {
  if (!on_ || std::ranges::count(ReadGameApps(settings.gameApps()), app_, &GameApp::name)) return false;
  ChangeApp(settings, app_, [](GameApp&) {});
  return true;
}

void GameMode::toggle(Settings& settings) {
  if (!offered_) return;
  ChangeApp(settings, app_, [on = !on_](GameApp& app) { app.on = on; });
  refresh(settings, managesKeyboard_);
}

bool GameMode::opensChat(const KeyEvent& event, bool pointerHidden, Clock::time_point now) {
  if (!event.physicalKey || event.repeat) return false;
  pressed_ = KeyName(event);
  pressedAt_ = now;
  hidden_ = pointerHidden;
  return std::ranges::count(chatKeys_, pressed_) > 0;
}

bool GameMode::openedChat(const KeyEvent& event, bool pointerHidden) const {
  const bool types = event.physicalKey && !event.repeat && !event.control && !event.alt && !event.win && SingleCharacter(event);
  // / opens the chat for a command, which is typed in English.
  return types && hidden_ && !pointerHidden && chatKeys_.empty() && MayOpenChat(pressed_) && pressed_ != "/" &&
         !std::ranges::count(otherKeys_, pressed_);
}

bool GameMode::leftChat(bool pointerHidden) {
  shown_ = shown_ || !pointerHidden;
  return hidden_ && shown_ && pointerHidden;
}

bool GameMode::ClosesChat(const KeyEvent& event) {
  return Plain(event) && (event.key == Key::kReturn || event.key == Key::kEscape);
}

void GameMode::startChat(Settings& settings, bool byKey, Clock::time_point now) {
  chatting_ = true;
  openedBy_ = byKey ? pressed_ : std::string{};
  shown_ = byKey && chatKeys_.empty();  // openedChat, which went by it
  // Beside another key / is for commands, though one may hold a word of Chinese.
  const bool chats = MayOpenChat(pressed_) && (pressed_ != "/" || chatKeys_.empty());
  if (chats && !std::ranges::count(chatKeys_, pressed_) && (byKey || now - pressedAt_ <= kChatKeyLimit)) {
    chatKeys_.push_back(pressed_);
    std::erase(otherKeys_, pressed_);
    saveKeys(settings);
  }
  pressed_.clear();
}

bool GameMode::justOpenedByKey(Clock::time_point now) const {
  return chatting_ && !openedBy_.empty() && now - pressedAt_ <= kChatKeyLimit;
}

void GameMode::endChat(Settings& settings, bool wrongKey) {
  chatting_ = false;
  if (!wrongKey || !std::erase(chatKeys_, openedBy_)) return;
  otherKeys_.push_back(openedBy_);
  saveKeys(settings);
}

void GameMode::saveKeys(Settings& settings) const {
  ChangeApp(settings, app_, [&](GameApp& app) {
    app.chatKeys = chatKeys_;
    app.otherKeys = otherKeys_;
  });
}

}  // namespace ProjectKey