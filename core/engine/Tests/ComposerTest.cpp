// Usage: ComposerTest <path to data.txt>
#undef NDEBUG  // the checks are asserts; Release builds (CMake on Linux) would drop them
#include "SentenceModelFile.h"
#include "common/Utf8.h"
#include "TestDirectory.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "engines/Composer.h"
#include "engines/GlideDecoder.h"
#include "controller/Controller.h"
#include "model/Big5.h"
#include "model/InputMacro.h"
#include "engines/zhuyin/ZhuyinComposer.h"

#ifdef __APPLE__
#include <mach/mach.h>
#elif defined(__linux__)
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#undef near  // a test below names a list `near`
#endif

using ProjectKey::Composer;
using ProjectKey::Segment;

namespace {

void type(Composer& composer, const std::string& keys) {
  for (char key : keys) {
    auto result = key == ' ' ? composer.completeWithFirstTone() : composer.typeReadingKey(key);
    assert(result == Composer::KeyResult::kHandled);
  }
}

// For ㄒㄧㄝˇ, 㝍 should follow all Big5 characters, and 写, only Simplified, should not be offered.
bool OffersBig5First(Composer& composer) {
  const Segment segment = composer.segments().back();
  std::vector<std::string> words;
  for (const std::string& word : composer.candidates(segment)) {
    if (composer.readingOf(segment, word) == "ㄒㄧㄝˇ") words.push_back(word);
  }
  return std::find(words.begin(), words.end(), "写") == words.end() &&
         std::find(words.begin(), words.end(), "㝍") != words.end() &&
         std::is_partitioned(words.begin(), words.end(), [](const std::string& word) { return !ProjectKey::IsOutsideBig5Character(word); });
}

// A scratch file path; also builds on Windows, which has TEMP instead of TMPDIR.
std::string tempPath(const char* name) {
  return (TestRoot() / name).string();
}

const Segment* find(const Composer& composer, const std::string& reading) {
  for (const Segment& segment : composer.segments()) {
    if (segment.reading == reading) return &segment;
  }
  return nullptr;
}

// The process's resident memory (RSS, on Windows the working set) in bytes; 0 where it is not read.
size_t residentBytes() {
#ifdef __APPLE__
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  return task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS
             ? info.resident_size
             : 0;
#elif defined(__linux__)
  size_t total = 0, resident = 0;
  std::ifstream("/proc/self/statm") >> total >> resident;
  return resident * static_cast<size_t>(sysconf(_SC_PAGESIZE));
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS counters{};
  return GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters) ? counters.WorkingSetSize : 0;
#else
  return 0;
#endif
}

