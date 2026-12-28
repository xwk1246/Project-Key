#include "model/MixedWords.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "model/Reading.h"
#include "common/Utf8.h"

namespace ProjectKey {

namespace {

struct MixedEntry {
  const char* latin;
  const char* reading;
  const char* display;
};

struct CaseEntry {
  const char* latin;
  const char* display;
};

constexpr MixedEntry kDefaultMixed[] = {
    {"cp", "ㄓˊ", "CP值"},
    {"pr", "ㄓˊ", "PR值"},
    {"t", "ㄒㄩˋ", "T恤"},
    {"k", "ㄕㄨ", "K書"},
    {"k", "ㄍㄜ", "K歌"},
    {"ok", "ㄅㄥ", "OK繃"},
    {"qr", "ㄇㄚˇ", "QR碼"},
    {"sim", "ㄎㄚˇ", "SIM卡"},
    {"sd", "ㄎㄚˇ", "SD卡"},
    {"ai", "ㄇㄛˊ-ㄒㄧㄥˊ", "AI模型"},
    {"ai", "ㄍㄨㄥ-ㄐㄩˋ", "AI工具"},
    {"gpt", "ㄇㄛˊ-ㄒㄧㄥˊ", "GPT模型"},
    {"po", "ㄨㄣˊ", "PO文"},
    {"ig", "ㄓㄤˋ-ㄏㄠˋ", "IG帳號"},
    {"yt", "ㄆㄧㄣˊ-ㄉㄠˋ", "YT頻道"},
    {"pdf", "ㄉㄤˇ", "PDF檔"},
    {"ui", "ㄕㄜˋ-ㄐㄧˋ", "UI設計"},
    {"ux", "ㄕㄜˋ-ㄐㄧˋ", "UX設計"},
    {"api", "ㄐㄧㄝˋ-ㄇㄧㄢˋ", "API介面"},
    {"ng", "ㄆㄧㄢˋ-ㄉㄨㄢˋ", "NG片段"},
    {"uv", "ㄉㄥ", "UV燈"},
    {"a", "ㄑㄧㄢˊ", "A錢"},
    {"n", "ㄘˋ", "N次"},
    {"c", "ㄩˇ-ㄧㄢˊ", "C語言"},
    {"hold", "ㄓㄨˋ", "hold住"},
    {"get", "ㄅㄨˊ-ㄉㄠˋ", "get不到"},
    {"line", "ㄑㄩㄣˊ-ㄗㄨˇ", "LINE群組"},
    {"app", "ㄔㄥˊ-ㄕˋ", "App程式"},
    {"wifi", "ㄇㄧˋ-ㄇㄚˇ", "Wi-Fi密碼"},
    {"usb", "ㄒㄧㄢˋ", "USB線"},
    {"iq", "ㄘㄜˋ-ㄧㄢˋ", "IQ測驗"},
    {"vip", "ㄏㄨㄟˋ-ㄩㄢˊ", "VIP會員"},
    {"diy", "ㄐㄧㄠˋ-ㄒㄩㄝˊ", "DIY教學"},
    {"fyi", "ㄊㄨㄥ-ㄓ", "FYI通知"},
};

constexpr CaseEntry kDefaultCases[] = {
    {"linux", "Linux"}, {"cpu", "CPU"},
    {"chatgpt", "ChatGPT"},
    {"macos", "macOS"},
    {"ios", "iOS"},
    {"ipados", "iPadOS"},
    {"github", "GitHub"},
    {"gitlab", "GitLab"},
    {"typescript", "TypeScript"},
    {"javascript", "JavaScript"},
    {"openai", "OpenAI"},
    {"claude", "Claude"},
    {"gemini", "Gemini"},
    {"youtube", "YouTube"},
    {"postgresql", "PostgreSQL"},
    {"mysql", "MySQL"},
    {"sqlite", "SQLite"},
    {"iphone", "iPhone"},
    {"ipad", "iPad"},
    {"macbook", "MacBook"},
    {"xcode", "Xcode"},
    {"graphql", "GraphQL"},
    {"kubernetes", "Kubernetes"},
    {"pytorch", "PyTorch"},
    {"numpy", "NumPy"},
    {"nextjs", "Next.js"},
    {"vscode", "VS Code"},
    {"line", "LINE"},
    {"wifi", "Wi-Fi"},
};

}  // namespace

MixedWords::MixedWords() {
  seedDefaults();
}

std::string MixedWords::NormalizeLatin(const std::string& latin) {
  std::string out;
  out.reserve(latin.size());
  for (char c : latin) {
    if (c >= 'A' && c <= 'Z') {
      out += static_cast<char>(c - 'A' + 'a');
    } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      out += c;
    }
  }
  return out;
}

