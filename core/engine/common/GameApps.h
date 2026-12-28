// The apps 遊戲模式 (Setting::kGameMode) knows: what the settings store, and what the menus show of it.
#pragma once

#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace ProjectKey {

inline constexpr char kGameApps[] = "GameApps";

struct GameApp {
  std::string name;        // as Controller::setApp has it
  std::optional<bool> on;  // the user's choice in the input menu; none: on where the platform takes the app for a game
  std::vector<std::string> chatKeys;   // the keys that open its chats ("Enter", "T"), once seen or as set
  std::vector<std::string> otherKeys;  // those taken for one that the user closed by hand; not guessed again
};

// What an app's input menu shows of 遊戲模式.
enum class GameState : unsigned char {
  kNotOffered,
  kOff,
  kSuspended,  // in a game: the input method takes no key, as an English keyboard
  kChatting,   // in a game's chat: it types as anywhere
};

// Stored as text under kGameApps, one app a line: its name, on, off or auto, its chat keys and, when there are any, its
// other keys, with tabs between and commas between keys.
inline std::vector<GameApp> ReadGameApps(const std::string& text) {
  auto keys = [](std::istringstream& fields) {
    std::string field;
    std::getline(fields, field, '\t');
    std::vector<std::string> found;
    std::istringstream names(field);
    for (std::string name; std::getline(names, name, ',');) {
      if (!name.empty()) found.push_back(name);
    }
    return found;
  };
  std::vector<GameApp> apps;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    std::istringstream fields(line);
    GameApp app;
    std::string on;
    std::getline(fields, app.name, '\t');
    std::getline(fields, on, '\t');
    app.chatKeys = keys(fields);
    app.otherKeys = keys(fields);
    if (app.name.empty()) continue;
    if (on == "on") app.on = true;
    if (on == "off") app.on = false;
    apps.push_back(std::move(app));
  }
  return apps;
}

inline std::string WriteGameApps(const std::vector<GameApp>& apps) {
  auto joined = [](const std::vector<std::string>& keys) {
    std::string text;
    for (const std::string& key : keys) text += (text.empty() ? "" : ",") + key;
    return text;
  };
  std::string text;
  for (const GameApp& app : apps) {
    text += app.name + "\t" + (!app.on ? "auto" : *app.on ? "on" : "off") + "\t" + joined(app.chatKeys) +
            (app.otherKeys.empty() ? "" : "\t" + joined(app.otherKeys)) + "\n";
  }
  return text;
}

}  // namespace ProjectKey