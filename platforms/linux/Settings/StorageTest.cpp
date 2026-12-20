// Run under an isolated Secret Service and temporary HOME (see test-storage.sh).
#include "common/PhraseFile.h"
#include "common/TypingStats.h"
#include <cassert>
using namespace ProjectKey;
namespace ProjectKey { void EnableStorage(); }
int main(int argc, char** argv) {
  if (!std::getenv("PROJECTKEY_ISOLATED_STORAGE_TEST")) return 2;
  EnableStorage();
  const std::string file = "phrases.txt";
  auto raw = [&] {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  if (argc == 2 && std::string_view(argv[1]) == "unavailable") {
    const auto before = raw();
    assert(!before.empty());
    assert(!AppendLine("./phrases.txt", "secret\n") && raw() == before);
    assert(!AppendLine("./new.txt", "secret\n") && !std::filesystem::exists("new.txt"));
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "create") {
    std::ofstream(file) << "台北市\n";
    LearningFile::Migrate(".");
    assert(raw().starts_with("PK-AESGCM-1\n") && raw().find("台北市") == std::string::npos);
    assert(AppendLine("./phrases.txt", "東京\n"));
    TypingStats stats("typing-stats.txt");
    stats.press(14, 0, 20261220);
    stats.flush(true);
    assert(stats.saved());
  } else {
    assert(ReadWholeFile(file) == "台北市\n東京\n");
    assert(TypingStats("typing-stats.txt").saved());
    auto damaged = raw();
    damaged.back() ^= 1;
    std::ofstream(file, std::ios::binary) << damaged;
    assert(!AppendLine("./phrases.txt", "abc\n") && raw() == damaged);
  }
}