// A model's mapped file gives its pages back (FileReads::release): they read the same after, and the process no
// longer holds them. On Apple systems MADV_DONTNEED alone left every page in the RSS.
void testReleasedPages() {
  const std::string path = tempPath("ComposerTest-pages.bin");
  const size_t megabytes = 32, size = megabytes << 20;
  {
    std::ofstream out(path, std::ios::binary);
    std::vector<char> block(1 << 20);
    for (size_t i = 0; i < megabytes; i++) {
      std::fill(block.begin(), block.end(), static_cast<char>(i));
      out.write(block.data(), static_cast<std::streamsize>(block.size()));
    }
  }
  McBopomofo::MemoryMappedFile file;
  assert(file.open(path.c_str()) && file.length() == size);
  ProjectKey::FileReads reads;
  reads.open(path.c_str(), file.data());
  auto sum = [&] {
    long total = 0;
    for (size_t i = 0; i < size; i += 4096) total += file.data()[i];
    return total;
  };
  // Against the resident memory before the reads: Windows 10 does not always add pages it already has in its file
  // cache to the working set, so the drop from after the reads can be small.
  const size_t before = residentBytes();
  const long expected = sum();
  reads.release(0, file.length());
  const size_t kept = residentBytes();
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
  assert(kept < before + size / 2);
#endif
  assert(sum() == expected);

  // Reads give the file's bytes, again when they come from the cache, and a file opened after another at the same
  // offsets does not get the bytes cached for the first.
  auto readAt = [&](const char* mapping, size_t offset, size_t length) {
    std::vector<char> buffer(length);
    const char* bytes = reads.at(mapping + offset, length, buffer.data());
#if defined(PROJECTKEY_FILE_READS) && !defined(__APPLE__)  // as FileReads::at() reads
    assert(bytes == buffer.data());  // read from the file, not the mapping
#endif
    return std::string(bytes, length);
  };
  for (int pass = 0; pass < 2; pass++) {
    for (size_t offset : {size_t{0}, size_t{4096}, size_t{5} << 20, size - 4096}) {
      assert(readAt(file.data(), offset, 4096) == std::string(file.data() + offset, 4096));
      assert(std::string_view(reads.view(file.data() + offset, 4096), 4096) == std::string_view(file.data() + offset, 4096));
      assert(readAt(file.data(), offset, 16) == std::string(16, static_cast<char>(offset >> 20)));
    }
  }
  const std::string other = tempPath("ComposerTest-pages-2.bin");
  std::ofstream(other, std::ios::binary) << std::string(size_t{6} << 20, 'x');
  McBopomofo::MemoryMappedFile second;
  assert(second.open(other.c_str()));
  reads.open(other.c_str(), second.data());
  assert(readAt(second.data(), size_t{5} << 20, 16) == std::string(16, 'x'));
  assert(readAt(second.data(), 4096, 4096) == std::string(4096, 'x'));
  // A UTF-8 path that is not ASCII opens too (Windows widens it), and one that names no file reads the mapping.
  // Not through tempPath: MSVC reads a narrow path in the system code page, where CP950 rejects these bytes.
  const std::filesystem::path namedPath = TestRoot() / u8"ComposerTest-頁.bin";
  const std::u8string utf8Name = namedPath.u8string();
  const std::string named(utf8Name.begin(), utf8Name.end());
  std::filesystem::copy_file(other, namedPath, std::filesystem::copy_options::overwrite_existing);
  reads.open(named.c_str(), second.data());
  assert(readAt(second.data(), 4096, 16) == std::string(16, 'x'));
  reads.open(tempPath("ComposerTest-missing.bin").c_str(), second.data());
  std::filesystem::remove(namedPath);  // after the handle is closed: Windows would not delete an open file
  char byte = 0;
  assert(reads.at(second.data() + 4096, 1, &byte) == second.data() + 4096);
  reads.close();
  second.close();
  std::filesystem::remove(other);

  file.close();
  std::filesystem::remove(path);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <data.txt>\n", argv[0]);
    return 2;
  }
  testReleasedPages();
  auto lm = std::make_shared<ProjectKey::Lexicon>();
  lm->loadLanguageModel(argv[1]);
  assert(lm->isDataModelLoaded());
  // The compact single-syllable index must preserve the dictionary scan's
  // ordering, including all tones, before and after the first prior lookup.
  const auto beforePriors = lm->singleReadingsStartingWith("ㄓ");
  assert(!beforePriors.empty());
  // Distinguish rare readings from ordinary alternate pronunciations and grammatical particles.
  assert(lm->readingPrior("ㄕㄨㄟˋ", "說").rare);
  assert(beforePriors == lm->singleReadingsStartingWith("ㄓ"));
  for (auto key : beforePriors) assert(key.starts_with("ㄓ") && key.find('-') == std::string_view::npos);
  assert(!lm->readingPrior("ㄕㄨㄛ", "說").rare);
  assert(!lm->readingPrior("ㄕㄨㄟˋ", "睡").rare);
  assert(!lm->readingPrior("ㄓㄤˇ", "長").rare);
  assert(!lm->readingPrior("ㄉㄜ˙", "得").rare);
  assert(!lm->readingPrior("ㄉㄜ˙", "地").rare);
  // Mid-frequency characters' archaic floor readings (e.g. 摘 ㄓㄜˊ, 信 ㄕㄣ) must
  // also be flagged rare, while colloquial single-char readings like 落 ㄌㄚˋ stay non-rare.
  assert(lm->readingPrior("ㄓㄜˊ", "摘").rare);
  assert(!lm->readingPrior("ㄓㄞ", "摘").rare);
  assert(lm->readingPrior("ㄕㄣ", "信").rare);
  assert(!lm->readingPrior("ㄌㄚˋ", "落").rare);
  assert(!lm->readingPrior("ㄋㄟˇ", "哪").rare);
  assert(!lm->readingPrior("ㄕㄨㄟˊ", "誰").rare);
  {
    ProjectKey::ZhuyinComposer fix(lm);
    assert(fix.typeKeys("su3cl4a87"));
    auto before = fix.text();
    auto options = fix.corrections(1);
    auto good = std::find_if(options.begin(), options.end(), [](const auto& c) {
      return c.reading == "ㄏㄠˇ" && c.word == "好";
    });
    assert(good != options.end() && fix.text() == before);
    assert(fix.correct(*good) && fix.cursor() == 3 && fix.readingCount() == 3);
    assert(fix.wordIn(1, 2)->second == "ㄏㄠˇ" && fix.corrections(1).empty());
    assert(!fix.correct(*good));
    assert(fix.undoChoice() && fix.text() == before);
    assert(!fix.correct(*good));  // same text but a stale revision
    auto check = [&](const char* keys, const char* reading, const char* word) {
      fix.clear();
      assert(fix.typeKeys(keys));
      auto list = fix.corrections(0);
      auto match = std::find_if(list.begin(), list.end(), [&](const auto& c) {
        return c.reading == reading && c.word == word;
      });
      assert(match != list.end() && fix.correct(*match));
      assert(fix.text() == word && fix.wordIn(0, 1)->second == reading);
      assert(fix.typeKeys("su3") && fix.backspace() && fix.text() == word);
    };
    check("xl3", "ㄌㄧㄠˇ", "了");  // insert medial
    check("xul3", "ㄌㄠˇ", "老");  // remove medial
    check("xl3", "ㄏㄠˇ", "好");   // adjacent key
    check("l3", "ㄏㄠˇ", "好");    // bottom-row insertion
  }
  Composer composer(lm);

  // 我們把舊的程式重構成模組
  type(composer, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  for (const Segment& segment : composer.segments()) {
    std::printf("%s%s ", segment.text.c_str(), segment.doubtful ? "?" : "");
  }
  std::printf("\n");
  assert(!composer.hasPendingReading());

  // The engine cannot tell 程式 from 城市 without context, so it must flag it.
  const Segment* program = find(composer, "ㄔㄥˊ-ㄕˋ");
  assert(program && program->doubtful);
  auto values = composer.candidates(*program);
  auto at = [&](const std::string& value) { return std::find(values.begin(), values.end(), value) - values.begin(); };
  assert(at("程式") < 2 && at("城市") < 2);
  // Single characters starting here follow the two-character phrases;
  // nothing that starts at the next syllable (式) is offered.
  assert(at("程") > at("程式") && at("程") < (long)values.size());
  assert(at("式") == (long)values.size());

  // Single characters Big5 lacks (㝍) follow every one it has; those only Simplified Chinese writes (写) are left out.
  {
    Composer xie(lm);
    type(xie, "vu,3");
    assert(OffersBig5First(xie));
    auto offers = [&](const std::string& reading, const std::string& word) {
      auto unigrams = lm->getUnigrams(reading);
      return std::any_of(unigrams.begin(), unigrams.end(), [&](const auto& unigram) { return unigram.value() == word; });
    };
    assert(offers("ㄍㄜˋ", "個") && !offers("ㄍㄜˋ", "个") && !offers("ㄍㄜ˙", "个") && !offers("ㄍㄨㄛˊ", "国"));
    // Variants, Japanese kanji and what Traditional text also writes stay.
    assert(offers("ㄧㄢ", "烟") && offers("ㄅㄢˇ", "坂") && offers("ㄋㄧˇ", "祢") && offers("ㄨˊ", "无"));
  }

  Segment chosen = *program;
  assert(composer.choose(chosen, "程式"));
  assert(composer.text().find("的程式") != std::string::npos);
  assert(!find(composer, "ㄔㄥˊ-ㄕˋ")->doubtful);  // a user choice is never doubtful

  // A lone symbol is in the text at once as a word it begins; Backspace takes it back out.
  std::string full = composer.text();
  composer.typeReadingKey('r');
  assert(composer.hasPendingReading() && composer.pendingReading().empty() && composer.text() != full);
  assert(composer.backspace() && !composer.hasPendingReading() && composer.text() == full);
  assert(composer.backspace() && composer.text() == full.substr(0, full.size() - std::string("組").size()));

  assert(composer.insertPunctuation('<') && composer.text().ends_with("，"));
  // The punctuation reading _punctuation_* is no syllable typed without a tone.
  assert(composer.insertPunctuation('*') && composer.text().ends_with("＊"));
  // Ctrl punctuation readings work regardless of the Zhuyin keys they sit on; unknown keys stay unhandled.
  for (const auto& [key, expected] : std::vector<std::pair<char, const char*>>{
           {',', "，"}, {'.', "。"}, {'\'', "、"}, {';', "；"}, {'/', "？"}, {'!', "！"}, {'?', "？"}, {':', "："}}) {
    assert(composer.hasPunctuation(key, true));
    assert(composer.insertPunctuation(key, true) && composer.text().ends_with(expected));
  }
  std::string beforeCtrl = composer.text();
  for (char unused : {'<', 'c'}) {
    assert(!composer.hasPunctuation(unused, true));
    assert(!composer.insertPunctuation(unused, true) && composer.text() == beforeCtrl);
  }

  // An impossible syllable is rejected without disturbing the composition.
  std::string before = composer.text();
  assert(composer.typeReadingKey('6') == Composer::KeyResult::kHandled);  // tone alone waits
  composer.clearPendingReading();
  assert(composer.text() == before);

  composer.clear();
  assert(composer.isEmpty());
  type(composer, "rup wu0 ");
  assert(composer.text() == "今天");

  // Without tones, a whole syllable is its word at once, and the next syllable begins at a
  // key that cannot extend it (ㄏ after ㄋㄧ); keys in order still build one (ㄍㄨㄛ).
  composer.clear();
  type(composer, "sucl");
  assert(composer.text() == "你好" && composer.readingCount() == 2 && composer.pendingReading().empty());
  composer.clear();
  type(composer, "eji");
  assert(composer.text() == "國" && composer.readingCount() == 1);
  // The open syllable still takes a tone: Space makes it ㄏㄠ, tone 1.
  composer.clear();
  type(composer, "sucl ");
  assert(composer.segments().back().reading.ends_with("ㄏㄠ"));
  // A tone the dictionary lacks leaves the syllable as it was: ㄋㄧ has no first tone.
  composer.clear();
  type(composer, "su");
  assert(composer.completeWithFirstTone() == Composer::KeyResult::kInvalid);
  assert(composer.text() == "你" && composer.hasPendingReading());
  // Backspace edits the open syllable, down to the lone symbol ㄏ.
  composer.clear();
  type(composer, "sucl");
  assert(composer.backspace() && composer.readingCount() == 2 && composer.pendingReading().empty());
  assert(composer.backspace() && composer.text() == "你" && composer.readingCount() == 1);

  // First symbols alone spell a phrase (ㄨㄇ for 我們), also after a whole syllable (ㄐㄧㄣ ㄊ).
  composer.clear();
  type(composer, "ja");
  assert(composer.text() == "我們" && composer.readingCount() == 2);
  // 我們 has two equal-score readings. The first stays attached to the
  // deduplicated word, including after broad lookups evict the cached list.
  assert(composer.ownReading("ㄨ*-ㄇ*", "我們") == "ㄨㄛˇ-ㄇㄣˊ");
  for (const char* partial : {"ㄅ*", "ㄇ*", "ㄉ*", "ㄋ*", "ㄌ*", "ㄐ*", "ㄒ*", "ㄓ*", "ㄕ*", "ㄧ*"}) {
    assert(composer.ownReading(partial, "我們").empty());
  }
  assert(composer.ownReading("ㄨ*-ㄇ*", "我們") == "ㄨㄛˇ-ㄇㄣˊ");
  composer.clear();
  type(composer, "rup w");
  assert(composer.text() == "今天");
  // Without 簡拼, a lone symbol is no syllable, and each key edits the open syllable until it is a
  // whole one (ㄅ then ㄆ is ㄆ); then a key that cannot extend it starts the next, so syllables
  // chain without tones: ㄨ then ㄇ is a word for ㄨ and an open ㄇ, never 我們.
  Composer plain(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                 nullptr, Composer::kCharWeight, nullptr, /*abbreviated=*/false);
  type(plain, "ja");
  assert(plain.readingCount() == 1 && plain.pendingReading() == "ㄇ" && plain.text() != "我");
  plain.clear();
  type(plain, "1q");
  assert(plain.readingCount() == 0 && plain.pendingReading() == "ㄆ");
  plain.clear();
  type(plain, "suc");
  assert(plain.readingCount() == 1 && plain.pendingReading() == "ㄏ");
  // ㄖㄣㄨㄟ: the open ㄨㄟ shows as its symbols until it ends, here as Tab ends it, as its word.
  plain.clear();
  type(plain, "bpjo");
  assert(plain.readingCount() == 1 && plain.pendingReading() == "ㄨㄟ");
  plain.endOpenSyllable();
  assert(plain.readingCount() == 2 && !plain.hasPendingReading() && ProjectKey::Utf16Length(plain.text()) == 2);
  // A syllable still ends with a tone key or Space: ㄋㄧˇ ㄏㄠˇ is 你好.
  plain.clear();
  type(plain, "su3cl3");
  assert(plain.text() == "你好");
  // The open syllable is no word until it ends: a tone the dictionary lacks keeps its symbols,
  // and punctuation puts it in as its word.
  plain.clear();
  type(plain, "su");
  assert(plain.readingCount() == 0 && plain.pendingReading() == "ㄋㄧ");
  assert(plain.completeWithFirstTone() == Composer::KeyResult::kInvalid && plain.pendingReading() == "ㄋㄧ");
  assert(plain.insertPunctuation('<') && plain.text() == "你，" && !plain.hasPendingReading());
  // Symbols out of order join into one syllable when the tone comes; toneless typing of words stays.
  for (const auto& [keys, reading] : std::vector<std::pair<std::string, std::string>>{
           {"u8r ", "ㄐㄧㄚ"},     // ㄧㄚㄐ, as ㄐ with a tone is no word
           {"u8r4", "ㄐㄧㄚˋ"},
           {"ijy4", "ㄗㄨㄛˋ"},    // ㄛㄨㄗˋ, although ㄗˋ is a word: 喔無字 is none
           {";j5 ", "ㄓㄨㄤ"},     // ㄤㄨㄓ
           {"0u23", "ㄉㄧㄢˇ"},    // ㄢㄧㄉˇ
           {"k54", "ㄓㄜˋ"},      // ㄜㄓˋ, although 遏制 is a word
           {"jy4", "ㄗㄨˋ"},      // ㄨㄗˋ, likewise 污漬
       }) {
    plain.clear();
    type(plain, keys);
    assert(plain.readingCount() == 1 && find(plain, reading) && !plain.hasPendingReading());
  }
  for (const auto& [keys, text] : std::vector<std::pair<std::string, std::string>>{
           {"bpjo6", "認為"},  // ㄖㄣ and ㄨㄟ share the vowel's place
           {"mxk4", "娛樂"},
       }) {
    plain.clear();
    type(plain, keys);
    assert(plain.readingCount() == 2 && plain.text() == text);
  }
  // With tones omitted, ㄨㄗˋ is typed so on purpose: as typed it is a word (污漬), so it stays two syllables.
  {
    Composer toneless(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight,
                      nullptr, /*abbreviated=*/false, /*omitTones=*/true);
    type(toneless, "jy4");
    assert(toneless.readingCount() == 2 && !find(toneless, "ㄗㄨˋ"));
  }
  composer.clear();
  type(composer, "u8r");
  composer.completeWithFirstTone();
  assert(!find(composer, "ㄐㄧㄚ"));
  composer.clear();
  type(composer, "1q");
  assert(composer.readingCount() == 2);
  // For the word before the cursor, the shorter candidates end where it ends: 打字 offers 自
  // for its ㄗˋ, not 打, and choosing it changes that syllable alone.
  composer.clear();
  type(composer, "283y4");
  const Segment typed = composer.segments().back();
  assert(typed.text == "打字" && typed.length == 2);
  std::vector<std::string> fromEnd = composer.candidates(typed, /*fromEnd=*/true);
  assert(fromEnd[0] == "打字" && std::find(fromEnd.begin(), fromEnd.end(), "自") != fromEnd.end());
  assert(std::find(fromEnd.begin(), fromEnd.end(), "打") == fromEnd.end());
  std::vector<std::string> fromStart = composer.candidates(typed);
  assert(std::find(fromStart.begin(), fromStart.end(), "打") != fromStart.end());
  assert(composer.choose(typed, "自", /*fromEnd=*/true) && composer.text().ends_with("自") && composer.readingCount() == 2);
  // ㄨㄟˇ ㄗㄠˋ cannot select 偽造 (ㄨㄟˋ-ㄗㄠˋ).
  composer.clear();
  type(composer, "jo3yl4");
  assert(composer.text() != "偽造" && composer.readingCount() == 2);
  const Segment toned = composer.segments().back();
  std::vector<std::string> offered = composer.candidates(toned, /*fromEnd=*/true);
  assert(!offered.empty() && offered.front() == toned.text && std::find(offered.begin(), offered.end(), "偽造") == offered.end());
  assert(std::count(offered.begin(), offered.end(), toned.text) == 1);
  assert(!composer.choose(toned, "偽造", /*fromEnd=*/true));
  // A word picked alone still joins the next syllable into a word that keeps it: 鋼, then ㄌㄧㄤˊ, is 鋼梁, not 鋼 量.
  composer.clear();
  type(composer, "e; ");
  assert(composer.choose(composer.segments().back(), "鋼", /*fromEnd=*/true));
  type(composer, "xu;6");
  assert(composer.segments().size() == 1 && composer.text().starts_with("鋼") && composer.text() != "鋼量");
  // ㄨㄟˇ excludes 為 (ㄨㄟˊ).
  composer.clear();
  type(composer, "jo3");
  const Segment wei = composer.segments().back();
  std::vector<std::string> weis = composer.candidates(wei, /*fromEnd=*/true);
  auto own = std::find(weis.begin(), weis.end(), wei.text), other = std::find(weis.begin(), weis.end(), "為");
  assert(own != weis.end() && other == weis.end());
  // Keys typed in English are Zhuyin only when they spell a syllable, which a lone letter or tone does not.
  assert(!composer.isSyllableKeys("x") && composer.isSyllableKeys("su"));
  assert(!composer.isSyllableKeys("6") && !composer.isSyllableKeys("4"));

  // Context: alone, ㄌㄧㄝˋ ㄕˊ walks to the phrase 獵食; a bigram model that has
  // seen 第一 列 時 picks the two single characters after 第一.
  composer.clear();
  type(composer, "2u4u xu,4g6");
  assert(composer.text() == "第一獵食");
  std::string path = tempPath("ComposerTest-bigram.bin");
  // Ids: 0 第一, 1 列, 2 時; keys are previous << 32 | next, sorted.
  assert(ProjectKey::Bigram::save(path, {"第一", "列", "時"}, {{0ull << 32 | 1, -0.5f}, {1ull << 32 | 2, -0.5f}}));
  auto bigram = std::make_shared<ProjectKey::Bigram>();
  assert(bigram->load(path));
  // The words are found in the file itself: each by its id, and no other.
  assert(bigram->id("第一") == 0u && bigram->id("列") == 1u && bigram->id("時") == 2u);
  assert(!bigram->id("第") && !bigram->id("") && !ProjectKey::Bigram().id("列"));
  {
    const std::string bucketsPath = tempPath("ComposerTest-buckets.bin");
    std::vector<std::string> words{""};
    for (int i = 1; i < 2048; ++i) words.push_back("詞" + std::to_string(i));
    words.push_back(words[31]);
    assert(ProjectKey::Bigram::save(bucketsPath, words, {}));
    {
      ProjectKey::Bigram buckets;
      assert(buckets.load(bucketsPath));
      for (size_t i = 0; i + 1 < words.size(); ++i) assert(buckets.id(words[i]) == i);
      assert(!buckets.id("詞2048"));
      assert(buckets.load(path) && !buckets.id(words[31]) && buckets.id("列") == 1u);
    }
    std::remove(bucketsPath.c_str());
  }
  Composer contextual(lm, bigram);
  type(contextual, "2u4u xu,4g6");
  assert(contextual.text() == "第一列時");
  // Before the cursor, the engine's chosen shorter segment (時) leads #1 ahead of the rejected
  // longer word ending there (獵食), while 獵食 remains immediately selectable right after it.
  {
    const Segment last = contextual.segments().back();
    std::vector<std::string> ending = contextual.candidates(last, /*fromEnd=*/true);
    assert(last.text == "時" && ending[0] == "時" && std::count(ending.begin(), ending.end(), "時") == 1);
    assert(std::find(ending.begin() + 1, ending.end(), "獵食") != ending.end());
    assert(contextual.choose(last, "獵食", /*fromEnd=*/true) && contextual.text() == "第一獵食");
  }
  std::remove(path.c_str());

  // A key that makes no syllable with a lone symbol starts the next syllable, so first
  // symbols spell 可以 (ㄎㄧ).
  Composer unknown(lm);
  type(unknown, "du");
  assert(unknown.text() == "可以" && unknown.readingCount() == 2);

  // Text before the caret: a model that knows only 第一 then 列 reads ㄌㄧㄝˋ ㄕˊ as 列 and
  // a character after 第一 already in the document, and as 獵食 without it.
  std::string contextPath = tempPath("ComposerTest-context.bin");
  assert(ProjectKey::Bigram::save(contextPath, {"第一", "列"}, {{0ull << 32 | 1, -0.5f}}));
  auto contextModel = std::make_shared<ProjectKey::Bigram>();
  assert(contextModel->load(contextPath));
  Composer after(lm, contextModel);
  after.setTextBefore("他說第一");
  type(after, "xu,4g6");
  assert(after.text().starts_with("列"));
  Composer alone(lm, contextModel);
  type(alone, "xu,4g6");
  assert(alone.text() == "獵食");
  // Punctuation in the composition starts a phrase, as punctuation before it does: a model
  // that knows only phrases starting with 列 reads ㄌㄧㄝˋ ㄕˊ as 列 and a character after 第一，.
  std::string startPath = tempPath("ComposerTest-start.bin");
  // Ids: 0 the phrase boundary, 1 列.
  assert(ProjectKey::Bigram::save(startPath, {ProjectKey::Bigram::kBoundary, "列"}, {{0ull << 32 | 1, -0.5f}}));
  auto startModel = std::make_shared<ProjectKey::Bigram>();
  assert(startModel->load(startPath));
  Composer punctuated(lm, startModel);
  type(punctuated, "2u4u ");
  assert(punctuated.insertPunctuation('<'));
  type(punctuated, "xu,4g6");
  assert(punctuated.text().starts_with("第一，列"));
  std::remove(startPath.c_str());

  // The character model: no word pair knows 候選 then ㄗˋ (y4), which reads as 字 alone; a
  // character model where 選 is mostly followed by 自 makes it 自.
  std::string charsPath = tempPath("ComposerTest-chars.bin");
  using Record = ProjectKey::CharModel::Record;
  auto code = [](const char* utf8) { return static_cast<uint64_t>(ProjectKey::CharModel::CodePoints(utf8)[0]); };
  ProjectKey::CharModel::Tables tables;
  for (const char* c : {"候", "自", "選"}) tables.unigrams.push_back({code(c), 0.01f});
  std::sort(tables.unigrams.begin(), tables.unigrams.end(), [](const Record& a, const Record& b) { return a.key < b.key; });
  tables.bigramContexts = {{code("選"), 0.1f}};
  tables.bigrams = {{code("選") << ProjectKey::CharModel::kBits | code("自"), 0.8f}};
  assert(ProjectKey::CharModel::save(charsPath, tables));
  auto chars = std::make_shared<ProjectKey::CharModel>();
  assert(chars->load(charsPath));
  Composer withChars(lm, contextModel, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, chars, 1);
  type(withChars, "c.4vm03y4");
  assert(withChars.text() == "候選自");
  Composer withoutChars(lm, contextModel);
  type(withoutChars, "c.4vm03y4");
  assert(withoutChars.text() == "候選字");
  // The candidates come in the order the walk scores them in context: a character model that
  // favors 件 reads ㄐㄧㄢˋ as 件, which then leads the candidates although 建 is the commoner word.
  // A file of its own: chars still maps the first, which Windows will not let be rewritten.
  std::string jianPath = tempPath("ComposerTest-jian-chars.bin");
  tables = {};
  for (const char* c : {"件", "建", "見"}) tables.unigrams.push_back({code(c), std::string(c) == "件" ? 0.5f : 0.01f});
  std::sort(tables.unigrams.begin(), tables.unigrams.end(), [](const Record& a, const Record& b) { return a.key < b.key; });
  assert(ProjectKey::CharModel::save(jianPath, tables));
  auto jianChars = std::make_shared<ProjectKey::CharModel>();
  assert(jianChars->load(jianPath));
  Composer jian(lm, contextModel, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, jianChars, 1);
  type(jian, "ru04");
  assert(jian.text() == "件" && jian.candidates(jian.segments().back())[0] == "件");
  std::remove(charsPath.c_str());
  std::remove(jianPath.c_str());

  // Tables of several groups, as the trained ones are: a lookup reads its key's group alone (on Linux
  // from the file, FileReads), and finds each record in it and no key between two records.
  {
    std::string groupsPath = tempPath("ComposerTest-groups.bin");
    std::vector<ProjectKey::Bigram::Pair> pairs;
    for (uint64_t i = 0; i < 3 * ProjectKey::Bigram::kGroup + 7; i++) pairs.push_back({2 * i + 1, static_cast<float>(i)});
    assert(ProjectKey::Bigram::save(groupsPath, {"第一"}, pairs));
    ProjectKey::Bigram groups;
    assert(groups.load(groupsPath));
    assert(!groups.log10Probability(0, 0));  // below the first key
    for (const ProjectKey::Bigram::Pair& pair : pairs) {
      assert(groups.log10Probability(0, static_cast<uint32_t>(pair.key)) == pair.log10Probability);
      assert(!groups.log10Probability(0, static_cast<uint32_t>(pair.key) + 1));
    }
    std::remove(groupsPath.c_str());

    // 一 followed by every other character after it: P(next | a character the model lacks, 一) is the pair's own value.
    std::string charGroupsPath = tempPath("ComposerTest-char-groups.bin");
    const uint64_t first = 0x4E00;
    tables = {};
    tables.unigrams = {{first, 0.01f}};
    tables.bigramContexts = {{first, 0.0f}};
    for (uint64_t i = 0; i < 2 * ProjectKey::CharModel::kGroup + 5; i++) {
      tables.bigrams.push_back({first << ProjectKey::CharModel::kBits | (first + 1 + 2 * i), static_cast<float>(i + 1) / 4096});
    }
    assert(ProjectKey::CharModel::save(charGroupsPath, tables));
    ProjectKey::CharModel charGroups;
    assert(charGroups.load(charGroupsPath));
    for (const Record& pair : tables.bigrams) {
      uint32_t next = static_cast<uint32_t>(pair.key & ((1u << ProjectKey::CharModel::kBits) - 1));
      assert(charGroups.probability(0x3400, static_cast<uint32_t>(first), next) == pair.value);
      assert(charGroups.probability(0x3400, static_cast<uint32_t>(first), next + 1) == 0);
    }
    std::remove(charGroupsPath.c_str());
  }

  // The sentence model. With zero weights every token is equally likely: P = (1 / vocabulary)
  // per character and for the end, alone, batched, or from the cache.
  std::string sentencePath = tempPath("ComposerTest-sentence.bin");
  WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, nullptr);
  auto uniform = std::make_shared<ProjectKey::SentenceModel>();
  // Exercise both ends of the dense range, a hole, and the sparse fallback.
  {
    std::vector<std::string> characters;
    for (uint32_t cp = 0x4E00; cp < 0x6400; ++cp) characters.push_back(ProjectKey::EncodeUtf8(cp));
    characters.push_back(ProjectKey::EncodeUtf8(0x9FFF));
    characters.push_back(ProjectKey::EncodeUtf8(0x20000));
    const std::string densePath = tempPath("ComposerTest-dense.bin");
    WriteSentenceModel(densePath, characters, nullptr);
    ProjectKey::SentenceModel dense;
    assert(dense.load(densePath));
    assert(dense.tokenId(0x4E00) == 5 && !dense.tokenId(0x6400));
    assert(dense.tokenId(0x9FFF) == 5 + 0x1600 && dense.tokenId(0x20000) == 6 + 0x1600);
    assert(dense.load(sentencePath));
    assert(!dense.tokenId(0x4E00) && !dense.tokenId(0x20000));
    std::remove(densePath.c_str());
  }
  assert(uniform->load(sentencePath));
  assert(!uniform->encode(ProjectKey::CharModel::CodePoints("候選人")));
  auto ids = [&](const ProjectKey::SentenceModel& model, const char* text) { return *model.encode(ProjectKey::CharModel::CodePoints(text)); };
  ProjectKey::SentenceModel::Cache cache;
  double single = uniform->log10Probabilities({ids(*uniform, "候選字")}, cache)[0];
  assert(std::abs(single - 4 * std::log10(1.0 / 9)) < 1e-4);
  // The bound can use a cached parent to score the differing token, but
  // must not launch a batch or allocate the unobserved suffix.
  const auto alternative = ids(*uniform, "候選自字");
  const auto computed = cache.computed;
  const auto batches = ProjectKey::SentenceModel::inferenceStats().batches;
  const double bound = uniform->cachedLog10Bound(alternative, cache);
  assert(cache.computed == computed && ProjectKey::SentenceModel::inferenceStats().batches == batches);
  assert(bound < 0 && bound >= uniform->log10Probabilities({alternative}, cache).front());
  std::vector<double> batched = uniform->log10Probabilities({ids(*uniform, "候選"), ids(*uniform, "候選字"), ids(*uniform, "自")}, cache);
  assert(std::abs(batched[1] - single) < 1e-6 && std::abs(batched[0] - 3 * std::log10(1.0 / 9)) < 1e-4);
  ProjectKey::SentenceModel::Cache fresh;
  assert(std::abs(uniform->log10Probabilities({ids(*uniform, "自")}, fresh)[0] - batched[2]) < 1e-6);
  // A model that reads 自 as far likelier everywhere reranks 候選字 into 候選自; without it, or
  // with the uniform one, the walk's own stays.
  // Files of their own: the earlier models still map theirs, which Windows will not let be rewritten.
  std::string favoringPath = tempPath("ComposerTest-sentence-favor.bin");
  WriteSentenceModel(favoringPath, {"候", "選", "字", "自"}, "自");
  auto favoring = std::make_shared<ProjectKey::SentenceModel>();
  assert(favoring->load(favoringPath));
  Composer reranked(lm, contextModel);
  reranked.setSentenceModel(favoring);
  type(reranked, "c.4vm03y4");
  assert(reranked.text() == "候選自");
  // A modest preference for 自 should not break 候選字 into 候選 + 自.
  // The stronger model above can still override the dictionary.
  {
    std::string weakPath = tempPath("ComposerTest-sentence-weak.bin");
    WriteSentenceModel(weakPath, {"候", "選", "字", "自"}, "自", /*logit=*/0x3E00);  // 1.5
    auto weak = std::make_shared<ProjectKey::SentenceModel>();
    assert(weak->load(weakPath));
    Composer intact(lm, contextModel);
    intact.setSentenceModel(weak);
    type(intact, "c.4vm03y4");
    assert(intact.text() == "候選字");
  }
  // The bigram favors 要睡, while the sentence model sees no pronunciation and favors 說.
  // A rare reading remains selectable even when the automatic reranker discounts it.
  {
    std::string sleepPath = tempPath("ComposerTest-sleep.bin");
    std::string speakPath = tempPath("ComposerTest-speak.bin");
    assert(ProjectKey::Bigram::save(sleepPath, {"要", "睡"}, {{1, -3.5f}}));
    WriteSentenceModel(speakPath, {"你", "不", "是", "要", "睡", "說", "稅", "水", "誰"}, "說");
    auto sleepModel = std::make_shared<ProjectKey::Bigram>();
    auto speakModel = std::make_shared<ProjectKey::SentenceModel>();
    assert(sleepModel->load(sleepPath) && speakModel->load(speakPath));
    Composer rare(lm, sleepModel);
    rare.setSentenceModel(speakModel);
    type(rare, "su31j4g4ul4gjo4");
    assert(rare.text() == "你不是要睡");
    assert(rare.choose(rare.segments().back(), "說", /*fromEnd=*/true));
    assert(rare.text() == "你不是要說");
    rare.clear();
    type(rare, "su31j4g4ul4gji ");
    assert(rare.text() == "你不是要說");
  }
  // Deferred, the key keeps the walk's own and leaves the reranking to refine().
  Composer deferred(lm, contextModel);
  deferred.setSentenceModel(favoring);
  deferred.setDeferredRerank(true);
  type(deferred, "c.4vm03y4");
  assert(deferred.text() == "候選字" && deferred.refinePending());
  assert(deferred.refine() && deferred.text() == "候選自" && !deferred.refinePending());
  assert(!deferred.refine());
  // What the model made of the words before stays while more are typed, or it would flash 候選字 at each key.
  type(deferred, "c.4");
  assert(deferred.text().starts_with("候選自") && deferred.readingCount() == 4 && deferred.refinePending());
  assert(deferred.insertPunctuation('<') && deferred.text().starts_with("候選自"));
  assert(deferred.backspace() && deferred.backspace() && deferred.text() == "候選自");
  // A pick is not held back by it.
  type(deferred, "c.4");
  deferred.refine();
  assert(deferred.choose(deferred.segments()[1], "字") && deferred.text().starts_with("候選字"));
  // Nor is it shown for the same keys typed anew.
  deferred.clear();
  type(deferred, "c.4vm03y4");
  assert(deferred.text() == "候選字");
  // Sent from the front, the rest stays as it was.
  type(deferred, "c.4vm03y4");
  deferred.refine();
  assert(deferred.text() == "候選自候選自" && deferred.popFront(3) == "候選自" && deferred.text() == "候選自");
  // Nor does learning a pick bring the walk's own back before it.
  deferred.clear();
  deferred.setUserChoices(std::make_shared<ProjectKey::UserChoices>());
  type(deferred, "c.4vm03y4c.4vm03y4");
  deferred.refine();
  assert(deferred.choose(deferred.segments().back(), "字") && deferred.text() == "候選自候選字");
  type(deferred, "c.4");
  assert(deferred.text().starts_with("候選自候選字"));
  deferred.setUserChoices(nullptr);
  deferred.setSentenceModel(nullptr);
  // 拼音 shares it.
  {
    Composer pinyin(lm, contextModel, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight, nullptr,
                    true, false, false, Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), ProjectKey::Romanization::kHanyu);
    pinyin.setSentenceModel(favoring);
    pinyin.setDeferredRerank(true);
    type(pinyin, "hou4xuan3zi4");
    assert(pinyin.text() == "候選字" && pinyin.refine() && pinyin.text() == "候選自");
    type(pinyin, "hou4");
    assert(pinyin.text().starts_with("候選自") && pinyin.readingCount() == 4 && pinyin.refinePending());
    while (!pinyin.isEmpty()) pinyin.backspace();
    type(pinyin, "hou4xuan3zi4");
    assert(pinyin.text() == "候選字");
  }
  // ， is outside the model's vocabulary: it stays and reads as [UNK], and the rest is still reranked.
  std::string unreadPath = tempPath("ComposerTest-sentence-unread.bin");
  WriteSentenceModel(unreadPath, {"候", "選", "字", "自"}, "字");
  auto unreadModel = std::make_shared<ProjectKey::SentenceModel>();
  assert(unreadModel->load(unreadPath));
  Composer unreadComposer(lm, contextModel);
  type(unreadComposer, "c.4vm03");
  assert(unreadComposer.insertPunctuation('<'));
  type(unreadComposer, "y4");
  assert(unreadComposer.text() == "候選，自");
  unreadComposer.setSentenceModel(unreadModel);
  assert(unreadComposer.text() == "候選，字");
  // #130: digits are no [UNK] but end a sentence, so that what follows them starts one, as in training.
  {
    std::string startPath = tempPath("ComposerTest-sentence-start.bin");
    WriteSentenceModel(startPath, {"候", "選", "字", "自"}, "[CLS]", 0x4800, "字");  // 字 only where a sentence starts
    auto startModel = std::make_shared<ProjectKey::SentenceModel>();
    assert(startModel->load(startPath));
    unreadComposer.setSentenceModel(startModel);
    assert(unreadComposer.text() == "候選，自");
    for (const char* number : {"1", "12", "１２", "3.5"}) {
      unreadComposer.clear();
      type(unreadComposer, "c.4vm03");
      for (uint32_t digit : ProjectKey::CharModel::CodePoints(number)) assert(unreadComposer.insertLiteral(ProjectKey::EncodeUtf8(digit)));
      type(unreadComposer, "y4");
      assert(unreadComposer.text() == std::string("候選") + number + "字");
    }
    unreadComposer.setSentenceModel(nullptr);
    startModel.reset();
    std::remove(startPath.c_str());
  }
  unreadComposer.setSentenceModel(nullptr);
  unreadModel.reset();
  std::remove(unreadPath.c_str());
  // ㎅ is the dictionary's only word for ㄑㄧㄢ-ㄨㄟˋ-ㄩㄢˊ-ㄗㄨˇ: the walk takes Han words for it, and ㎅ is still offered.
  for (Composer* symbols : {&composer, &withoutChars}) {
    symbols->clear();
    type(*symbols, "fu0 jo4m06yj3");
    assert(symbols->text().find("㎅") == std::string::npos);
    std::vector<std::string> offered = symbols->candidates(symbols->segments().back(), /*fromEnd=*/true);
    assert(std::find(offered.begin(), offered.end(), "㎅") != offered.end());
  }
  // A typing key's walk takes the states of the walk before it; setting the text before the
  // composition makes the walk start over. The words are the same either way, at every key.
  Composer kept(lm, contextModel), restarted(lm, contextModel);
  for (char key : std::string("ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3")) {
    type(kept, std::string(1, key));
    type(restarted, std::string(1, key));
    restarted.setTextBefore("");
    assert(kept.text() == restarted.text());
  }
  // One syllable alone has no sentence to read: the walk's word stays.
  Composer unranked(lm, contextModel);
  type(unranked, "y4");
  assert(unranked.text() == "自");
  std::string favoringOtherPath = tempPath("ComposerTest-sentence-other.bin");
  WriteSentenceModel(favoringOtherPath, {"候", "選", "字", "自"}, "字");
  auto favoringOther = std::make_shared<ProjectKey::SentenceModel>();
  assert(favoringOther->load(favoringOtherPath));
  unranked.setSentenceModel(favoringOther);
  assert(unranked.text() == "自");
  // With Han text before the caret, even a single syllable has sentence context to rerank with.
  unranked.setTextBefore("候選");
  assert(unranked.text() == "字");
  // What a read leaves in the cache answers what comes next: every token alike for the uniform model, 自
  // far above 字 for the one favoring it. A sentence the cache no longer has (never read, or dropped past
  // kCacheSize) is read again rather than answered with NaN.
  assert(std::abs(uniform->log10Next(ids(*uniform, "候選字"), 2, ids(*uniform, "字")[0], cache) - std::log10(1.0 / 9)) < 1e-4);
  assert(std::abs(uniform->log10Next(ids(*uniform, "選候"), 1, ids(*uniform, "候")[0], cache) - std::log10(1.0 / 9)) < 1e-4);
  ProjectKey::SentenceModel::Cache favoringCache;
  favoring->log10Probabilities({ids(*favoring, "候選")}, favoringCache);
  assert(favoring->log10Next(ids(*favoring, "候選"), 2, ids(*favoring, "自")[0], favoringCache) >
         favoring->log10Next(ids(*favoring, "候選"), 2, ids(*favoring, "字")[0], favoringCache) + 3);
  // A first token's odds need only [CLS], which load() read: a fresh cache runs no batch for them.
  {
    ProjectKey::SentenceModel::Cache start;
    const auto batches = ProjectKey::SentenceModel::inferenceStats().batches;
    assert(favoring->log10Next(ids(*favoring, "字"), 0, ids(*favoring, "自")[0], start) >
           favoring->log10Next(ids(*favoring, "字"), 0, ids(*favoring, "字")[0], start) + 3);
    assert(ProjectKey::SentenceModel::inferenceStats().batches == batches);
  }
  // Shared prefixes span several batches and exceed the cache. Every
  // sentence score must still include each edge and the end token once.
  {
    const auto alphabet = ids(*favoring, "候選字自");
    std::vector<std::vector<uint32_t>> paths;
    for (int n = 0; n < 256; ++n) {
      std::vector<uint32_t> path;
      for (int shift = 0; shift < 8; shift += 2) path.push_back(alphabet[(n >> shift) & 3]);
      paths.push_back(std::move(path));
    }
    paths.push_back({});
    paths.push_back(paths.front());
    ProjectKey::SentenceModel::Cache shared;
    const auto scores = favoring->log10Probabilities(paths, shared);
    for (size_t i = 0; i < paths.size(); ++i) {
      ProjectKey::SentenceModel::Cache isolated;
      double expected = 0;
      for (size_t j = 0; j <= paths[i].size(); ++j) {
        const auto next = j == paths[i].size() ? ProjectKey::SentenceModel::kEndToken : paths[i][j];
        expected += favoring->log10Next(paths[i], j, next, isolated);
      }
      assert(std::abs(scores[i] - expected) < 1e-5);
    }
  }
  // 誓 is far down ㄕˋ, past the words the walk takes up at a place, so none of its paths has it: the
  // model, asked what it expects there, proposes it.
  std::string proposingPath = tempPath("ComposerTest-sentence-propose.bin");
  WriteSentenceModel(proposingPath, {"候", "選", "是", "事", "市", "式", "示", "視", "世", "士", "識", "試", "誓"}, "誓");
  auto proposing = std::make_shared<ProjectKey::SentenceModel>();
  assert(proposing->load(proposingPath));
  Composer proposed(lm, contextModel);
  proposed.setSentenceModel(proposing);
  type(proposed, "c.4vm03g4");
  assert(proposed.text() == "候選誓");
  proposed.setSentenceModel(nullptr);
  proposing.reset();
  std::remove(proposingPath.c_str());
  // A model too weak to change the sentence still moves 誓 up the candidates of its syllable.
  {
    auto placeOf = [](Composer& composer, const char* word) {
      std::vector<std::string> offered = composer.candidates(composer.segments().back());
      return std::find(offered.begin(), offered.end(), word) - offered.begin();
    };
    Composer plain(lm, contextModel);
    type(plain, "c.4vm03g4");
    std::string leaningPath = tempPath("ComposerTest-sentence-lean.bin");
    WriteSentenceModel(leaningPath, {"候", "選", "是", "事", "市", "式", "示", "視", "世", "士", "識", "試", "誓"}, "誓", /*logit=*/0x3E00);
    auto leaning = std::make_shared<ProjectKey::SentenceModel>();
    assert(leaning->load(leaningPath));
    Composer leaned(lm, contextModel);
    leaned.setSentenceModel(leaning);
    type(leaned, "c.4vm03g4");
    assert(leaned.text() == plain.text() && placeOf(leaned, "誓") < placeOf(plain, "誓"));
    leaned.setSentenceModel(nullptr);
    std::remove(leaningPath.c_str());
  }
  // 開的 is one word of the dictionary: 得 for its 的 is a word it does not have, read on the model's word.
  std::string particlePath = tempPath("ComposerTest-sentence-particle.bin");
  WriteSentenceModel(particlePath, {"候", "選", "後", "侯", "開", "的", "地", "得"}, "得");
  auto particleModel = std::make_shared<ProjectKey::SentenceModel>();
  assert(particleModel->load(particlePath));
  Composer particle(lm, contextModel);
  particle.setSentenceModel(particleModel);
  type(particle, "c.4vm03d9 2k7");
  assert(particle.text() == "候選開得");
  particle.setSentenceModel(nullptr);
  // Alone, 開的 leads its other writings by more than the confidence gate asks: its 的 is still read.
  Composer sure(lm, contextModel);
  sure.setSentenceModel(particleModel);
  type(sure, "d9 2k7");
  assert(sure.text() == "開得");
  sure.setSentenceModel(nullptr);
  particleModel.reset();
  std::remove(particlePath.c_str());
  // ㄇㄛˋ ㄒㄧㄚˊ ㄇㄛˋ ㄈㄨˋ ㄉㄜ˙: 附得 inside 末峽末附得 is a walk path cut past kSentencePaths before the model
  // reads, and 末峽末負得 (得 for the walk's 的) is adopted after the paths. That takes the one round of
  // proposals (kSentenceProposalRounds): 末峽末附得, proposed only from 末峽末負得, is not read.
  std::string cutPath = tempPath("ComposerTest-sentence-cut.bin");
  WriteSentenceModel(cutPath, {"末", "峽", "負", "父", "復", "富", "副", "付", "附", "婦", "複", "覆", "赴", "的", "得", "地"}, "得");
  auto cutModel = std::make_shared<ProjectKey::SentenceModel>();
  assert(cutModel->load(cutPath));
  Composer cut(lm, contextModel);
  cut.setSentenceModel(cutModel);
  type(cut, "ai4vu86ai4zj42k7");
  assert(cut.text() == "末峽末負得");
  cut.setSentenceModel(nullptr);
  cutModel.reset();
  std::remove(cutPath.c_str());
  // 試 put in place of 是 is scored as the walk scores 試他, not by its best path, 試祂, whose pair 試他 lacks:
  // the model's liking of 試 (logit 1, x3 = 1.30) is short of that walk score (1.52 below 是他), logit 1.5 (1.95) is not.
  std::string pairPath = tempPath("ComposerTest-pair.bin");
  std::string mildPath = tempPath("ComposerTest-sentence-mild.bin"), firmPath = tempPath("ComposerTest-sentence-firm.bin");
  {
    assert(ProjectKey::Bigram::save(pairPath, {"試", "祂"}, {{0ull << 32 | 1, -1.6f}}));
    auto pairModel = std::make_shared<ProjectKey::Bigram>();
    assert(pairModel->load(pairPath));
    WriteSentenceModel(mildPath, {"是", "事", "試", "他"}, "試", 0x3C00);
    WriteSentenceModel(firmPath, {"是", "事", "試", "他"}, "試", 0x3E00);
    auto mild = std::make_shared<ProjectKey::SentenceModel>(), firm = std::make_shared<ProjectKey::SentenceModel>();
    assert(mild->load(mildPath) && firm->load(firmPath));
    Composer exact(lm, pairModel);
    type(exact, "g4w8 ");
    assert(exact.text() == "是他");
    exact.setSentenceModel(mild);
    assert(exact.text() == "是他");
    exact.setSentenceModel(firm);
    assert(exact.text() == "試他");
    exact.setSentenceModel(nullptr);
  }
  std::remove(pairPath.c_str());
  std::remove(mildPath.c_str());
  std::remove(firmPath.c_str());
  // A change the model reads no better beside the walk's own words may read better beside the best path's: with 字
  // favored and 後 likely only after it, 自候選 becomes 字候選, joined with 自後選's 後 (a sentence no walk path has).
  std::string followPath = tempPath("ComposerTest-sentence-follow.bin");
  WriteSentenceModel(followPath, {"自", "字", "候", "後", "選"}, "字", 0x4800, "後");
  auto followModel = std::make_shared<ProjectKey::SentenceModel>();
  assert(followModel->load(followPath));
  Composer follow(lm, contextModel);
  type(follow, "y4c.4vm03");
  assert(follow.text() == "自候選");
  follow.setSentenceModel(followModel);
  assert(follow.text() == "字後選");
  follow.setSentenceModel(nullptr);
  followModel.reset();
  std::remove(followPath.c_str());
  // Covered 1+1 bigram lift is discounted during sentence reranking so a real 2-char word (支撐)
  // is not split into two single characters (之稱) by a common 1+1 bigram (之 -> 稱), while an
  // explicit user choice still wins.
  std::string flatPath = tempPath("ComposerTest-sentence-flat.bin");
  {
    std::string splitPath = tempPath("ComposerTest-split.bin");
    {
      assert(ProjectKey::Bigram::save(splitPath, {"之", "稱"}, {{0ull << 32 | 1, -1.0f}}));
      auto splitBigram = std::make_shared<ProjectKey::Bigram>();
      assert(splitBigram->load(splitPath));
      WriteSentenceModel(flatPath, {"支", "撐", "之", "稱", "知", "成", "城", "程"}, nullptr);
      auto flat = std::make_shared<ProjectKey::SentenceModel>();
      assert(flat->load(flatPath));
      Composer split(lm, splitBigram);
      type(split, "5 t/ ");
      assert(split.text() == "之稱");  // without sentence model, the 1+1 bigram splits it
      split.setSentenceModel(flat);
      assert(split.text() == "支撐" && split.segments().size() == 1);
      assert(split.choose(split.segments().back(), "稱", /*fromEnd=*/true));
      assert(split.text().ends_with("稱"));
    }
    std::remove(splitPath.c_str());
  }
  reranked.setSentenceModel(uniform);
  assert(reranked.text() == "候選字");
  reranked.setSentenceModel(nullptr);
  unranked.setSentenceModel(nullptr);
  uniform.reset();
  favoring.reset();
  favoringOther.reset();
  assert(reranked.text() == "候選字");
  std::remove(sentencePath.c_str());
  std::remove(favoringPath.c_str());
  std::remove(favoringOtherPath.c_str());
  std::remove(flatPath.c_str());
  std::remove(contextPath.c_str());

  // What the user typed: with no context or character model, 程式 learned from committed
  // text beats the dictionary's 城市.
  auto personal = std::make_shared<ProjectKey::PersonalModel>();
  Composer unlearned(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                     nullptr, Composer::kCharWeight, personal);
  type(unlearned, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(unlearned.text().find("的程式") == std::string::npos);
  for (int i = 0; i < 50; i++) personal->learn("我們把舊的程式重構成模組。");
  Composer learned(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                   nullptr, Composer::kCharWeight, personal);
  type(learned, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(learned.text().find("的程式") != std::string::npos);
  // Saved and loaded, the counts score the same; a missing file loads as empty.
  std::string personalPath = tempPath("ComposerTest-personal/personal.txt");
  assert(personal->save(personalPath));
#ifndef _WIN32
  // Only the user may read it.
  using std::filesystem::perms;
  assert(std::filesystem::status(personalPath).permissions() == (perms::owner_read | perms::owner_write));
  assert(std::filesystem::status(std::filesystem::path(personalPath).parent_path()).permissions() == perms::owner_all);
#endif
  ProjectKey::PersonalModel loaded;
  assert(loaded.load(personalPath) && !loaded.empty());
  auto c = [](const char* utf8) { return ProjectKey::CharModel::CodePoints(utf8)[0]; };
  assert(loaded.blend(1e-4, c("的"), c("程"), c("式")) == personal->blend(1e-4, c("的"), c("程"), c("式")));
  assert(personal->blend(1e-4, c("的"), c("程"), c("式")) > 0.5);
  // What was typed once fades after enough more is typed: the counts are halved every kHalfLife triples,
  // and the number learned since the last halving is kept in the file.
  ProjectKey::PersonalModel fading;
  fading.learn("我們");
  assert(fading.blend(1e-4, ProjectKey::CharModel::kBoundary, c("我"), c("們")) > 1e-4);
  for (uint64_t learned = 0; learned < ProjectKey::PersonalModel::kHalfLife; learned += 3) fading.learn("你好");
  assert(fading.blend(1e-4, ProjectKey::CharModel::kBoundary, c("我"), c("們")) == 1e-4);  // the 我們 typed once is gone
  assert(fading.blend(1e-4, ProjectKey::CharModel::kBoundary, c("你"), c("好")) > 1e-4);   // the 你好 typed often is not
  // Grow through multiple probe-table sizes, then remove a batch with
  // duplicates. All remaining counts and both backoff levels must survive.
  ProjectKey::PersonalModel edited;
  for (uint32_t i = 0; i < 1024; ++i) {
    std::string word = "今天";
    ProjectKey::AppendUtf8(word, 0x4e00 + i);
    edited.learn(word);
  }
  assert(edited.counts().size() == 2050);
  auto beforeForget = edited.version();
  assert(edited.forget({"今天一", "今天一", "今天丁", "bad input"}));
  assert(!edited.forget({"今天一", "今天丁"}));
  assert(edited.version() == beforeForget + 1);
  assert(edited.counts().size() == 2048);
  auto score = [&](uint32_t next) { return edited.blend(0, c("今"), c("天"), next); };
  assert(score(0x4e00) == 0 && score(0x4e01) == 0);
  const double weight = 1022.0 / (1022 + ProjectKey::PersonalModel::kConfidence);
  for (uint32_t i = 2; i < 1024; ++i) {
    assert(std::abs(score(0x4e00 + i) - (2 - weight) * weight / 1022) < 1e-15);
  }
  assert(edited.save(personalPath));
  assert(loaded.load(personalPath) && loaded.counts() == edited.counts());
  edited.clear();
  assert(edited.empty() && score(0x4e02) == 0);
  edited.learn("今天一");
  assert(edited.counts().size() == 4 && score(0x4e00) > 0);
  std::remove(personalPath.c_str());
  assert(loaded.load(personalPath) && loaded.empty());

  // The user model: after choosing 列 following 第一 once, the next walk keeps it.
  auto userModel = ProjectKey::NewUserModel();
  Composer learning(lm, nullptr, userModel);
  type(learning, "2u4u xu,4g6");
  const ProjectKey::Segment* hunt = nullptr;
  for (const auto& segment : learning.segments()) {
    if (segment.text == "獵食") hunt = &segment;
  }
  assert(hunt && learning.choose(*hunt, "列"));
  assert(learning.text().rfind("第一列", 0) == 0);
  learning.clear();
  type(learning, "2u4u xu,4g6");
  assert(learning.text().rfind("第一列", 0) == 0);
  // Other contexts are unaffected.
  learning.clear();
  type(learning, "xu,4g6");
  assert(learning.text() == "獵食");
  // Punctuation picked is not learned: ， stays the comma.
  assert(learning.insertPunctuation('<') && learning.text() == "獵食，");
  std::vector<std::string> commas = learning.candidates(learning.segments().back());
  auto otherComma = std::find_if(commas.begin(), commas.end(), [](const std::string& comma) { return comma != "，"; });
  assert(otherComma != commas.end() && learning.choose(learning.segments().back(), *otherComma));
  learning.clear();
  type(learning, "xu,4g6");
  assert(learning.insertPunctuation('<') && learning.text() == "獵食，");

  // 近似音: ㄗㄨㄥˇ also offers the words of ㄓㄨㄥˇ, after its own; ㄗㄥˇ those of ㄗㄣˇ. Not unless asked.
  {
    auto offered = [&](Composer& c, const std::string& keys, const std::string& reading) {
      c.clear();
      type(c, keys);
      const Segment* segment = find(c, reading);
      assert(segment);
      return c.candidates(*segment);
    };
    auto has = [](const std::vector<std::string>& values, const std::string& value) {
      return std::find(values.begin(), values.end(), value) != values.end();
    };
    Composer fuzzy(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight,
                   nullptr, /*abbreviated=*/true, /*omitTones=*/false, /*fuzzy=*/true);
    std::vector<std::string> exact = offered(composer, "yj/3", "ㄗㄨㄥˇ");
    std::vector<std::string> near = offered(fuzzy, "yj/3", "ㄗㄨㄥˇ");
    assert(!has(exact, "種") && has(near, "種") && has(near, "總"));
    assert(near[0] == exact[0] && std::find(near.begin(), near.end(), "種") - near.begin() > std::find(near.begin(), near.end(), "總") - near.begin());
    assert(!has(offered(composer, "y/3", "ㄗㄥˇ"), "怎") && has(offered(fuzzy, "y/3", "ㄗㄥˇ"), "怎"));
    // A word of a near sound is not what the typed syllables read as, so it has no reading to add to the user's words.
    fuzzy.clear();
    type(fuzzy, "y/3");
    const Segment* typed = find(fuzzy, "ㄗㄥˇ");
    assert(typed && fuzzy.readingOf(*typed, "怎", false).empty() && fuzzy.readingOf(*typed, "增", false).empty());
  }

  // Excluding the only word of a syllable: it does not go back in, and the cursor stays inside
  // the composition, so the next key edits it rather than past its end.
  {
    std::string excluded = tempPath("ComposerTest-exclude.txt");
    std::ofstream(excluded) << "且 ㄑㄧㄝˇ\n";
    Composer alone(lm);
    type(alone, "su3fu,3");  // 你且
    assert(alone.readingCount() == 2 && alone.cursor() == 2);
    lm->loadUserPhrases("", excluded);
    alone.reloadWords();
    assert(alone.readingCount() == 1 && alone.cursor() == 1);
    type(alone, "ji3");
    assert(alone.readingCount() == 2);
    lm->loadUserPhrases("", "");
    std::filesystem::remove(excluded);
  }

  // A user file's line McBopomofo would skip without a word is named (McBopomofo #650, #242):
  // 一 typed for ㄧ, or more syllables than a word spans. Comments, CRLF and _punctuation_ readings are fine.
  {
    using ProjectKey::Romanization;
    std::string phrases = tempPath("ComposerTest-phrases.txt");
    std::ofstream(phrases, std::ios::binary) << "# 註解 ㄓㄨˋ\r\n輕量 ㄑㄧㄥ-ㄌㄧㄤˋ\r\n# _punctuation_#\r\n輕量 ㄑㄧㄥ-ㄌ一ㄤˋ\r\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 4 行的注音「ㄑㄧㄥ-ㄌ一ㄤˋ」無法辨識，不會出現");
    std::ofstream(phrases, std::ios::binary) << "輕量 ㄑㄧㄥ-ㄌㄧㄤˋ\n一二三四五六七八九 ㄧ-ㄦˋ-ㄙㄢ-ㄙˋ-ㄨˇ-ㄌㄧㄡˋ-ㄑㄧ-ㄅㄚ-ㄐㄧㄡˇ\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 2 行超過 8 個字，不會出現");
    std::ofstream(phrases, std::ios::binary) << "輕量 ㄑㄧㄥ-ㄌㄧㄤˋ\n" << "$$$$ _punctuation_#\n" << "嗎 ㄇㄚ˙\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem().empty());
    // Spelled in the romanization typed with: a tone digit (1 the first) gives the syllable's, none stands for any;
    // Hanyu entries survive changes of input method.
    std::ofstream(phrases, std::ios::binary) << "小鍵 xiao3-jian4\n鍵盤王 Jian-pan1-wang\n# 註解 zhu4-jie3\n";
    lm->loadUserPhrases(phrases, "", Romanization::kHanyu);
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵") && !lm->isUserPhrase("ㄒㄧㄠ-ㄐㄧㄢˋ", "小鍵"));
    assert(lm->isUserPhrase("ㄐㄧㄢ-ㄆㄢ-ㄨㄤˊ", "鍵盤王") && lm->isUserPhrase("ㄐㄧㄢˋ-ㄆㄢ-ㄨㄤˋ", "鍵盤王"));
    assert(!lm->isUserPhrase("ㄐㄧㄢˋ-ㄆㄢˊ-ㄨㄤˊ", "鍵盤王"));
    lm->loadUserPhrases(phrases, "", Romanization::kWadeGiles);
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    std::ofstream(phrases) << "小鍵 xiao3-jian4 @pinyin\n小健 xiao3-jian4 @zhuyin\n";
    lm->loadUserPhrases(phrases, "");
    assert(!lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵") && lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小健"));
    lm->loadUserPhrases(phrases, "", Romanization::kXiaohe);
    assert(lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵") && !lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小健"));
    std::ofstream(phrases, std::ios::binary) << "小鍵 hsiao3-chien4\n";
    lm->loadUserPhrases(phrases, "", Romanization::kWadeGiles);
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    // A Simplified character is offered as the user's own, or when excluding the others leaves nothing else.
    auto offers = [&](const std::string& word) {
      auto unigrams = lm->getUnigrams("ㄍㄜ˙");
      return std::any_of(unigrams.begin(), unigrams.end(), [&](const auto& unigram) { return unigram.value() == word; });
    };
    assert(!offers("个"));
    std::ofstream(phrases) << "个 ㄍㄜ˙\n";
    lm->loadUserPhrases(phrases, "");
    assert(offers("个") && offers("個"));
    std::ofstream(phrases) << "個 ㄍㄜ˙\n亇 ㄍㄜ˙\n";
    lm->loadUserPhrases("", phrases);
    assert(lm->hasUnigrams("ㄍㄜ˙") && offers("个") && !offers("個"));
    Composer hanyu(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight, nullptr,
                   true, false, false, Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), Romanization::kHanyu);
    type(hanyu, "ge5");
    assert(hanyu.text() == "个");
    lm->loadUserPhrases("", "");
    std::filesystem::remove(phrases);
  }

  // Word-only user phrases (issue #51): infer readings from the dictionary using multi-char
  // sub-phrase DP (disambiguating polyphones) and single-char fallback, for both phrases.txt
  // and exclude-phrases.txt, in Zhuyin and romanized layouts alike.
  {
    using ProjectKey::Romanization;
    std::string phrases = tempPath("ComposerTest-wordonly.txt");
    std::string excluded = tempPath("ComposerTest-wordonly-exclude.txt");
    std::ofstream(phrases, std::ios::binary)
        << "# 人名清單\r\n"
        << "林曉楓\r\n"
        << "小音樂廳\n"
        << "大銀行家\n"
        << "新重慶\n"
        << "林長風\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem().empty());
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));
    assert(lm->isUserPhrase("ㄒㄧㄠˇ-ㄧㄣ-ㄩㄝˋ-ㄊㄧㄥ", "小音樂廳"));
    assert(!lm->isUserPhrase("ㄒㄧㄠˇ-ㄧㄣ-ㄌㄜˋ-ㄊㄧㄥ", "小音樂廳"));
    assert(lm->isUserPhrase("ㄉㄚˋ-ㄧㄣˊ-ㄏㄤˊ-ㄐㄧㄚ", "大銀行家"));
    assert(lm->isUserPhrase("ㄒㄧㄣ-ㄔㄨㄥˊ-ㄑㄧㄥˋ", "新重慶"));
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄔㄤˊ-ㄈㄥ", "林長風"));

    // Works in romanized layouts too without changing the file.
    lm->loadUserPhrases(phrases, "", Romanization::kHanyu);
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    // Explicit reading overrides the inferred polyphone reading.
    std::ofstream(phrases, std::ios::binary) << "林長風 ㄌㄧㄣˊ-ㄓㄤˇ-ㄈㄥ\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem().empty() && lm->isUserPhrase("ㄌㄧㄣˊ-ㄓㄤˇ-ㄈㄥ", "林長風"));
    assert(!lm->isUserPhrase("ㄌㄧㄣˊ-ㄔㄤˊ-ㄈㄥ", "林長風"));

    // Single-character word-only line and trailing whitespace.
    std::ofstream(phrases, std::ios::binary) << "楓\n林曉楓   \n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem().empty());
    assert(lm->isUserPhrase("ㄈㄥ", "楓"));
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    // exclude-phrases.txt also supports word-only lines with sub-phrase disambiguation.
    std::ofstream(excluded, std::ios::binary) << "音樂廳\n";
    lm->loadUserPhrases("", excluded);
    assert(lm->userPhrasesProblem().empty());
    auto hasWord = [&](const std::string& reading, const std::string& word) {
      for (const auto& u : lm->getUnigrams(reading)) {
        if (u.value() == word) return true;
      }
      return false;
    };
    assert(!hasWord("ㄧㄣ-ㄩㄝˋ-ㄊㄧㄥ", "音樂廳"));

    // Error reporting: > 8 chars, unknown/non-Han char in phrases.txt and exclude-phrases.txt.
    std::ofstream(phrases, std::ios::binary) << "林曉楓\n一二三四五六七八九\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 2 行超過 8 個字，不會出現");
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    std::ofstream(phrases, std::ios::binary) << "林X楓\n林曉楓\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 1 行的「X」查不到讀音，請手動附上注音，否則不會出現");
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    // Mixed error-line ordering without line-number drift.
    std::ofstream(phrases, std::ios::binary) << "輕量 ㄑㄧㄥ-ㄌ一ㄤˋ\n林X楓\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 1 行的注音「ㄑㄧㄥ-ㄌ一ㄤˋ」無法辨識，不會出現");

    std::ofstream(phrases, std::ios::binary) << "林曉楓\n林X楓\n輕量 ㄑㄧㄥ-ㄌ一ㄤˋ\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 2 行的「X」查不到讀音，請手動附上注音，否則不會出現");
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    std::ofstream(phrases, std::ios::binary) << "林X楓\n林曉楓\n輕量 ㄑㄧㄥ-ㄌ一ㄤˋ\n";
    lm->loadUserPhrases(phrases, "");
    assert(lm->userPhrasesProblem() == "自訂詞第 1 行的「X」查不到讀音，請手動附上注音，否則不會出現");
    assert(lm->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    std::ofstream(excluded, std::ios::binary) << "林X楓\n";
    lm->loadUserPhrases("", excluded);
    assert(lm->userPhrasesProblem() == "排除詞第 1 行的「X」查不到讀音，請手動附上注音，否則不會出現");

    // Excluded file error reports when phrases has no error, and clears cleanly when fixed.
    std::ofstream(phrases, std::ios::binary) << "林曉楓\n";
    std::ofstream(excluded, std::ios::binary) << "一二三四五六七八九\n";
    lm->loadUserPhrases(phrases, excluded);
    assert(lm->userPhrasesProblem() == "排除詞第 1 行超過 8 個字，不會出現");
    std::ofstream(excluded, std::ios::binary) << "音樂廳\n";
    lm->loadUserPhrases(phrases, excluded);
    assert(lm->userPhrasesProblem().empty());

    // Japanese lexicon does not infer readings for word-only lines.
    auto jp = std::make_shared<ProjectKey::Lexicon>();
    jp->setJapanese();
    std::ofstream(phrases, std::ios::binary) << "林曉楓\n";
    jp->loadUserPhrases(phrases, "");
    assert(jp->userPhrasesProblem().empty() && !jp->isUserPhrase("ㄌㄧㄣˊ-ㄒㄧㄠˇ-ㄈㄥ", "林曉楓"));

    lm->loadUserPhrases("", "");
    std::filesystem::remove(phrases);
    std::filesystem::remove(excluded);
  }

  // McBopomofo's input macros, in its forms, at 2026-11-11 (a Wednesday) 20:06:21.
  {
    std::tm now{};
    now.tm_year = 2026 - 1900;
    now.tm_mon = 10;
    now.tm_mday = 11;
    now.tm_hour = 20;
    now.tm_min = 6;
    now.tm_sec = 21;
    auto macro = [&now](const std::string& name) { return ProjectKey::ConvertMacro("MACRO@" + name, now); };
    assert(macro("DATE_TODAY_SHORT") == "2026/11/11");
    assert(macro("DATE_TODAY_MEDIUM") == "2026年11月11日");
    assert(macro("DATE_TODAY_MEDIUM_ROC") == "民國115年11月11日");
    assert(macro("DATE_TODAY_MEDIUM_CHINESE") == "2026年十月初三");
    assert(macro("DATE_TODAY_MEDIUM_JAPANESE") == "令和8年11月11日");
    assert(macro("DATE_TODAY_WEEKDAY_SHORT") == "週三");
    assert(macro("DATE_TODAY_WEEKDAY") == "星期三");
    assert(macro("DATE_TODAY2_WEEKDAY") == "禮拜三");
    assert(macro("DATE_TODAY_WEEKDAY_JAPANESE") == "水曜日");
    assert(macro("DATE_YESTERDAY_MEDIUM") == "2026年11月10日" && macro("DATE_YESTERDAY2_WEEKDAY") == "禮拜二");
    assert(macro("DATE_TOMORROW_SHORT") == "2026/11/12" && macro("DATE_TOMORROW2_WEEKDAY") == "禮拜四");
    assert(macro("THIS_YEAR_PLAIN") == "2026年" && macro("THIS_YEAR_PLAIN_WITH_ERA") == "西元2026年");
    assert(macro("THIS_YEAR_ROC") == "民國115年" && macro("LAST_YEAR_ROC") == "民國114年");
    assert(macro("THIS_YEAR_JAPANESE") == "令和8年" && macro("NEXT_YEAR_JAPANESE") == "令和9年");
    assert(macro("DATE_TODAY_MEDIUM_JUCHE") == "主體115年11月11日" && macro("THIS_YEAR_JUCHE") == "主體115年");
    assert(macro("THIS_YEAR_GANZHI") == "丙午年" && macro("LAST_YEAR_GANZHI") == "乙巳年");
    assert(macro("THIS_YEAR_CHINESE_ZODIAC") == "火馬年" && macro("NEXT_YEAR_CHINESE_ZODIAC") == "火羊年");
    assert(macro("TIME_NOW_SHORT") == "晚上8:06" && macro("TIME_NOW_MEDIUM") == "晚上8:06:21");
    assert(macro("TIME_NOW_24") == "20:06" && macro("TIME_NOW_JAPANESE") == "20時6分" && macro("TIME_NOW_12_JAPANESE") == "午後8時6分");
    assert(macro("TIMEZONE_STANDARD") == "MACRO@TIMEZONE_STANDARD" && macro("NO_SUCH") == "MACRO@NO_SUCH");
    assert(ProjectKey::ConvertMacro("今天", now) == "今天");
    now.tm_hour = 0;
    assert(macro("TIME_NOW_SHORT") == "凌晨12:06" && macro("TIME_NOW_12_JAPANESE") == "午前0時6分");
    now.tm_hour = 12;
    assert(macro("TIME_NOW_SHORT") == "中午12:06" && macro("TIME_NOW_12_JAPANESE") == "午後0時6分");
    now.tm_min = 0;  // on the hour, no 0分
    assert(macro("TIME_NOW_JAPANESE") == "12時" && macro("TIME_NOW_24") == "12:00");
    now.tm_mon = 11;
    now.tm_mday = 31;
    assert(macro("DATE_TOMORROW_SHORT") == "2027/1/1");
    // The Chinese year, which starts 2026-02-17, and its leap months; a Japanese era's first year.
    now.tm_mon = 1;
    now.tm_mday = 16;
    assert(macro("DATE_TODAY_MEDIUM_CHINESE") == "2025年臘月廿九" && macro("DATE_TOMORROW_MEDIUM_CHINESE") == "2026年正月初一");
    now.tm_year = 2025 - 1900;
    now.tm_mon = 6;
    now.tm_mday = 25;
    assert(macro("DATE_TODAY_MEDIUM_CHINESE") == "2025年閏六月初一" && macro("DATE_YESTERDAY_MEDIUM_CHINESE") == "2025年六月三十");
    now.tm_year = 2019 - 1900;
    now.tm_mon = 4;
    now.tm_mday = 1;
    assert(macro("DATE_TODAY_MEDIUM_JAPANESE") == "令和元年5月1日" && macro("DATE_YESTERDAY_MEDIUM_JAPANESE") == "平成31年4月30日");
    assert(macro("THIS_YEAR_JAPANESE") == "令和1年");
  }

  // ㄐㄧㄣ-ㄊㄧㄢ offers today's dates among its words.
  composer.clear();
  type(composer, "rup wu0 ");
  {
    auto values = composer.candidates(composer.segments()[0]);
    assert(std::find(values.begin(), values.end(), ProjectKey::ConvertMacro("MACRO@DATE_TODAY_MEDIUM")) != values.end());
    assert(std::none_of(values.begin(), values.end(), [](const std::string& value) { return value.starts_with("MACRO@"); }));
  }
  // 主體, when on, right after the Japanese era's date.
  {
    std::string japanese = ProjectKey::ConvertMacro("MACRO@DATE_TODAY_MEDIUM_JAPANESE");
    std::string juche = ProjectKey::ConvertMacro("MACRO@DATE_TODAY_MEDIUM_JUCHE");
    auto offered = [&] {
      composer.clear();
      type(composer, "rup wu0 ");
      return composer.candidates(composer.segments()[0]);
    };
    auto before = offered();
    assert(std::find(before.begin(), before.end(), juche) == before.end());
    lm->setJuche(true);
    auto values = offered();
    auto at = std::find(values.begin(), values.end(), japanese);
    assert(at != values.end() && at + 1 != values.end() && at[1] == juche);
    lm->setJuche(false);
  }
  // A new composition looks a date up again, though the composer keeps the words it looked up
  // without tones (ㄐㄧㄣ ㄊㄧㄢ), as after midnight.
  {
    std::string date = "day one";
    lm->setMacroConverter([&date](const std::string& value) { return value == "MACRO@DATE_TODAY_MEDIUM" ? date : value; });
    auto offers = [&](const std::string& value) {
      assert(composer.segments().size() == 1);
      auto values = composer.candidates(composer.segments()[0]);
      return std::find(values.begin(), values.end(), value) != values.end();
    };
    composer.clear();
    type(composer, "rupwu0");
    assert(offers("day one"));
    composer.clear();
    date = "day two";
    type(composer, "rupwu0");
    assert(offers("day two") && !offers("day one"));
    assert(composer.choose(composer.segments()[0], "day two") && composer.text() == "day two");
    while (composer.backspace()) {
    }
    date = "day three";
    type(composer, "rupwu0");
    assert(offers("day three") && !offers("day two"));
    lm->setMacroConverter([](const std::string& value) { return ProjectKey::ConvertMacro(value); });
  }

  // Date/time macros (e.g. 星期五, 週五 for 明天) are explicit candidate conversions, never
  // automatic homophones, never doubtful triggers, and never learned overrides.
  {
    std::tm fixed{};
    fixed.tm_year = 2026 - 1900;
    fixed.tm_mon = 11;
    fixed.tm_mday = 24;
    fixed.tm_hour = 14;
    fixed.tm_min = 5;
    lm->setMacroConverter([&fixed](const std::string& value) { return ProjectKey::ConvertMacro(value, fixed); });
    const std::string bigramPath = tempPath("ComposerTest-macro-bigram.bin");
    const std::string starPath = tempPath("ComposerTest-macro-star.bin");
    const std::string weekPath = tempPath("ComposerTest-macro-week.bin");
    {
      // Edges: (0, 3), (1, 3), (1, 4), (2, 3), (3, 0).
      assert(ProjectKey::Bigram::save(
          bigramPath, {ProjectKey::Bigram::kBoundary, "下", "是", "星期五", "週五"},
          {{3ull, -0.1f},
           {(1ull << 32) | 3, -0.1f},
           {(1ull << 32) | 4, -0.1f},
           {(2ull << 32) | 3, -0.1f},
           {3ull << 32, -0.1f}}));
      WriteSentenceModel(starPath, {"下", "是", "明", "天", "星", "期", "五", "週"}, "星");
      WriteSentenceModel(weekPath, {"下", "是", "明", "天", "星", "期", "五", "週"}, "週");
      auto advBigram = std::make_shared<ProjectKey::Bigram>();
      assert(advBigram->load(bigramPath));
      auto starModel = std::make_shared<ProjectKey::SentenceModel>();
      assert(starModel->load(starPath));
      auto weekModel = std::make_shared<ProjectKey::SentenceModel>();
      assert(weekModel->load(weekPath));

      auto pollutedChoices = std::make_shared<ProjectKey::UserChoices>();
      pollutedChoices->observe("", "", "ㄇㄧㄥˊ-ㄊㄧㄢ", "星期五", "明天");
      pollutedChoices->observe("", "", "ㄇㄧㄥ*-ㄊㄧㄢ*", "週五", "明天");
      auto pollutedModel = std::make_shared<McBopomofo::UserOverrideModel>(500, 5400.0);
      pollutedModel->observe(ProjectKey::LatticeDecoder::UserKey("", "", "ㄇㄧㄥˊ-ㄊㄧㄢ"), "星期五", ProjectKey::LatticeDecoder::Now());
      pollutedModel->observe(ProjectKey::LatticeDecoder::UserKey("ㄒㄧㄚˋ", "下", "ㄇㄧㄥˊ-ㄊㄧㄢ"), "星期五", ProjectKey::LatticeDecoder::Now());
      pollutedModel->observe(ProjectKey::LatticeDecoder::UserKey("", "", "ㄇㄧㄥ*-ㄊㄧㄢ*"), "週五", ProjectKey::LatticeDecoder::Now());

      // Zhuyin (toned): adversarial bigram + sentence model + recurrence + polluted user learning.
      {
        Composer zh(lm, advBigram, pollutedModel, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                    Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/false, /*fuzzy=*/false);
        zh.setUserChoices(pollutedChoices);
        zh.setSentenceModel(starModel);
        zh.setTextBefore("星期五");
        type(zh, "vu84au/6wu0 ");
        assert(zh.text() == "下明天");
        assert(zh.segments().size() == 2 && zh.segments()[1].text == "明天" && !zh.segments()[1].doubtful);

        zh.clear();
        zh.setTextBefore("星期五");
        type(zh, "au/6wu0 ");
        assert(zh.text() == "明天" && zh.segments().size() == 1);
        auto values = zh.candidates(zh.segments()[0]);
        auto atShort = std::find(values.begin(), values.end(), "2026/12/25");
        auto atMedium = std::find(values.begin(), values.end(), "2026年12月25日");
        auto atShortWeek = std::find(values.begin(), values.end(), "週五");
        auto atWeekday = std::find(values.begin(), values.end(), "星期五");
        assert(!values.empty() && values[0] == "明天");
        assert(atShort != values.end() && atMedium != values.end() && atShortWeek != values.end() && atWeekday != values.end());
        assert(atShort < atWeekday);
        assert(zh.choose(zh.segments()[0], "星期五") && zh.text() == "星期五");
      }

      // Zhuyin (toneless): adversarial bigram + sentence model favoring 週 + polluted user learning.
      {
        Composer zh(lm, advBigram, pollutedModel, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                    Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/true, /*fuzzy=*/false);
        zh.setUserChoices(pollutedChoices);
        zh.setSentenceModel(weekModel);
        type(zh, "au/wu0");
        zh.endOpenSyllable();
        assert(zh.text() == "明天");
      }

      // Pinyin (Hanyu): adversarial bigram + sentence model + recurrence + polluted user learning.
      {
        Composer py(lm, advBigram, pollutedModel, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                    Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/false, /*fuzzy=*/false,
                    Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), ProjectKey::Romanization::kHanyu);
        py.setUserChoices(pollutedChoices);
        py.setSentenceModel(starModel);
        py.setTextBefore("星期五");
        type(py, "xiamingtian");
        assert(py.text() == "下明天");

        py.clear();
        py.setTextBefore("星期五");
        type(py, "mingtian");
        assert(py.text() == "明天");
        auto values = py.candidates(py.segments()[0]);
        assert(std::find(values.begin(), values.end(), "星期五") != values.end());
        assert(std::find(values.begin(), values.end(), "2026/12/25") != values.end());

        py.clear();
        type(py, "shiqu");
        for (const Segment& seg : py.segments()) {
          for (const std::string& word : py.candidates(seg)) assert(!word.starts_with("MACRO@"));
        }
      }

      // Explicit macro pick is never learned in Zhuyin or Pinyin, and Segment::macro tracks edits/undo.
      {
        auto emptyChoices = std::make_shared<ProjectKey::UserChoices>();
        auto emptyModel = std::make_shared<McBopomofo::UserOverrideModel>(500, 5400.0);
        Composer zh(lm, nullptr, emptyModel);
        zh.setUserChoices(emptyChoices);
        type(zh, "au/6wu0 ");
        assert(zh.segments().size() == 1 && !zh.segments()[0].macro);
        assert(zh.choose(zh.segments()[0], "星期五") && zh.text() == "星期五");
        assert(zh.segments().size() == 1 && zh.segments()[0].macro);
        assert(emptyChoices->empty());
        assert(emptyModel->suggest(ProjectKey::LatticeDecoder::UserKey("", "", "ㄇㄧㄥˊ-ㄊㄧㄢ"), ProjectKey::LatticeDecoder::Now()).candidate.empty());
        assert(zh.undoChoice().has_value() && zh.text() == "明天" && !zh.segments()[0].macro);
        assert(zh.choose(zh.segments()[0], "星期五") && zh.segments()[0].macro);
        assert(zh.choose(zh.segments()[0], "明天") && !zh.segments()[0].macro);
        assert(zh.choose(zh.segments()[0], "星期五") && zh.segments()[0].macro);
        assert(zh.backspace() && !zh.segments().empty() && !zh.segments()[0].macro);
        zh.clear();
        type(zh, "au/6wu0 ");
        assert(zh.text() == "明天" && !zh.segments()[0].macro);
      }
      {
        auto emptyChoices = std::make_shared<ProjectKey::UserChoices>();
        auto emptyModel = std::make_shared<McBopomofo::UserOverrideModel>(500, 5400.0);
        Composer py(lm, nullptr, emptyModel, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                    Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/false, /*fuzzy=*/false,
                    Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), ProjectKey::Romanization::kHanyu);
        py.setUserChoices(emptyChoices);
        type(py, "mingtian");
        assert(py.segments().size() == 1 && !py.segments()[0].macro);
        assert(py.choose(py.segments()[0], "星期五") && py.text() == "星期五");
        assert(py.segments().size() == 1 && py.segments()[0].macro);
        assert(emptyChoices->empty());
        assert(emptyModel->suggest(ProjectKey::LatticeDecoder::UserKey("", "", "ㄇㄧㄥ*-ㄊㄧㄢ*"), ProjectKey::LatticeDecoder::Now()).candidate.empty());
        assert(py.undoChoice().has_value() && py.text() == "明天" && !py.segments()[0].macro);
        assert(py.choose(py.segments()[0], "星期五") && py.segments()[0].macro);
        assert(py.choose(py.segments()[0], "明天") && !py.segments()[0].macro);
        assert(py.choose(py.segments()[0], "星期五") && py.segments()[0].macro);
        assert(py.backspace() && !py.segments().empty() && !py.segments()[0].macro);
        py.clear();
        type(py, "mingtian");
        assert(py.text() == "明天" && !py.segments()[0].macro);
      }

      // A single-syllable reading with only macro entries stays decodable (marked macro) instead of
      // emptying segments_; a multi-syllable macro-only reading never falls back to a macro.
      const std::string synthPath = tempPath("ComposerTest-macro-only-data.txt");
      {
        std::ofstream synthFile(synthPath, std::ios::binary);
        synthFile << "# format org.openvanilla.mcbopomofo.sorted\n"
                  << "ㄅㄚ MACRO@DATE_TOMORROW_WEEKDAY -8\n"
                  << "ㄅㄛ 撥 -2\n"
                  << "ㄅㄛ-ㄅㄛ MACRO@DATE_TOMORROW_WEEKDAY -8\n"
                  << "ㄍㄜ˙ 个 -4\n"
                  << "ㄍㄜ˙ MACRO@NO_SUCH -8\n";
      }
      {
        auto synthLm = std::make_shared<ProjectKey::Lexicon>();
        synthLm->loadLanguageModel(synthPath.c_str());
        synthLm->setMacroConverter([&fixed](const std::string& value) { return ProjectKey::ConvertMacro(value, fixed); });
        auto checkSynth = [&](std::shared_ptr<const ProjectKey::Bigram> synthBg) {
          Composer zh(synthLm, synthBg);
          type(zh, "18 ");
          assert(zh.text() == "星期五" && zh.segments().size() == 1 && zh.segments()[0].macro);
          auto zhSingleCands = zh.candidates(zh.segments()[0]);
          assert(std::find(zhSingleCands.begin(), zhSingleCands.end(), "星期五") != zhSingleCands.end());
          zh.clear();
          type(zh, "1i 1i ");
          assert(zh.text() == "撥撥");
          for (const Segment& seg : zh.segments()) assert(!seg.macro);
          auto zhMultiCands = zh.candidates(zh.segments()[0]);
          assert(std::find(zhMultiCands.begin(), zhMultiCands.end(), "星期五") != zhMultiCands.end());

          Composer py(synthLm, synthBg, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                      Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/false, /*fuzzy=*/false,
                      Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), ProjectKey::Romanization::kHanyu);
          type(py, "ba");
          assert(py.text() == "星期五" && py.segments().size() == 1 && py.segments()[0].macro);
          auto pySingleCands = py.candidates(py.segments()[0]);
          assert(std::find(pySingleCands.begin(), pySingleCands.end(), "星期五") != pySingleCands.end());
          py.clear();
          type(py, "bobo");
          assert(py.text() == "撥撥");
          for (const Segment& seg : py.segments()) assert(!seg.macro);
          auto pyMultiCands = py.candidates(py.segments()[0]);
          assert(std::find(pyMultiCands.begin(), pyMultiCands.end(), "星期五") != pyMultiCands.end());
          // An unknown macro is no word, so the reading keeps its Simplified character.
          zh.clear();
          type(zh, "ek7");
          assert(zh.text() == "个");
          py.clear();
          type(py, "ge5");
          assert(py.text() == "个");
        };
        checkSynth(nullptr);
        checkSynth(advBigram);
      }
      std::error_code synthEc;
      std::filesystem::remove(synthPath, synthEc);
    }
    std::error_code ec;
    std::filesystem::remove(bigramPath, ec);
    std::filesystem::remove(starPath, ec);
    std::filesystem::remove(weekPath, ec);
    lm->setMacroConverter([](const std::string& value) { return ProjectKey::ConvertMacro(value); });
  }

  // Romanizations: each system's spelling of 中, and the initials letters alone begin.
  {
    using ProjectKey::Reading;
    using ProjectKey::Romanization;
    auto parse = [](Romanization r, const std::string& letters) {
      std::string all;
      for (const auto& syllable : Reading::Parse(r, letters)) all += (all.empty() ? "" : "/") + syllable.composedString();
      return all;
    };
    assert(parse(Romanization::kHanyu, "zhong") == "ㄓㄨㄥ" && parse(Romanization::kSecondary, "jung") == "ㄓㄨㄥ");
    assert(parse(Romanization::kYale, "jung") == "ㄓㄨㄥ" && parse(Romanization::kHualuo, "jhong") == "ㄓㄨㄥ");
    assert(parse(Romanization::kUniversal, "jhong") == "ㄓㄨㄥ" && parse(Romanization::kWadeGiles, "chung") == "ㄓㄨㄥ");
    assert(parse(Romanization::kHanyu, "lv") == "ㄌㄩ" && parse(Romanization::kHanyu, "lu") == "ㄌㄨ");
    assert(parse(Romanization::kUniversal, "syue") == "ㄒㄩㄝ" && parse(Romanization::kWadeGiles, "hsveh") == "ㄒㄩㄝ");
    bool whole = true;
    assert(Reading::Parse(Romanization::kHanyu, "zh", &whole).size() == 1 && parse(Romanization::kHanyu, "zh") == "ㄓ" && !whole);
    assert(parse(Romanization::kHanyu, "zho").empty() && parse(Romanization::kHanyu, "").empty());
    // 簡拼 types a syllable's first letters, which stand for every initial they begin, those spelled so first:
    // 漢語拼音's z, c and s also for zh, ch and sh, 威妥瑪's p for p', and a spelling two initials share for both.
    assert(parse(Romanization::kHanyu, "z") == "ㄗ/ㄓ" && parse(Romanization::kHanyu, "c") == "ㄘ/ㄔ");
    assert(parse(Romanization::kHanyu, "s") == "ㄙ/ㄕ" && parse(Romanization::kHanyu, "sh") == "ㄕ");
    assert(parse(Romanization::kWadeGiles, "p") == "ㄅ/ㄆ" && parse(Romanization::kWadeGiles, "ch") == "ㄐ/ㄓ/ㄑ/ㄔ");
    assert(parse(Romanization::kUniversal, "s") == "ㄒ/ㄙ/ㄕ" && parse(Romanization::kSecondary, "c") == "ㄑ/ㄔ");
    // 郵政式 spells several syllables alike; 國語羅馬字 spells tones 2 to 4, its first standing for any.
    assert(parse(Romanization::kPostal, "king") == "ㄐㄧㄥ/ㄑㄧㄥ");
    assert(parse(Romanization::kGwoyeu, "haur") == "ㄏㄠˊ" && parse(Romanization::kGwoyeu, "hau") == "ㄏㄠ");

    auto pinyin = [&](Romanization r, bool abbreviated = true) {
      return Composer(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight, nullptr,
                      abbreviated, false, false, Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), r);
    };
    // Only syllables without a specified tone may match across tones.
    auto checkTones = [&](Romanization scheme, const char* keys, bool firstOpen, bool secondOpen) {
      Composer c = pinyin(scheme, false);
      type(c, keys);
      assert(!c.segments().empty());
      for (bool fromEnd : {false, true}) {
        auto words = c.candidates(c.segments().back(), fromEnd);
        auto has = [&](const char* word) { return std::find(words.begin(), words.end(), word) != words.end(); };
        assert(has("系辦"));
        assert(has("西半") == firstOpen && has("攜伴") == firstOpen);
        assert(has("戲班") == secondOpen);
        if (fromEnd) assert(has("辦") && has("半") && has("班") == secondOpen);
      }
    };
    checkTones(Romanization::kNone, "vu4104", false, false);
    checkTones(Romanization::kNone, "vu104", true, false);
    checkTones(Romanization::kHanyu, "xi4ban4", false, false);
    checkTones(Romanization::kHanyu, "xi4ban", false, true);
    checkTones(Romanization::kHanyu, "xiban4", true, false);
    checkTones(Romanization::kHanyu, "xiban", true, true);
    auto readings = [](const Composer& c) {
      std::string all;
      for (const Segment& segment : c.segments()) all += (all.empty() ? "" : "|") + segment.reading;
      return all;
    };
    // #35: a complete spelling with an empty final only varies in tone, even with 簡拼.
    auto lastCandidates = [&](Romanization scheme, const char* keys, bool abbreviated) {
      Composer c = pinyin(scheme, abbreviated);
      type(c, keys);
      assert(!c.segments().empty());
      return c.candidates(c.segments().back(), /*fromEnd=*/true);
    };
    for (const char* keys : {"tianri", "houxuanzi", "zhi", "chi", "shi", "ri", "zi", "ci", "si"}) {
      auto full = lastCandidates(Romanization::kHanyu, keys, false);
      assert(!full.empty() && lastCandidates(Romanization::kHanyu, keys, true) == full);
    }
    assert(lastCandidates(Romanization::kWadeGiles, "jih", true) == lastCandidates(Romanization::kWadeGiles, "jih", false));
    for (auto [keys, word] : {std::pair{"r", "人"}, std::pair{"z", "在"}, std::pair{"zh", "中"}}) {
      auto words = lastCandidates(Romanization::kHanyu, keys, true);
      assert(std::find(words.begin(), words.end(), word) != words.end());
    }
    {
      Composer editing = pinyin(Romanization::kHanyu);
      type(editing, "r");
      auto initials = editing.candidates(editing.segments().back());
      type(editing, "i");
      auto complete = editing.candidates(editing.segments().back());
      assert(std::find(complete.begin(), complete.end(), "日") != complete.end());
      assert(std::find(complete.begin(), complete.end(), "人") == complete.end());
      assert(editing.backspace() && editing.candidates(editing.segments().back()) == initials);
    }
    Composer hanyu = pinyin(Romanization::kHanyu);
    type(hanyu, "wo3men5");
    assert(hanyu.text() == "我們" && !hanyu.hasPendingReading());
    // As in Zhuyin, 㝍 follows Big5's characters and 写 is left out.
    hanyu.clear();
    type(hanyu, "xie3");
    assert(OffersBig5First(hanyu));
    // 1 or Space types the first tone; the letters show as typed until a tone ends them.
    hanyu.clear();
    hanyu.typeReadingKey('m');
    hanyu.typeReadingKey('a');
    assert(hanyu.shownReading() == "ma");
    assert(hanyu.typeReadingKey('1') == Composer::KeyResult::kHandled && readings(hanyu) == "ㄇㄚ");
    // Without tones a letter that cannot go on spelling begins the next syllable.
    hanyu.clear();
    type(hanyu, "nihao");
    assert(hanyu.readingCount() == 2 && hanyu.text() == "你好");
    // A consonant before a vowel begins the next syllable, as 漢語拼音 writes it: bangongshi is ban gong shi.
    hanyu.clear();
    type(hanyu, "bangongshi");
    assert(hanyu.readingCount() == 3 && hanyu.text() == "辦公室");
    // The syllables are cut anew as letters show where they end.
    auto cutOf = [&](const std::string& keys) {
      hanyu.clear();
      type(hanyu, keys.c_str());
      std::string syllables;
      for (size_t i = 0; i < hanyu.readingCount(); i++) syllables += (i ? " " : "") + hanyu.typedLetters(i);
      return syllables;
    };
    assert(cutOf("dier") == "di er" && cutOf("dierzu") == "di er zu" && cutOf("dieren") == "die ren");
    assert(cutOf("yidazuai") == "yi da zu ai" && cutOf("nihao") == "ni hao" && cutOf("xian") == "xian");
    // Where both cuts are whole syllables, the words say which: san ge (三個), yet chang e (嫦娥).
    assert(cutOf("sange") == "san ge" && hanyu.text() == "三個");
    assert(cutOf("yisange") == "yi san ge" && cutOf("change") == "chang e" && cutOf("fanga") == "fang a");
    // Later letters settle it again: xiang e until i shows 給.
    assert(cutOf("quanxiangeiwo") == "quan xian gei wo");
    assert(cutOf("wohenaini") == "wo hen ai ni");  // 很愛, though 喝奶 is a word
    // The other cut's words are candidates too, on either side of n, g or r; ' says which cut was meant.
    auto offers = [&](const char* keys, const char* word) {
      hanyu.clear();
      type(hanyu, keys);
      std::vector<std::string> words = hanyu.candidates(hanyu.segments().front());
      return std::find(words.begin(), words.end(), word) != words.end();
    };
    assert(offers("fangan", "反感") && offers("xinge", "性惡") && !offers("fang'an", "反感") && !offers("fang'an'", "反感"));
    // A cut whose first syllable has no words of its own, all excluded, would lose its letters.
    {
      std::string excluded = tempPath("ComposerTest-exclude-san.txt");
      {
        std::ofstream file(excluded);
        for (const char* tone : {"", "ˊ", "ˇ", "ˋ", "˙"}) {
          std::string reading = std::string("ㄙㄢ") + tone;
          for (const auto& word : lm->getUnigrams(reading)) file << word.value() << " " << reading << "\n";
        }
      }
      lm->loadUserPhrases("", excluded);
      Composer without = pinyin(Romanization::kHanyu);
      type(without, "sange");
      // No letters are lost when single-syllable ㄙㄢ words are excluded: the DAG engine can still
      // decode the 2-syllable dictionary word 三個 (`san ge`), while the legacy grid falls back to `sang e`.
      assert(without.readingCount() == 2 &&
             ((without.typedLetters(0) == "san" && without.typedLetters(1) == "ge") ||
              (without.typedLetters(0) == "sang" && without.typedLetters(1) == "e")));
      lm->loadUserPhrases("", "");
      std::filesystem::remove(excluded);
    }
    hanyu.clear();
    type(hanyu, "fangan");
    assert(hanyu.choose(hanyu.segments().front(), "反感") && hanyu.text() == "反感" && readings(hanyu) == "ㄈㄢˇ-ㄍㄢˇ");
    assert(hanyu.undoChoice() && hanyu.typedLetters(0) == "fang" && hanyu.typedLetters(1) == "an");
    // A choice can be undone until something else goes in, a literal too.
    for (bool literalAfter : {false, true}) {
      hanyu.clear();
      type(hanyu, "nihao");
      Segment word = hanyu.segments().front();
      assert(hanyu.choose(word, hanyu.candidates(word)[1]));
      if (literalAfter) assert(hanyu.insertLiteral("ü"));
      assert(hanyu.undoChoice().has_value() != literalAfter);
    }
    // The ' of syllables since deleted holds nothing back.
    hanyu.clear();
    type(hanyu, "xi'an");
    while (!hanyu.isEmpty()) assert(hanyu.backspace());
    for (char key : std::string("dieren")) assert(hanyu.typeReadingKey(key) == Composer::KeyResult::kHandled);
    assert(hanyu.readingCount() == 2 && hanyu.typedLetters(0) == "die" && hanyu.typedLetters(1) == "ren");
    // ' ends a syllable without a tone: xi'an is two, xian one.
    hanyu.clear();
    type(hanyu, "xi'an");
    assert(hanyu.readingCount() == 2 && hanyu.text().starts_with("西"));
    hanyu.clear();
    type(hanyu, "xian");
    assert(hanyu.readingCount() == 1);
    // Without a tone it also stands for its split (yu'e, xi'an), whose words come next to its own best;
    // one chosen takes the syllable's place as two, the cursor after them.
    {
      std::vector<std::string> words = hanyu.candidates(hanyu.segments().back());
      auto at = [&](const char* word) { return std::find(words.begin(), words.end(), word) - words.begin(); };
      assert(at("西安") > 0 && at("西安") < at("先"));
    }
    hanyu.clear();
    type(hanyu, "yue");
    {
      Segment yue = hanyu.segments().back();
      std::vector<std::string> words = hanyu.candidates(yue);
      auto at = [&](const char* word) { return std::find(words.begin(), words.end(), word) - words.begin(); };
      assert(at("餘額") > 0 && at("餘額") < at("約"));
      assert(hanyu.choose(yue, "餘額") && hanyu.text() == "餘額" && readings(hanyu) == "ㄩˊ-ㄜˊ");
      assert(hanyu.readingCount() == 2 && hanyu.cursor() == 2);
    }
    // A split more of a guess, an initial completed as any syllable (hua n… for huan), waits for the syllable's own words.
    hanyu.clear();
    type(hanyu, "huan");
    {
      std::vector<std::string> words = hanyu.candidates(hanyu.segments().front());
      auto at = [&](const char* word) { return std::find(words.begin(), words.end(), word) - words.begin(); };
      assert(at("花鳥") < static_cast<std::ptrdiff_t>(words.size()) && at("換") < at("花鳥"));
    }
    hanyu.clear();
    type(hanyu, "yue4");
    {
      std::vector<std::string> words = hanyu.candidates(hanyu.segments().back());
      assert(std::find(words.begin(), words.end(), "餘額") == words.end());  // a tone says it is one syllable
    }
    hanyu.clear();
    assert(!hanyu.isReadingKey('\''));  // with nothing open, ' is punctuation (、)
    // Digits are tones only after letters; Shift and uppercase are not the composer's.
    hanyu.clear();
    assert(!hanyu.isReadingKey('3'));
    assert(!hanyu.isReadingKey('A'));
    assert(hanyu.isReadingKey('a'));
    assert(hanyu.isToneKey('3') && hanyu.isSyllableKeys("ni3") && hanyu.isSyllableKeys("ma ") && !hanyu.isSyllableKeys("hello"));
    // Keys that split into syllables are pinyin, though women is English too; hello leaves an l alone.
    assert(hanyu.isSyllableKeys("women") && hanyu.isSyllableKeys("nihao3") && !hanyu.isSyllableKeys("ni3hao"));

    // 威妥瑪's apostrophe is part of the spelling while it goes on one.
    Composer wadeGiles = pinyin(Romanization::kWadeGiles);
    type(wadeGiles, "ch'ing2");
    assert(readings(wadeGiles) == "ㄑㄧㄥˊ");
    assert(!wadeGiles.isReadingKey('\''));  // with nothing open, ' is punctuation

    // Without 簡拼 letters that spell no syllable yet stand for those they begin, as Rime completes them,
    // so no letter is lost: tia keeps 天's row, an initial the next letter ends stays, hello keeps both l.
    Composer full = pinyin(Romanization::kHanyu, /*abbreviated=*/false);
    assert(full.typeReadingKey('b') == Composer::KeyResult::kHandled);
    assert(full.typeReadingKey('g') == Composer::KeyResult::kHandled && full.readingCount() == 2);
    full.clear();
    type(full, "tia");
    assert(full.readingCount() == 1 && !full.candidates(full.segments().back()).empty());
    full.clear();
    type(full, "hell");
    assert(full.readingCount() == 3 && full.typedLetters(1) == "l" && full.typedLetters(2) == "l");
    full.clear();
    type(full, "wu");  // a lone vowel spells its syllable, not any it begins
    assert(readings(full) == "ㄨ*");
    Composer abbreviated = pinyin(Romanization::kHanyu);
    type(abbreviated, "wsm");
    {
      std::vector<std::string> words = abbreviated.candidates(abbreviated.segments().front());
      assert(std::find(words.begin(), words.end(), "為什麼") != words.end());
    }
    abbreviated.clear();
    type(abbreviated, "zd");
    {
      std::vector<std::string> words = abbreviated.candidates(abbreviated.segments().front());
      assert(std::find(words.begin(), words.end(), "知道") != words.end());
    }
    // 簡拼 also splits a whole syllable into a shorter one and the next one's initial: bangs is ban g s (辦公室)
    // as well as bang s (幫手); bangshou stays 幫手.
    abbreviated.clear();
    type(abbreviated, "bangs");
    {
      std::vector<std::string> words = abbreviated.candidates(abbreviated.segments().front());
      assert(std::find(words.begin(), words.end(), "辦公室") != words.end() && std::find(words.begin(), words.end(), "幫手") != words.end());
    }
    // Its own reading is the dictionary's, for the word files: three syllables, not the two typed.
    assert(abbreviated.ownReading(abbreviated.segments().front().reading, "辦公室") == "ㄅㄢˋ-ㄍㄨㄥ-ㄕˋ");
    abbreviated.clear();
    type(abbreviated, "bangshou");
    assert(abbreviated.text() == "幫手");
    // A syllable without an initial that cannot go on (o, then n) began with the whole one's last letter instead:
    // bangong is ban gong (辦公), with 簡拼 or without; fangan, where an goes on, stays fang an (方案).
    for (bool abbreviates : {true, false}) {
      Composer cut = pinyin(Romanization::kHanyu, abbreviates);
      type(cut, "bangong");
      assert(readings(cut) == "ㄅㄢ*-ㄍㄨㄥ*" && cut.text() == "辦公");
      cut.clear();
      type(cut, "fangan");
      assert(readings(cut) == "ㄈㄤ*-ㄢ*" && cut.text() == "方案");
      // Typed in the middle, the syllables after keep their letters.
      cut.clear();
      type(cut, "banghao");
      cut.setCursor(1);
      type(cut, "ong");
      assert(cut.text() == "辦公好" && cut.typedLetters(0) == "ban" && cut.typedLetters(1) == "gong" && cut.typedLetters(2) == "hao");
      // ' says where the syllables end.
      cut.clear();
      type(cut, "bang'ong");
      assert(cut.typedLetters(0) == "bang" && readings(cut) != "ㄅㄢ*-ㄍㄨㄥ*");
    }
    // A word typed without tones is the user's to add with its whole reading, the likeliest one.
    hanyu.clear();
    type(hanyu, "nihao");
    assert(hanyu.wordIn(0, 2) == std::make_pair(std::string("你好"), std::string("ㄋㄧˇ-ㄏㄠˇ")));
    assert(hanyu.ownReading("ㄋㄧ*-ㄏㄠ*", "你好") == "ㄋㄧˇ-ㄏㄠˇ" && hanyu.ownReading("ㄋㄧˇ-ㄏㄠˇ", "你好") == "ㄋㄧˇ-ㄏㄠˇ");
    assert(hanyu.ownReading("ㄋㄧ*-ㄏㄠ*", "鍵小").empty());
    Composer abbreviatedWadeGiles = pinyin(Romanization::kWadeGiles);
    type(abbreviatedWadeGiles, "tw");  // t'ai-wan
    {
      std::vector<std::string> words = abbreviatedWadeGiles.candidates(abbreviatedWadeGiles.segments().front());
      assert(std::find(words.begin(), words.end(), "台灣") != words.end());
    }
    Composer abbreviatedWu = pinyin(Romanization::kHanyu);
    type(abbreviatedWu, "wu");
    assert(abbreviatedWu.text() != "我");

    // 國語羅馬字's spelled tone keeps the syllable open (her for ㄏㄜˊ goes on to hern), and no digit follows it.
    Composer gwoyeu = pinyin(Romanization::kGwoyeu);
    type(gwoyeu, "her");
    assert(readings(gwoyeu) == "ㄏㄜˊ" && !gwoyeu.isReadingKey('3'));
    gwoyeu.typeReadingKey('n');
    assert(readings(gwoyeu) == "ㄏㄣˊ");
    gwoyeu.clear();
    type(gwoyeu, "jonggwo");
    assert(gwoyeu.text() == "中國");
    assert(gwoyeu.isSyllableKeys("jonggwo") && !gwoyeu.isSyllableKeys("gwo2"));

    // A spelling of several syllables offers the words of each: 郵政式 chungking for 重慶.
    Composer postal = pinyin(Romanization::kPostal);
    type(postal, "king");
    assert(readings(postal) == "ㄐㄧㄥ/ㄑㄧㄥ*");
    postal.clear();
    type(postal, "chungking");
    assert(postal.text() == "重慶");

    // 雙拼: two keys a syllable, ; among them in 微軟's (j; for jing), punctuation with nothing open.
    Composer xiaohe = pinyin(Romanization::kXiaohe);
    type(xiaohe, "nihc");
    assert(xiaohe.text() == "你好");
    Composer microsoft = pinyin(Romanization::kMicrosoft);
    assert(!microsoft.isReadingKey(';'));
    type(microsoft, "bzj;");
    assert(microsoft.text() == "北京");
    // Ctrl punctuation uses _ctrl_punctuation_* across layouts (even where ' is ’ in 倚天 or ; is ing in 微軟雙拼).
    Composer eten(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                  Composer::kCharWeight, nullptr, true, false, false, Formosa::Mandarin::BopomofoKeyboardLayout::ETenLayout());
    assert(eten.insertPunctuation('\'') && eten.text() == "’");
    assert(eten.insertPunctuation('\'', true) && eten.text() == "’、");
    assert(eten.insertPunctuation('?', true) && eten.text().ends_with("？"));
    assert(eten.insertPunctuation(':', true) && eten.text().ends_with("："));
    microsoft.clear();
    assert(microsoft.insertPunctuation(';', true) && microsoft.text() == "；");
    assert(microsoft.insertPunctuation(':', true) && microsoft.text() == "；：");
    microsoft.clear();
    type(microsoft, "bzj");
    assert(microsoft.hasPendingReading());
    assert(microsoft.insertPunctuation(';', true) && !microsoft.hasPendingReading() && microsoft.text().ends_with("；"));

    Composer latinxua = pinyin(Romanization::kLatinxua), efeo = pinyin(Romanization::kEFEO), lessing = pinyin(Romanization::kLessing);
    type(latinxua, "zhungguo");
    type(efeo, "tchongkouo");
    type(lessing, "dschungguo");
    assert(latinxua.text() == "中國" && efeo.text() == "中國" && lessing.text() == "中國");

    // #240: romanizations & Shuangpin map / -> 、 (/ ／ ÷), < > -> 《》/「」, " -> 「」/“”, _ -> ＿/——/……,
    // while . stays single-candidate 。 and Standard Zhuyin keeps / as ㄥ.
    {
      hanyu.clear();
      assert(hanyu.insertPunctuation('/') && hanyu.text() == "、");
      assert((hanyu.candidates(hanyu.segments().front()) == std::vector<std::string>{"、", "/", "／", "÷"}));
      hanyu.clear();
      assert(hanyu.insertPunctuation('.') && hanyu.text() == "。");
      assert((hanyu.candidates(hanyu.segments().front()) == std::vector<std::string>{"。"}));
      hanyu.clear();
      assert(hanyu.insertPunctuation('<') && hanyu.text() == "《");
      auto leftCands = hanyu.candidates(hanyu.segments().front());
      assert(std::find(leftCands.begin(), leftCands.end(), "「") != leftCands.end());
      assert(std::find(leftCands.begin(), leftCands.end(), "『") != leftCands.end());
      hanyu.clear();
      assert(hanyu.insertPunctuation('>') && hanyu.text() == "》");
      auto rightCands = hanyu.candidates(hanyu.segments().front());
      assert(std::find(rightCands.begin(), rightCands.end(), "」") != rightCands.end());
      hanyu.clear();
      assert(hanyu.insertPunctuation('"') && hanyu.text() == "「");
      auto quoteCands = hanyu.candidates(hanyu.segments().front());
      assert(std::find(quoteCands.begin(), quoteCands.end(), "」") != quoteCands.end());
      assert(std::find(quoteCands.begin(), quoteCands.end(), "”") != quoteCands.end());
      hanyu.clear();
      assert(hanyu.insertPunctuation('_') && hanyu.text() == "＿");
      auto dashCands = hanyu.candidates(hanyu.segments().front());
      assert(std::find(dashCands.begin(), dashCands.end(), "——") != dashCands.end());
      assert(std::find(dashCands.begin(), dashCands.end(), "……") != dashCands.end());
      microsoft.clear();
      assert(microsoft.insertPunctuation('/') && microsoft.text() == "、");
      lessing.clear();
      assert(lessing.insertPunctuation('/') && lessing.text() == "、");
      // Standard Zhuyin keeps / as ㄥ (not punctuation).
      Composer stdZhuyin(lm);
      assert(stdZhuyin.isReadingKey('/') && !stdZhuyin.hasPunctuation('/'));

      // User phrases (including macros) and exclusions still take precedence over Punctuation::Marks.
      auto customLm = std::make_shared<ProjectKey::Lexicon>();
      customLm->loadLanguageModel(argv[1]);
      std::filesystem::path pDir = TestRoot() / "ComposerTest-punctuation-override";
      std::filesystem::create_directories(pDir);
      std::ofstream(pDir / "phrases.txt", std::ios::binary)
          << "☆ _punctuation_HanyuPinyin_/\nMACRO@DATE_TODAY_SHORT _punctuation_HanyuPinyin_/\n"
             "★ _punctuation_HanyuPinyin_\"\n";
      std::ofstream(pDir / "excluded.txt", std::ios::binary) << "÷ _punctuation_HanyuPinyin_/\n” _punctuation_HanyuPinyin_\"\n";
      customLm->loadUserPhrases((pDir / "phrases.txt").string(), (pDir / "excluded.txt").string());
      auto overridden = customLm->getUnigrams("_punctuation_HanyuPinyin_/");
      assert(overridden.size() == 5 && overridden[0].value() == "☆" &&
             !overridden[1].value().starts_with("MACRO@") && overridden[2].value() == "、" &&
             overridden[3].value() == "/" && overridden[4].value() == "／");
      // The closing quote has the custom and excluded words of the " key, with only the marks in another order.
      auto closing = customLm->getUnigrams("_punctuation_HanyuPinyin_\"_close");
      assert(closing.size() == 7 && closing[0].value() == "★" && closing[1].value() == "」" && closing[2].value() == "「");
      assert(std::none_of(closing.begin(), closing.end(), [](const auto& mark) { return mark.value() == "”"; }));
      assert(customLm->isUserPhrase("_punctuation_HanyuPinyin_\"_close", "★"));
      std::filesystem::remove_all(pDir);
    }

    // #54: confirming the default word in pinyin must not pollute learning, and a single-syllable
    // toneless choice must never overpower a multi-syllable word (shishi -> 逝世/事實, never 是|是).
    {
      auto pyModel = ProjectKey::NewUserModel();
      auto pyChoices = std::make_shared<ProjectKey::UserChoices>();
      Composer learned(lm, nullptr, pyModel, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                       Composer::kCharWeight, nullptr, true, false, false,
                       Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), Romanization::kHanyu);
      learned.setUserChoices(pyChoices);
      uint64_t initialVersion = pyChoices->version();
      // Confirm default #1 on `shi` 15 times: must not record a correction or break `shishi`.
      for (int i = 0; i < 15; i++) {
        learned.clear();
        type(learned, "shi");
        assert(!learned.segments().empty());
        std::string top = learned.segments().front().text;
        assert(learned.choose(learned.segments().front(), top));
      }
      assert(pyChoices->version() == initialVersion);
      learned.clear();
      type(learned, "shishi");
      assert(learned.segments().size() == 1 && learned.text() != "是是");
      auto shishiCands = learned.candidates(learned.segments().front());
      assert(std::find(shishiCands.begin(), shishiCands.end(), "事實") != shishiCands.end());

      // Even after explicitly picking a non-default single char (`事`) on `shi`, `shi` alone prefers it
      // while `shishi` still decodes as a 2-syllable word instead of splitting into single chars.
      learned.clear();
      type(learned, "shi");
      auto shiCands = learned.candidates(learned.segments().front());
      auto altShi = std::find_if(shiCands.begin(), shiCands.end(),
                                 [&](const std::string& w) { return w != learned.segments().front().text; });
      assert(altShi != shiCands.end());
      std::string altWord = *altShi;
      assert(learned.choose(learned.segments().front(), altWord));
      learned.clear();
      type(learned, "shi");
      assert(learned.text() == altWord);
      learned.clear();
      type(learned, "shishi");
      assert(learned.segments().size() == 1 && learned.text() != altWord + altWord);
    }

    // #54: shijihuamian natively exposes cross-segment words like 實際 at offset 0 and locks cleanly.
    {
      Composer c = pinyin(Romanization::kHanyu);
      type(c, "shijihuamian");
      assert(!c.segments().empty());
      auto cands = c.candidates(c.segments().front());
      assert(std::find(cands.begin(), cands.end(), "實際") != cands.end());
      assert(c.choose(c.segments().front(), "實際"));
      assert(c.text().starts_with("實際"));
      assert(c.undoChoice().has_value());
    }
  }

  // #40: direct ZhuyinComposer inline mixed/English decoding, runner-ups, choose() subcases,
  // backspace recovery, reloadWords(), forgetLearnedWord(), leading capitals, and insertEnglishSpace().
  {
    auto mixed = std::make_shared<ProjectKey::MixedWords>();
    auto isEng = [](const std::string& text) {
      return text == "hello" || text == "world" || text == "hello world" ||
             text == "up" || text == "next" || text == "up next" || text == "ja";
    };
    auto typeZh = [](ProjectKey::ZhuyinComposer& z, const std::string& keys) {
      for (char k : keys) {
        auto kr = (k == ' ') ? z.completeWithFirstTone() : z.typeReadingKey(k);
        assert(kr == ProjectKey::IComposer::KeyResult::kHandled);
      }
    };

    // 1. Inline decoding, alternatives, Zhuyin fallback, reloadWords(), and backspace.
    ProjectKey::ZhuyinComposer z(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                 nullptr, Composer::kCharWeight, nullptr, false, false, false);
    z.setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/false});
    typeZh(z, "ji3m/4github");
    assert(z.text() == "我用GitHub");
    assert(z.segments().size() >= 2 && z.segments().back().text == "GitHub");
    auto ghCands = z.candidates(z.segments().back());
    assert(ghCands.size() >= 2 && ghCands[0] == "GitHub" && ghCands[1] == "github");
    assert(z.choose(z.segments().back(), "github"));
    assert(z.text() == "我用github");
    z.reloadWords();
    assert(z.text() == "我用github");

    z.clear();
    typeZh(z, "github");
    assert(z.text() == "GitHub");
    assert(z.backspace());
    assert(z.text() != "GitHub");
    typeZh(z, "b");
    assert(z.text() == "GitHub");

    // Zhuyin fallback on mixed slot (cp56 -> CP值 -> 很直).
    z.clear();
    typeZh(z, "cp56");
    assert(z.text() == "CP值" && z.segments().size() == 1);
    auto cpCands = z.candidates(z.segments().front());
    assert(cpCands.size() >= 2 && cpCands[0] == "CP值" && cpCands[1] == "很直");
    assert(z.choose(z.segments().front(), "很直"));
    assert(z.text() == "很直");

    // 2. insertEnglishSpace() for multi-word English ("hello world").
    z.clear();
    typeZh(z, "hello");
    assert(z.trailingPureEnglish() && z.insertEnglishSpace());
    typeZh(z, "world");
    assert(z.text() == "hello world");

    // 3. setLeadingCapital() for English and single-letter mixed prefix ("G"+"ithub", "K"+"gj ").
    z.clear();
    z.setLeadingCapital('G');
    typeZh(z, "ithub");
    assert(z.text() == "itHub" && !z.segments().empty());
    assert(z.candidates(z.segments().front()).front() == "GitHub");

    z.clear();
    z.setLeadingCapital('K');
    typeZh(z, "gj ");
    assert(z.text() == "書" && !z.segments().empty());
    assert(z.candidates(z.segments().front()).front() == "K書");

    // 4. mergePrevWord (englishPhraseFirst=false) and splitFirstWord (englishPhraseFirst=true).
    z.clear();
    typeZh(z, "up next");
    assert(z.text() == "因next" && z.segments().size() == 2);
    assert(z.choose(z.segments().back(), "up next"));
    assert(z.text() == "up next");

    z.clear();
    z.setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/true});
    typeZh(z, "up next");
    assert(z.text() == "up next" && z.segments().size() == 1);
    assert(z.choose(z.segments().front(), "因next"));
    assert(z.text() == "因next");

    // 5. Runner-up offer in abbreviated mode (su3ja -> 你我ㄇ, ja at index 1).
    ProjectKey::ZhuyinComposer abbr(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                    nullptr, Composer::kCharWeight, nullptr, true, false, false);
    abbr.setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/false});
    typeZh(abbr, "su3ja");
    assert(abbr.text() == "你我們" && abbr.segments().size() == 2);
    auto jaCands = abbr.candidates(abbr.segments().back());
    assert(jaCands.size() >= 2 && jaCands[0] == "我們" && jaCands[1] == "ja");
    assert(abbr.choose(abbr.segments().back(), "ja"));
    assert(abbr.text() == "你ja");

    // 6. Learning and forgetting mixed-case choices via UserChoices.
    auto choices = std::make_shared<ProjectKey::UserChoices>();
    z.setUserChoices(choices);
    z.setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/false});
    z.clear();
    typeZh(z, "github");
    assert(z.choose(z.segments().front(), "github"));
    z.clear();
    typeZh(z, "github");
    assert(z.text() == "github");
    assert(z.forgetLearnedWord(z.segments().front(), "github"));
    assert(z.text() == "GitHub");

    // 7. typeKeys walks once, after the last key (#85): the same composition and candidates as walking after each.
    for (bool abbreviated : {false, true}) {
      for (const char* keys : {"ji3m/4github", "up next", "cp56", "su3ja", "ji3m/4githubej/ n m/4gitlab", "hello world",
                               ".....", "0..0", "2026-12-27", "12/27", "1,000", "ji3...su3"}) {
        auto make = [&] {
          auto composer = std::make_unique<ProjectKey::ZhuyinComposer>(
              lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr, Composer::kCharWeight,
              nullptr, abbreviated, false, false);
          composer->setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/false});
          return composer;
        };
        auto once = make(), each = make();
        once->typeKeys(keys);
        for (const char* k = keys; *k; k++) (*k == ' ') ? each->completeWithFirstTone() : each->typeReadingKey(*k);
        assert(once->text() == each->text() && once->segments() == each->segments());
        for (const ProjectKey::Segment& segment : once->segments()) assert(once->candidates(segment) == each->candidates(segment));
      }
    }

    // 8. #250: consecutive half-width punctuation, digit+punct runs, editing, and runner-ups in ZhuyinComposer.
    {
      z.setUserChoices(nullptr);
      z.setMixedConfig({mixed, isEng, /*englishEnabled=*/true, /*englishPhraseFirst=*/false});
      for (const char* seq : {".....", "...", "---", ",,,", ";;;", "///", "0..0", "1..10", "2026-12-27", "12/27", "1,000"}) {
        z.clear();
        typeZh(z, seq);
        assert(z.text() == seq && !z.hasPendingReading());
      }
      // Space after literal punctuation run uses insertEnglishSpace() rather than turning into first-tone Zhuyin.
      z.clear();
      typeZh(z, ".....");
      assert(z.trailingPureEnglish());
      assert(z.completeWithFirstTone() == ProjectKey::IComposer::KeyResult::kInvalid);
      assert(z.insertEnglishSpace());
      typeZh(z, "hello");
      assert(z.text() == "..... hello");

      // Backspacing a long punctuation run keeps remaining dots while allowing following Zhuyin words (284 -> 大).
      z.clear();
      typeZh(z, ".....");
      assert(z.backspace() && z.text() == "....");
      typeZh(z, "284");
      assert(z.text() == "....大");

      // Forward-delete inside a formatted date keeps the remaining characters literal.
      z.clear();
      typeZh(z, "2026-12-27");
      z.setCursor(4);
      assert(z.deleteForward() && z.text() == "202612-27");

      // Clean toned Zhuyin wins on 1/4 (蹦) while offering 1/4 as a runner-up candidate.
      z.clear();
      typeZh(z, "1/4");
      assert(z.text() == "蹦");
      auto cands = z.candidates(z.segments().back(), /*fromEnd=*/true);
      assert(std::find(cands.begin(), cands.end(), "1/4") != cands.end());
      assert(z.choose(z.segments().back(), "1/4", /*fromEnd=*/true) && z.text() == "1/4");
    }
  }

  // #60: toneless-pinyin homophones ranked past kWordsPerNode (e.g. 寄 at #28 under ㄐㄧ*) must be
  // admitted into the Viterbi lattice once learned in 2-char Han context (那就), without polluting
  // unrelated contexts (我記得 / 筆記本).
  {
    auto um = std::make_shared<McBopomofo::UserOverrideModel>(500, 5400.0);
    auto uc = std::make_shared<ProjectKey::UserChoices>();
    Composer py(lm, nullptr, um, Composer::kContextWeight, Composer::kTrigramWeight,
                nullptr, Composer::kCharWeight, nullptr, false, false, false,
                Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), ProjectKey::Romanization::kHanyu);
    py.setUserChoices(uc);
    auto run = [&](const char* keys) {
      py.clear();
      type(py, keys);
      return py.text();
    };
    assert(run("najiujiba") != "那就寄吧");
    assert(py.choose(py.segments()[1], "寄"));
    assert(py.text().find("寄") != std::string::npos);
    // Next typing in the exact 2-char context remembers 寄 immediately.
    assert(run("najiujiba").find("那就寄") == 0);
    // Unrelated contexts stay unpolluted.
    assert(run("wojide") == "我記得");
    assert(run("bijiben") == "筆記本");
    // Picking 記 back in the same context reverses cleanly.
    assert(run("najiujiba").find("那就寄") == 0);
    assert(py.choose(py.segments()[1], "記"));
    assert(run("najiujiba").find("那就記") == 0);
  }

  // CharModel::continuations() must decompose probability(first, second, next) identically
  // across boundary, unseen, bigram-only, trigram+bigram, and multi-group (>341 records) tables.
  {
    constexpr uint32_t kB = ProjectKey::CharModel::kBoundary;
    ProjectKey::CharModel::Tables tables;
    const uint32_t a = 0x4E00, b = 0x4E01, c = 0x4E02;
    tables.unigrams = {{a, 0.2f}, {b, 0.3f}, {c, 0.1f}};
    // Add > 400 extra unigrams and bigrams so ScanRange crosses kGroup (341 records).
    for (uint32_t i = 0; i < 420; ++i) {
      const uint32_t cp = 0x5000 + i;
      tables.unigrams.push_back({cp, 0.0005f});
      tables.bigrams.push_back({(static_cast<uint64_t>(b) << ProjectKey::CharModel::kBits) | cp, 0.001f + 0.000001f * i});
    }
    tables.bigrams.push_back({(static_cast<uint64_t>(kB) << ProjectKey::CharModel::kBits) | a, 0.4f});
    tables.bigrams.push_back({(static_cast<uint64_t>(b) << ProjectKey::CharModel::kBits) | c, 0.25f});
    std::sort(tables.unigrams.begin(), tables.unigrams.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
    std::sort(tables.bigrams.begin(), tables.bigrams.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
    tables.bigramContexts = {{kB, 0.6f}, {b, 0.2f}};
    tables.trigramContexts = {{(static_cast<uint64_t>(a) << ProjectKey::CharModel::kBits) | b, 0.3f}};
    tables.trigrams = {
        {((static_cast<uint64_t>(a) << ProjectKey::CharModel::kBits) | b) << ProjectKey::CharModel::kBits | c, 0.5f},
        {((static_cast<uint64_t>(a) << ProjectKey::CharModel::kBits) | b) << ProjectKey::CharModel::kBits | 0x5180, 0.07f},
    };
    std::sort(tables.trigrams.begin(), tables.trigrams.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
    const std::string cmPath = tempPath("ComposerTest-char-cont.bin");
    assert(ProjectKey::CharModel::save(cmPath, tables));
    ProjectKey::CharModel cm;
    assert(cm.load(cmPath));
    std::vector<ProjectKey::CharModel::Continuation> deltas;
    const std::vector<std::pair<uint32_t, uint32_t>> contexts = {
        {kB, kB}, {kB, a}, {a, b}, {c, b}, {0x9999, 0x9998}, {0x9999, b}, {a, 0x9999},
    };
    const std::vector<uint32_t> probes = {a, b, c, 0x5000, 0x50FF, 0x5154, 0x5155, 0x5180, 0x51A3, 0x9997};
    for (const auto& [first, second] : contexts) {
      const double scale = cm.continuations(first, second, deltas);
      std::unordered_map<uint32_t, double> deltaMap;
      for (const auto& d : deltas) deltaMap[d.codePoint] += d.delta;
      for (uint32_t next : probes) {
        const double expected = cm.probability(first, second, next);
        const double actual = scale * cm.unigramProbability(next) + deltaMap[next];
        assert(std::fabs(expected - actual) <= 1e-12);
      }
    }
    std::filesystem::remove(cmPath);
  }

  // Soft touch-point spatial neighbor correction (Level 1 syllable validity, abbreviated guard,
  // and Level 2 lattice phrase correction).
  {
    // 1. Level 1 mid-syllable: t (ㄔ, alt r=ㄐ) + u (ㄧ) + 4 (ˋ) -> ㄐㄧˋ.
    ProjectKey::ZhuyinComposer sp(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                  nullptr, Composer::kCharWeight, nullptr, true, false, false);
    assert(sp.typeReadingKeyWithAlt('t', 'r', 0.2f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('u', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('4', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.readingCount() == 1 && !sp.segments().empty() && sp.segments()[0].reading == "ㄐㄧˋ");

    // 2. Level 1 tone: s (ㄋ) + u (ㄧ) + 7 (˙, alt 6=ˊ) -> ㄋㄧˊ.
    sp.clear();
    assert(sp.typeReadingKeyWithAlt('s', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('u', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('7', '6', 0.2f) == Composer::KeyResult::kHandled);
    assert(sp.readingCount() == 1 && !sp.segments().empty() && sp.segments()[0].reading == "ㄋㄧˊ");

    // 3. Abbreviated guard: s (ㄋ, alt d=ㄎ) + c (ㄏ) stays two open syllables ㄋ* + ㄏ*.
    sp.clear();
    assert(sp.typeReadingKeyWithAlt('s', 'd', 0.2f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('c', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.readingCount() == 2);

    // 4. Level 2 lattice phrase: q (ㄆ, alt w=ㄊ) + 8 (ㄚ) + Space + a (ㄇ) + p (ㄣ) + 7 (˙) -> 他們.
    sp.clear();
    assert(sp.typeReadingKeyWithAlt('q', 'w', 0.3f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('8', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.completeWithFirstTone() == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('a', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('p', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('7', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.text() == "他們" && !sp.segments().empty());
    auto cands = sp.candidates(sp.segments().front());
    assert(!cands.empty() && cands.front() == "他們");
    assert(sp.choose(sp.segments().front(), "他們") && sp.text() == "他們");

    // 5. Spatial altPenalty is a negative score penalty: a valid primary phrase must not flip to a weaker alt.
    sp.clear();
    assert(sp.typeReadingKeyWithAlt('w', 'q', 0.3f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('8', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.completeWithFirstTone() == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('a', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('p', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.typeReadingKeyWithAlt('7', 0, 0.0f) == Composer::KeyResult::kHandled);
    assert(sp.text() == "他們");
  }

  // Abbreviated Zhuyin multi-path syllable splitting, cross-slot phrases, mixed abbreviated+toned input,
  // and full-syllable rejoin on tone.
  {
    ProjectKey::ZhuyinComposer ab(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                  nullptr, Composer::kCharWeight, nullptr, /*abbreviated=*/true, false, false);
    auto typeSeq = [&](const std::string& keys) {
      ab.clear();
      for (char c : keys) {
        auto r = (c == ' ') ? ab.completeWithFirstTone() : ab.typeReadingKey(c);
        assert(r == Composer::KeyResult::kHandled);
      }
    };

    // 1. Pure first-symbol pairs that also form valid single syllables split into common words.
    typeSeq("wj");  // ㄊㄨ -> 台灣 / 臺灣
    assert(ab.readingCount() == 2 && (ab.text() == "台灣" || ab.text() == "臺灣"));

    typeSeq("au");  // ㄇㄧ -> 沒有
    assert(ab.readingCount() == 2 && ab.text() == "沒有");

    // 2. Cross-boundary abbreviated sentence: ㄨㄇㄧㄑ -> 我們 + ㄧ*-ㄑ* (要求 / 一起).
    typeSeq("jauf");
    assert(ab.readingCount() == 4 && ab.segments().size() == 2 && ab.segments()[0].text == "我們" &&
           ab.segments()[1].reading == "ㄧ*-ㄑ*");
    {
      auto cands = ab.candidates(ab.segments()[1]);
      assert(std::find(cands.begin(), cands.end(), "一起") != cands.end());
    }

    // 3. Backspace removes one typed key at a time and re-optimizes remaining untoned run.
    assert(ab.backspace());
    assert(ab.backspace());
    assert(ab.readingCount() == 2 && ab.text() == "我們");
    assert(ab.backspace());
    assert(ab.readingCount() == 1);
    assert(ab.backspace());
    assert(ab.readingCount() == 0 && ab.isEmpty());

    // 4. Re-merge when a following key makes a stronger merged phrase: ㄊㄨ -> 台灣, +ㄖ -> 突然.
    typeSeq("wjb");
    assert(ab.readingCount() == 2 && ab.text() == "突然");

    // Multi-word abbreviated sentence containing a split pair: ㄐㄊㄇㄧ -> 今天沒有.
    typeSeq("rwau");
    assert(ab.readingCount() == 4 && ab.text() == "今天沒有");

    // 5. Mixed abbreviated + full toned syllable: ㄊ + ㄨㄢ(1st tone) -> 台灣 (not rare 湍), ㄇ + ㄧㄡˇ -> 沒有.
    typeSeq("wj0 ");
    assert(ab.readingCount() == 2 && (ab.text() == "台灣" || ab.text() == "臺灣"));

    typeSeq("au.3");
    assert(ab.readingCount() == 2 && ab.text() == "沒有");

    // 6. Full toned syllables rejoin cleanly even after intermediate split on untoned prefix.
    typeSeq("wj6");  // ㄊㄨˊ
    assert(ab.readingCount() == 1 && ab.segments().size() == 1 && ab.segments()[0].reading == "ㄊㄨˊ");

    typeSeq("wj06");  // ㄊㄨㄢˊ
    assert(ab.readingCount() == 1 && ab.segments().size() == 1 && ab.segments()[0].reading == "ㄊㄨㄢˊ");

    typeSeq("au04");  // ㄇㄧㄢˋ
    assert(ab.readingCount() == 1 && ab.segments().size() == 1 && ab.segments()[0].reading == "ㄇㄧㄢˋ");

    typeSeq("su3");  // ㄋㄧˇ
    assert(ab.readingCount() == 1 && ab.text() == "你");

    // 7. Non-abbreviated mode must never split untoned syllables.
    ProjectKey::ZhuyinComposer fullOnly(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                        nullptr, Composer::kCharWeight, nullptr, /*abbreviated=*/false, false, false);
    assert(fullOnly.typeReadingKey('w') == Composer::KeyResult::kHandled);
    assert(fullOnly.typeReadingKey('j') == Composer::KeyResult::kHandled);
    assert(fullOnly.readingCount() <= 1 && fullOnly.pendingReading() == "ㄊㄨ");

    // 8. Abbreviated candidate ordering & lattice width: after 今天 (rw) + ㄎㄅ (d1), ㄎ*-ㄅ* candidates
    // (e.g. 課表) must come before 3-char wildcard collisions (ㄊ*-ㄎ*-ㄅ* like 桃科八), and bigram context
    // must be able to promote 課表 even when ranked past kWordsPerNode (10) in raw unigram order.
    typeSeq("rwd1");
    assert(ab.readingCount() == 4 && ab.segments().size() >= 2 && ab.segments().back().length == 2);
    {
      auto cands = ab.candidates(ab.segments().back(), /*fromEnd=*/true);
      auto posKebiao = std::find(cands.begin(), cands.end(), "課表");
      assert(posKebiao != cands.end());
      for (auto it = cands.begin(); it != posKebiao; ++it) {
        assert(ProjectKey::CharModel::CodePoints(*it).size() == 2);
      }
    }
    {
      std::string biPath = tempPath("ComposerTest-abbrev-kebiao.bin");
      assert(ProjectKey::Bigram::save(biPath, {"今天", "課表"}, {{0ull << 32 | 1, -0.2f}}));
      auto bi = std::make_shared<ProjectKey::Bigram>();
      assert(bi->load(biPath));
      ProjectKey::ZhuyinComposer abBi(lm, bi, nullptr, Composer::kContextWeight, Composer::kTrigramWeight,
                                      nullptr, Composer::kCharWeight, nullptr, /*abbreviated=*/true, false, false);
      for (char c : std::string("rwd1")) assert(abBi.typeReadingKey(c) == Composer::KeyResult::kHandled);
      assert(abBi.text() == "今天課表");
      std::remove(biPath.c_str());
    }
  }

  // GlideDecoder: Daqian Zhuyin (single syllable + abbreviated multi-syllable), Pinyin, and English QWERTY.
  {
    auto englishWords = std::make_shared<ProjectKey::EnglishWords>();
    const bool loadedEnglish = englishWords->load("core/data/english-words.txt") ||
                               englishWords->load("../../core/data/english-words.txt");
    assert(loadedEnglish && "english-words.txt not found");
    ProjectKey::GlideDecoder glide(lm, nullptr, englishWords, nullptr);

    auto makeGrid = [](const std::vector<std::string>& rows) {
      std::vector<ProjectKey::GlideKey> keys;
      for (size_t r = 0; r < rows.size(); ++r) {
        for (size_t c = 0; c < rows[r].size(); ++c) {
          char ch = rows[r][c];
          if (ch == ' ') continue;
          keys.push_back({ch, 20.0f + static_cast<float>(c) * 40.0f, 20.0f + static_cast<float>(r) * 50.0f, 36.0f, 44.0f});
        }
      }
      return keys;
    };
    auto synthPath = [](const std::vector<ProjectKey::GlideKey>& keys, const std::string& seq) {
      std::vector<ProjectKey::GlidePoint> pts;
      auto centerOf = [&](char ch) {
        for (const auto& k : keys) {
          if (k.key == ch) return std::pair<float, float>{k.x, k.y};
        }
        assert(false && "key not in synthetic layout");
        return std::pair<float, float>{0.0f, 0.0f};
      };
      for (size_t i = 0; i + 1 < seq.size(); ++i) {
        auto [x0, y0] = centerOf(seq[i]);
        auto [x1, y1] = centerOf(seq[i + 1]);
        for (int s = 0; s < 8; ++s) {
          float t = static_cast<float>(s) / 8.0f;
          pts.push_back({x0 + t * (x1 - x0), y0 + t * (y1 - y0), 0.01 * static_cast<double>(pts.size())});
        }
      }
      auto [xe, ye] = centerOf(seq.back());
      pts.push_back({xe, ye, 0.01 * static_cast<double>(pts.size())});
      return pts;
    };

    const auto daqian = makeGrid({"1234567890", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./"});
    // Zhuyin single toned syllable: ㄋ→ㄧ→ˇ ("su3")
    {
      auto res = glide.decodeZhuyin(synthPath(daqian, "su3"), daqian, /*abbreviated=*/true);
      assert(!res.empty() && res.front().text == "su3");
    }
    // Zhuyin single untoned syllable: ㄏ→ㄠ ("cl")
    {
      auto res = glide.decodeZhuyin(synthPath(daqian, "cl"), daqian, /*abbreviated=*/true);
      assert(!res.empty() && res.front().text == "cl");
    }
    // Zhuyin abbreviated 2-char word: ㄋ→ㄏ ("sc" -> 你好) and ㄨ→ㄇ ("ja" -> 我們)
    {
      auto res1 = glide.decodeZhuyin(synthPath(daqian, "sc"), daqian, /*abbreviated=*/true);
      assert(!res1.empty() && res1.front().text == "sc");
      auto res2 = glide.decodeZhuyin(synthPath(daqian, "ja"), daqian, /*abbreviated=*/true);
      assert(!res2.empty() && res2.front().text == "ja");
    }
    // Zhuyin abbreviated 4-char two-word glide: ㄨ→ㄇ→ㄧ→ㄑ ("jauf")
    {
      auto res = glide.decodeZhuyin(synthPath(daqian, "jauf"), daqian, /*abbreviated=*/true);
      assert(!res.empty() && res.front().text == "jauf");
    }

    const auto qwerty = makeGrid({"1234567890", "qwertyuiop", "asdfghjkl'", " zxcvbnm?!"});
    // Hanyu Pinyin single syllables: "hao", "zhong"
    {
      auto r1 = glide.decodePinyin(synthPath(qwerty, "hao"), qwerty, ProjectKey::Romanization::kHanyu, true);
      assert(!r1.empty() && r1.front().text == "hao");
      auto r2 = glide.decodePinyin(synthPath(qwerty, "zhong"), qwerty, ProjectKey::Romanization::kHanyu, true);
      assert(!r2.empty() && r2.front().text == "zhong");
    }
    // English QWERTY words: "hello", "world", "the", "keyboard"
    {
      auto r1 = glide.decodeEnglish(synthPath(qwerty, "helo"), qwerty);
      assert(!r1.empty() && r1.front().text == "hello");
      auto r2 = glide.decodeEnglish(synthPath(qwerty, "world"), qwerty);
      assert(!r2.empty() && r2.front().text == "world");
      auto r3 = glide.decodeEnglish(synthPath(qwerty, "the"), qwerty);
      assert(!r3.empty() && r3.front().text == "the");
      auto r4 = glide.decodeEnglish(synthPath(qwerty, "keyboard"), qwerty);
      assert(!r4.empty() && r4.front().text == "keyboard");
    }
  }

  // End-to-end regression guards for both rare-reading detection (Lexicon.cpp) and
  // proposal readingPrior scoring (LatticeWalk::addProposal).
  // (a) Mid-frequency exact-floor reading (摘 ㄓㄜˊ -6.80) must be flagged rare so a strong
  //     SentenceModel (+7.8 weighted) cannot hijack 去折吧 -> 去摘吧.
  // (b) Non-rare secondary reading ranked past kWordsPerNode (11th entry 讀 ㄓㄜˊ -5.50,
  //     primary ㄉㄨˊ -2.00 -> readingBonus -2.45) enters via Walk::addProposal() and must
  //     keep its readingPrior penalty so a moderate SentenceModel (+2.6 weighted) cannot hijack 折.
  {
    const std::string dictPath = tempPath("ComposerTest-rare-proposal-dict.txt");
    {
      std::ofstream out(dictPath, std::ios::binary);
      out << "# format org.openvanilla.mcbopomofo.sorted\n"
          << "ㄅㄚ˙ 吧 -3.00\n"
          << "ㄉㄨˊ 讀 -2.00\n"
          << "ㄉㄨˊ-ㄕㄨ 讀書 -3.00\n"
          << "ㄑㄩˋ 去 -3.00\n"
          << "ㄓㄜ 折 -6.00\n"
          << "ㄓㄜˊ 折 -4.35\n"
          << "ㄓㄜˊ 哲 -5.00\n"
          << "ㄓㄜˊ 摺 -5.10\n"
          << "ㄓㄜˊ 輒 -5.20\n"
          << "ㄓㄜˊ 轍 -5.30\n"
          << "ㄓㄜˊ 懾 -5.35\n"
          << "ㄓㄜˊ 褶 -5.40\n"
          << "ㄓㄜˊ 謫 -5.42\n"
          << "ㄓㄜˊ 蜇 -5.44\n"
          << "ㄓㄜˊ 蟄 -5.46\n"
          << "ㄓㄜˊ 讀 -5.50\n"  // rank 11 (past kWordsPerNode): enters via addProposal()
          << "ㄓㄜˊ 摘 -6.80\n"  // rank 12: exact-floor rare reading
          << "ㄓㄞ 摘 -4.90\n"
          << "ㄓㄞ-ㄧㄠˋ 摘要 -4.50\n";
    }
    auto synthLm = std::make_shared<ProjectKey::Lexicon>();
    synthLm->loadLanguageModel(dictPath.c_str());
    assert(synthLm->readingPrior("ㄓㄜˊ", "摘").rare);
    assert(!synthLm->readingPrior("ㄓㄜˊ", "讀").rare);
    assert(synthLm->readingPrior("ㄓㄜˊ", "讀").penalty <= -3.0);

    // Bigram with a single non-interfering pair enables full multi-candidate rerank (isLoaded() == true).
    auto bg = std::make_shared<ProjectKey::Bigram>();
    {
      const std::string bgPath = tempPath("ComposerTest-rare-proposal-bigram.bin");
      assert(ProjectKey::Bigram::save(bgPath, {"去", "吧"}, {{1ull, -1.0f}}));
      assert(bg->load(bgPath));
    }

    // (a) Strong neural preference for 摘 (fp16 6.0 -> ~+7.8 weighted) beats unigram+readingBonus
    //     (3.78) but loses once rareReading adds kRareReadingSwap (6.0 -> 9.78).
    {
      const std::string sentPath = tempPath("ComposerTest-rare-midfreq.bin");
      WriteSentenceModel(sentPath, {"去", "折", "哲", "摘", "吧"}, "摘", 0x4600);  // fp16 6.0
      auto advSent = std::make_shared<ProjectKey::SentenceModel>();
      assert(advSent->load(sentPath));
      Composer zh(synthLm, bg);
      zh.setSentenceModel(advSent);
      type(zh, "fm45k6187");  // 去折吧 (ㄑㄩˋ ㄓㄜˊ ㄅㄚ˙)
      assert(zh.text() == "去折吧");
    }

    // (b) Moderate neural preference for 讀 (fp16 2.0 -> ~+2.6 weighted) beats unigram gap (1.15)
    //     when addProposal() drops readingBonus, but loses once addProposal() applies it (+2.45 -> 3.60).
    {
      const std::string sentPath = tempPath("ComposerTest-proposal-prior.bin");
      WriteSentenceModel(sentPath, {"去", "折", "哲", "讀", "吧"}, "讀", 0x4000);  // fp16 2.0
      auto advSent = std::make_shared<ProjectKey::SentenceModel>();
      assert(advSent->load(sentPath));
      Composer zh(synthLm, bg);
      zh.setSentenceModel(advSent);
      type(zh, "fm45k6187");  // 去折吧 (ㄑㄩˋ ㄓㄜˊ ㄅㄚ˙)
      assert(zh.text() == "去折吧");
    }
  }

  // Scored secondary readings above exact floor (-6.75), such as trained 血 ㄒㄩㄝˋ (-6.62),
  // must NOT be marked rare by the mid-frequency floor rule, while exact-floor (-6.80) readings are.
  {
    const std::string synthPath = tempPath("ComposerTest-rare-floor.txt");
    {
      std::ofstream out(synthPath, std::ios::binary);
      out << "# format org.openvanilla.mcbopomofo.sorted\n"
          << "ㄒㄧㄝˇ 血 -3.99\n"
          << "ㄒㄧㄝˇ-ㄧㄝˋ 血液 -4.00\n"
          << "ㄒㄩㄝˋ 血 -6.62\n"
          << "ㄓㄜˊ 摘 -6.80\n"
          << "ㄓㄞ 摘 -4.90\n"
          << "ㄓㄞ-ㄧㄠˋ 摘要 -4.50\n";
    }
    auto synthLm = std::make_shared<ProjectKey::Lexicon>();
    synthLm->loadLanguageModel(synthPath.c_str());
    assert(!synthLm->readingPrior("ㄒㄩㄝˋ", "血").rare);
    assert(synthLm->readingPrior("ㄓㄜˊ", "摘").rare);
    assert(!synthLm->readingPrior("ㄓㄞ", "摘").rare);
  }

  // #250 64/65-key chunk boundaries (without Controller overflow) and finishNumber/endOpenSyllable after 1/4 + 8.
  {
    ProjectKey::ZhuyinComposer zh(lm, nullptr, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, nullptr,
                                  Composer::kCharWeight, nullptr, /*abbreviated=*/false, /*omitTones=*/false, false);
    ProjectKey::ZhuyinMixedConfig cfg;
    cfg.englishEnabled = true;
    cfg.isEnglish = [](const std::string& w) { return w == "github" || w == "gitlab" || w == "hello"; };
    zh.setMixedConfig(cfg);
    auto runKeys = [&](const std::string& keys) {
      zh.clear();
      assert(zh.typeKeys(keys));
      return zh.text() + zh.pendingReading();
    };
    assert(runKeys(std::string(64, '.')) == std::string(64, '.'));
    assert(runKeys(std::string(65, '.')) == std::string(65, '.'));
    assert(runKeys(std::string(65, '.') + "3") == std::string(64, '.') + "偶");
    std::string digits64 = "56" + std::string(62, '8');
    std::string digits65 = "56" + std::string(63, '8');
    assert(runKeys(digits64) == digits64);
    assert(runKeys(digits65) == digits65);
    assert(runKeys(std::string(64, '8') + std::string(8, '.')) == std::string(64, '8') + std::string(8, '.'));
    assert(runKeys(std::string(64, '8') + std::string(9, '.')) == std::string(64, '8') + std::string(9, '.'));
    assert(runKeys(std::string(63, '8') + "..3") == std::string(63, '8') + "..3");
    assert(runKeys(std::string(64, '8') + "..3") == std::string(64, '8') + "..3");
    assert(runKeys("..3") == "偶");
    assert(runKeys("hello" + std::string(64, '8')) == "hello" + std::string(64, '8'));
    assert(runKeys("hello" + std::string(65, '8')) == "hello" + std::string(65, '8'));
    assert(runKeys("hello" + std::string(66, '8')) == "hello" + std::string(66, '8'));
    zh.clear();
    assert(zh.typeKeys("1/48"));
    zh.finishNumber();
    assert(zh.text() == "蹦" && zh.pendingReading() == "ㄚ");
    zh.endOpenSyllable();
    assert(zh.text().starts_with("蹦") && zh.text() != "1/48");
  }

  std::printf("ComposerTest passed\n");
  return 0;
}