void MixedWords::seedDefaults() {
  for (const MixedEntry& entry : kDefaultMixed) {
    std::string prefix = NormalizeLatin(entry.latin);
    prefixes_.insert(prefix);
    byPrefixAndReading_[prefix + '\t' + entry.reading].push_back(entry.display);
  }
  for (const CaseEntry& entry : kDefaultCases) {
    officialCases_[NormalizeLatin(entry.latin)] = entry.display;
  }
  rebuildOfficialKeyIndex();
}

void MixedWords::rebuildOfficialKeyIndex() {
  sortedOfficialKeys_.clear();
  sortedOfficialKeys_.reserve(officialCases_.size());
  for (const auto& [key, _] : officialCases_) sortedOfficialKeys_.push_back(key);
  std::sort(sortedOfficialKeys_.begin(), sortedOfficialKeys_.end());
}

bool MixedWords::loadFile(const std::string& path) {
  std::ifstream file(Path(path));
  if (!file) return false;
  std::string line;
  while (std::getline(file, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::istringstream stream(line);
    std::string kind, f1, f2, f3;
    if (!std::getline(stream, kind, '\t') || !std::getline(stream, f1, '\t') || !std::getline(stream, f2, '\t')) {
      continue;
    }
    if (kind == "C") {
      officialCases_[NormalizeLatin(f1)] = f2;
    } else if (kind == "M" && std::getline(stream, f3, '\t')) {
      std::string prefix = NormalizeLatin(f1);
      prefixes_.insert(prefix);
      auto& list = byPrefixAndReading_[prefix + '\t' + f2];
      if (std::find(list.begin(), list.end(), f3) == list.end()) list.push_back(f3);
    }
  }
  return true;
}

bool MixedWords::load(const std::string& path) {
  std::error_code error;
  std::filesystem::path target = Path(path);
  if (std::filesystem::is_directory(target, error)) {
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(target, error)) {
      if (entry.is_regular_file(error) && entry.path().extension() == ".txt") {
        files.push_back(entry.path());
      }
    }
    std::sort(files.begin(), files.end());
    bool loaded = false;
    for (const auto& file : files) {
      if (loadFile(Utf8(file))) loaded = true;
    }
    if (loaded) rebuildOfficialKeyIndex();
    return loaded;
  }
  bool loaded = loadFile(path);
  if (loaded) rebuildOfficialKeyIndex();
  return loaded;
}

std::optional<std::string> MixedWords::officialCase(const std::string& latin) const {
  std::string key = NormalizeLatin(latin);
  if (key.empty()) return std::nullopt;
  auto it = officialCases_.find(key);
  if (it == officialCases_.end()) return std::nullopt;
  return it->second;
}

std::vector<std::string> MixedWords::matches(const std::string& latinPrefix, const std::string& zhuyinReading) const {
  std::string key = NormalizeLatin(latinPrefix);
  if (key.empty() || zhuyinReading.empty()) return {};
  auto it = byPrefixAndReading_.find(key + '\t' + zhuyinReading);
  return it != byPrefixAndReading_.end() ? it->second : std::vector<std::string>{};
}

