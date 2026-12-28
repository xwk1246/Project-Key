// Taiwan mixed English+Chinese word table (CP值, T恤, QR碼, hold住...) and official
// casing table (ChatGPT, macOS, GitHub, TypeScript...) loaded from core/data/mixed-words/*.txt
// (or a single TSV file) with built-in defaults when no external files are present.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ProjectKey {

enum class Romanization;

class MixedWords {
 public:
  MixedWords();

  // Loads additional/override entries from a TSV file or every sorted *.txt file in a directory
  // (M\tlatin\treading\tdisplay or C\tlatin\tcased).
  bool load(const std::string& path);

  // Official casing for an ASCII English/brand token (case-insensitive), e.g. "chatgpt" -> "ChatGPT".
  std::optional<std::string> officialCase(const std::string& latin) const;

  // Mixed-word display forms matching a Latin prefix (case-insensitive) + Zhuyin reading,
  // e.g. ("cp", "ㄓˊ") -> {"CP值"}.
  std::vector<std::string> matches(const std::string& latinPrefix, const std::string& zhuyinReading) const;

  std::vector<std::string> pinyinMatches(Romanization layout, const std::string& keys) const;

  // Whether `latinPrefix` starts at least one mixed-word entry.
  bool hasPrefix(const std::string& latinPrefix) const;

  // Whether `latinPrefix` starts at least one official-casing English/brand entry (e.g. "gith" -> "github").
  bool hasOfficialCasePrefix(const std::string& latinPrefix) const;

  // Resolves typed ASCII letters/digits/spaces (with optional leading capital typed before them) as
  // English: whole-string officialCase first, then whole-string isEnglish, then word-by-word across
  // both isEnglish and officialCase so C-row entries (JSON, UI, Ctrl, Canva...) work inside phrases.
  static std::optional<std::string> ResolveEnglish(
      const std::string& typed, char cap, const MixedWords* mixedWords,
      const std::function<bool(const std::string&)>& isEnglish);

 private:
  void seedDefaults();
  bool loadFile(const std::string& path);
  void rebuildOfficialKeyIndex();
  static std::string NormalizeLatin(const std::string& latin);

  std::unordered_map<std::string, std::string> officialCases_;
  std::vector<std::string> sortedOfficialKeys_;
  std::unordered_map<std::string, std::vector<std::string>> byPrefixAndReading_;
  std::unordered_set<std::string> prefixes_;
};

}  // namespace ProjectKey
