// Compare every compiled record with the source, then check fallback and overlays.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "TestDirectory.h"
#include "model/Lexicon.h"

int main(int argc, char** argv) {
  assert(argc == 3);
  namespace fs = std::filesystem;
  const auto text = TestRoot() / "data.txt";
  const auto binary = TestRoot() / "data.txt.pklx";
  fs::copy_file(argv[1], text);
  fs::copy_file(argv[2], binary);
  ProjectKey::Lexicon plain, compiled;
  plain.loadLanguageModel(argv[1]);
  compiled.loadLanguageModel(text.string().c_str());
  assert(compiled.hasFlatLexicon());
  assert(!compiled.hasUnigrams("nonexistent-reading-123456"));
  std::ifstream input(text);
  std::string line, previous;
  size_t keys = 0;
  while (std::getline(input, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto key = line.substr(0, line.find(' '));
    if (key == previous) continue;
    previous = key;
    ++keys;
    const auto a = plain.getUnigrams(key);
    const auto b = compiled.getUnigrams(key);
    assert(compiled.hasUnigrams(key) && a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
      assert(a[i].rawValue() == b[i].rawValue() && a[i].score() == b[i].score());
    }
  }
  assert(keys > 0);
  for (const auto& prefix : {"ㄋ", "ㄋㄧˇ-", "ㄓㄨㄥ-ㄨ"}) {
    for (size_t length : {1, 2, 3}) {
      auto expected = plain.matchingReadings(prefix, length);
      std::erase_if(expected, [&](const std::string& s) {
        return static_cast<size_t>(std::count(s.begin(), s.end(), '-')) + 1 != length;
      });
      assert(expected == compiled.matchingReadings(prefix, length));
    }
  }
  const auto user = TestRoot() / "user.txt", excluded = TestRoot() / "excluded.txt";
  std::ofstream(user) << "測試詞 ㄋㄧˇ-ㄏㄠˇ\n";
  std::ofstream(excluded) << "你好 ㄋㄧˇ-ㄏㄠˇ\n";
  compiled.loadUserPhrases(user.string(), excluded.string());
  const auto words = compiled.getUnigrams("ㄋㄧˇ-ㄏㄠˇ");
  assert(!words.empty() && words.front().value() == "測試詞");
  for (const auto& w : words) assert(w.value() != "你好");

  // Test a different source of the same length and a truncated binary.
  const auto other = TestRoot() / "other.txt";
  fs::copy_file(text, other);
  std::fstream(other, std::ios::binary | std::ios::in | std::ios::out).seekp(-1, std::ios::end).put(' ');
  fs::copy_file(binary, other.string() + ".pklx");
  compiled.loadLanguageModel(other.string().c_str());
  assert(!compiled.hasFlatLexicon());
  fs::resize_file(binary, 51);
  compiled.loadLanguageModel(text.string().c_str());
  assert(!compiled.hasFlatLexicon() && compiled.hasUnigrams("ㄋㄧˇ"));
  std::cout << "FlatLexiconTest passed: " << keys << " keys\n";
}
