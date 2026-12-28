#include "model/LearningRecords.h"

#include <algorithm>
#include <iomanip>
#include <locale>
#include <map>
#include <sstream>

#include "common/LearningFile.h"
#include "common/Utf8.h"
#include "model/PersonalModel.h"
#include "model/UserChoices.h"

namespace ProjectKey::LearningRecords {

namespace {

std::string ChoicesFile(const std::filesystem::path& folder, bool pinyin) {
  return Utf8(folder / (pinyin ? "pinyin-choices.txt" : "choices.txt"));
}

std::string PersonalFile(const std::filesystem::path& folder) { return Utf8(folder / "personal.txt"); }

}  // namespace

std::vector<Choice> Choices(const std::filesystem::path& folder) {
  std::vector<Choice> result;
  for (bool pinyin : {false, true}) {
    UserChoices choices;
    if (!choices.load(ChoicesFile(folder, pinyin))) continue;
    std::map<std::pair<std::string, std::string>, Choice> merged;
    for (const auto& entry : choices.entries()) {
      Choice& choice = merged[{entry.reading, entry.word}];
      choice.word = entry.word;
      choice.reading = entry.reading;
      choice.pinyin = pinyin;
      choice.newWord |= entry.contextKey == UserChoices::kNewWordKey;
      choice.day = std::max(choice.day, entry.day);
    }
    for (auto& [key, choice] : merged) result.push_back(std::move(choice));
  }
  std::stable_sort(result.begin(), result.end(), [](const Choice& a, const Choice& b) { return a.day > b.day; });
  return result;
}

bool ForgetChoices(const std::filesystem::path& folder, const std::vector<Choice>& forgotten) {
  LearningFile::Lock lock(ChoicesFile(folder, false));
  if (!lock) return false;
  for (bool pinyin : {false, true}) {
    UserChoices choices;
    std::string path = ChoicesFile(folder, pinyin);
    bool loaded = false, changed = false;
    for (const Choice& choice : forgotten) {
      if (choice.pinyin != pinyin) continue;
      if (!loaded && !(loaded = choices.load(path))) return false;
      changed |= choices.forget(choice.reading, choice.word);
    }
    if (changed && !choices.save(path)) return false;
  }
  return true;
}

std::vector<Typed> TypedText(const std::filesystem::path& folder) {
  PersonalModel personal;
  personal.load(PersonalFile(folder));
  std::vector<Typed> result;
  for (auto& [triple, count] : personal.counts()) {
    Typed typed{triple, triple, false, false, count};
    typed.start = typed.text.front() == '^';
    typed.end = typed.text.back() == '^';
    std::erase(typed.text, '^');
    result.push_back(std::move(typed));
  }
  return result;
}

bool ForgetTyped(const std::filesystem::path& folder, const std::vector<std::string>& triples) {
  PersonalModel personal;
  std::string path = PersonalFile(folder);
  LearningFile::Lock lock(path);
  if (!lock) return false;
  if (!personal.load(path)) return false;
  return !personal.forget(triples) || personal.save(path);
}

bool Clear(const std::filesystem::path& folder) {
  bool cleared = true;
  for (const char* name : {"choices.txt", "pinyin-choices.txt", "personal.txt"}) {
    std::error_code error;
    std::filesystem::remove(folder / name, error);
    cleared &= !error;
  }
  return cleared;
}

std::string Report(const std::filesystem::path& folder) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  auto flag = [](bool on) { return on ? "true" : "false"; };
  out << "{\"choices\":[";
  bool comma = false;
  for (const Choice& choice : Choices(folder)) {
    out << (comma ? "," : "") << "{\"word\":" << std::quoted(choice.word) << ",\"reading\":" << std::quoted(choice.reading)
        << ",\"pinyin\":" << flag(choice.pinyin) << ",\"newWord\":" << flag(choice.newWord) << '}';
    comma = true;
  }
  out << "],\"typed\":[";
  comma = false;
  for (const Typed& typed : TypedText(folder)) {
    out << (comma ? "," : "") << "{\"triple\":" << std::quoted(typed.triple) << ",\"text\":" << std::quoted(typed.text)
        << ",\"start\":" << flag(typed.start) << ",\"end\":" << flag(typed.end) << ",\"count\":" << typed.count << '}';
    comma = true;
  }
  out << "]}";
  return out.str();
}

}  // namespace ProjectKey::LearningRecords