std::vector<std::string> MixedWords::pinyinMatches(Romanization layout, const std::string& keys) const {
  std::vector<std::string> matches;
  for (const auto& [entry, words] : byPrefixAndReading_) {
    size_t split = entry.find('\t');
    if (split >= keys.size() || keys.compare(0, split, entry, 0, split)) continue;
    std::string spelling = entry.substr(0, split);
    std::istringstream readings(entry.substr(split + 1));
    for (std::string syllable; std::getline(readings, syllable, '-');) {
      std::string letters = Reading::inputSpelling(layout, syllable);
      if (letters.empty()) { spelling.clear(); break; }
      spelling += letters;
    }
    if (spelling == keys) matches.insert(matches.end(), words.begin(), words.end());
  }
  return matches;
}

bool MixedWords::hasPrefix(const std::string& latinPrefix) const {
  std::string key = NormalizeLatin(latinPrefix);
  return !key.empty() && prefixes_.count(key) > 0;
}

bool MixedWords::hasOfficialCasePrefix(const std::string& latinPrefix) const {
  std::string key = NormalizeLatin(latinPrefix);
  if (key.empty() || key.size() != latinPrefix.size()) return false;
  auto it = std::lower_bound(sortedOfficialKeys_.begin(), sortedOfficialKeys_.end(), key);
  return it != sortedOfficialKeys_.end() && it->starts_with(key);
}

std::optional<std::string> MixedWords::ResolveEnglish(
    const std::string& typed, char cap, const MixedWords* mixedWords,
    const std::function<bool(const std::string&)>& isEnglish) {
  std::string keys = cap ? static_cast<char>(std::tolower(static_cast<unsigned char>(cap))) + typed : typed;
  bool digits = false;
  for (char c : keys) {
    digits = digits || (c >= '0' && c <= '9');
    if (c != ' ' && (c < 'a' || c > 'z') && (c < '0' || c > '9')) return std::nullopt;
  }
  size_t first = keys.find_first_not_of(' '), last = keys.find_last_not_of(' ');
  if (first == std::string::npos || last - first + 1 < 2) return std::nullopt;
  std::optional<std::string> english;
  if (mixedWords) english = mixedWords->officialCase(keys);
  if (!english && !digits && isEnglish &&
      (isEnglish(keys) || (cap && isEnglish(std::string(1, cap) + typed)))) {
    english = keys;
  }
  if (!english && mixedWords && keys.find(' ', first) < last) {
    // Word-by-word resolution for phrases containing official-casing tokens (e.g. "open json" -> "open JSON").
    std::string rebuilt;
    rebuilt.reserve(keys.size());
    bool allOk = true;
    bool anyWord = false;
    bool firstWord = true;
    for (size_t pos = 0; pos < keys.size();) {
      if (keys[pos] == ' ') {
        rebuilt.push_back(' ');
        ++pos;
        continue;
      }
      size_t end = keys.find(' ', pos);
      if (end == std::string::npos) end = keys.size();
      std::string tok = keys.substr(pos, end - pos);
      bool tokDigits = false;
      for (char c : tok) tokDigits = tokDigits || (c >= '0' && c <= '9');
      bool ok = false;
      if (!tokDigits && isEnglish) {
        if (isEnglish(tok) || (firstWord && cap && pos == 0 && isEnglish(std::string(1, cap) + tok.substr(1)))) {
          rebuilt += tok;
          ok = true;
        }
      }
      if (!ok) {
        if (std::optional<std::string> cased = mixedWords->officialCase(tok)) {
          rebuilt += *cased;
          ok = true;
        }
      }
      if (!ok) {
        allOk = false;
        break;
      }
      anyWord = true;
      firstWord = false;
      pos = end;
    }
    if (allOk && anyWord) english = std::move(rebuilt);
  }
  if (english && cap) (*english)[0] = cap;
  return english;
}

}  // namespace ProjectKey
