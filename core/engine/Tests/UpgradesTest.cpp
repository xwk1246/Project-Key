// Comprehensive verification test suite for Project Key engine upgrades:
// Reading Prior, 64-char Recurrence, Tone-3 Sandhi, Learn Guard, Sentence-Level Doubtful,
// PKSM0002 INT8 SentenceModel, UserChoices (decay/anti-pollution/new-word/forget/dictation),
// MixedWords, Privacy Gate & DiagLog, Context-Aware iOS KeyOdds, and WASM C-ABI Bridge.
// Usage: UpgradesTest <data.txt> <mixed-words>
#undef NDEBUG
#include "TestDirectory.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engines/Composer.h"
#include "controller/Controller.h"
#include "KeyOdds.h"
#include "model/MixedWords.h"
#include "model/SentenceRerank.h"
#include "model/UserChoices.h"
#include "../../platforms/macos/Sources/DiagLog.h"

extern "C" {
int pk_init(const char* dataPath, const char* mixedWordsPath);
void pk_reset();
void pk_set_text_before(const char* text);
int pk_type_key(int ch);
int pk_choose_segment(int segmentIndex, const char* value);
const char* pk_state_json();
}

namespace {

using ProjectKey::Composer;
using ProjectKey::Controller;
using ProjectKey::Environment;
using ProjectKey::Key;
using ProjectKey::KeyEvent;
using ProjectKey::Lexicon;
using ProjectKey::MixedWords;
using ProjectKey::SentenceModel;
using ProjectKey::Setting;
using ProjectKey::Settings;
using ProjectKey::UserChoices;

void TypeKeys(Composer& composer, const std::string& keys) {
  for (char key : keys) {
    auto res = key == ' ' ? composer.completeWithFirstTone() : composer.typeReadingKey(key);
    assert(res == Composer::KeyResult::kHandled);
  }
}

std::string TempPath(const char* name) {
  return (TestRoot() / name).string();
}

class MemorySettings : public Settings {
 public:
  std::optional<int> stored(Setting setting) const override {
    auto it = values_.find(static_cast<int>(setting));
    return it == values_.end() ? std::nullopt : std::optional<int>(it->second);
  }
  void set(Setting setting, int value) override { values_[static_cast<int>(setting)] = value; }

 private:
  std::unordered_map<int, int> values_;
};

class MockClient : public ProjectKey::Client {
 public:
  std::string inserted;
  std::string beforeCaret;
  std::string sentence;
  ProjectKey::PanelContent panel;
  int beeps = 0;
  void insertText(const std::string& text) override { inserted += text; }
  void setComposition(const ProjectKey::Composition& composition) override { sentence = composition.sentence; }
  void showPanel(const ProjectKey::PanelContent& content) override { panel = content; }
  void hidePanel() override {}
  void showIndicator(const std::string&) override {}
  void beep() override { beeps++; }
  std::string textBeforeCaret() override { return beforeCaret; }
};

// Writes a synthetic PKSM0002 (per-row INT8) SentenceModel mirroring ComposerTest's WriteSentenceModel.
void WriteSentenceModelV2(const std::string& path, const std::vector<std::string>& characters, const char* favored,
                          uint32_t flags = 1, float favoredLogit = 8.0f) {
  const uint32_t embd = 2, context = 16, vocab = 5 + static_cast<uint32_t>(characters.size());
  std::ofstream out(path, std::ios::binary);
  out.write("PKSM0002", 8);
  for (uint32_t v : {vocab, 1u, 1u, embd, context, flags}) out.write(reinterpret_cast<const char*>(&v), 4);
  std::vector<uint32_t> codePoints(5, 0);
  for (const std::string& c : characters) codePoints.push_back(ProjectKey::CharModel::CodePoints(c)[0]);
  out.write(reinterpret_cast<const char*>(codePoints.data()), codePoints.size() * 4);

  auto writeZerosF32 = [&](size_t count) {
    std::vector<float> z(count, 0.0f);
    out.write(reinterpret_cast<const char*>(z.data()), static_cast<std::streamsize>(z.size() * sizeof(float)));
  };
  auto writeZeroInt8Matrix = [&](size_t rows, size_t cols) {
    std::vector<float> scales(rows, 1.0f);
    std::vector<int8_t> data(rows * cols, 0);
    out.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * sizeof(float)));
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  };

  // tokenEmbedding [vocab][embd]: favored row has [favoredLogit, 0.0] -> scale = favoredLogit/127.0, q = [127, 0]
  std::vector<float> tokScales(vocab, 1.0f);
  std::vector<int8_t> tokData(vocab * embd, 0);
  for (size_t v = 5; v < vocab; v++) {
    if (favored && characters[v - 5] == favored) {
      tokScales[v] = favoredLogit / 127.0f;
      tokData[v * embd] = 127;
    }
  }
  out.write(reinterpret_cast<const char*>(tokScales.data()), static_cast<std::streamsize>(tokScales.size() * sizeof(float)));
  out.write(reinterpret_cast<const char*>(tokData.data()), static_cast<std::streamsize>(tokData.size()));

  writeZerosF32(context * embd);          // positionEmbedding
  writeZerosF32(embd);                    // ln1w
  writeZerosF32(embd);                    // ln1b
  writeZeroInt8Matrix(embd, 3 * embd);    // attnW
  writeZerosF32(3 * embd);                // attnB
  writeZeroInt8Matrix(embd, embd);        // projW
  writeZerosF32(embd);                    // projB
  writeZerosF32(embd);                    // ln2w
  writeZerosF32(embd);                    // ln2b
  writeZeroInt8Matrix(embd, 4 * embd);    // fcW
  writeZerosF32(4 * embd);                // fcB
  writeZeroInt8Matrix(4 * embd, embd);    // fcProjW
  writeZerosF32(embd);                    // fcProjB
  writeZerosF32(embd);                    // lnfW
  float lnfB[2] = {favored ? 1.0f : 0.0f, 0.0f};
  out.write(reinterpret_cast<const char*>(lnfB), sizeof(lnfB));
  if ((flags & SentenceModel::kFlagSelfNormalized) != 0) {
    float logZConst = 5.0f;
    out.write(reinterpret_cast<const char*>(&logZConst), sizeof(logZConst));
  }
}

void TestReadingPrior(std::shared_ptr<Lexicon> lm) {
  // Rare reading ㄎㄨㄞˋ for 會 is strongly penalized; primary ㄏㄨㄟˋ and sandhi 一/不 are untouched.
  double huiKuai = lm->readingPenalty("ㄎㄨㄞˋ", "會");
  double huiHui = lm->readingPenalty("ㄏㄨㄟˋ", "會");
  double yiSandhi = lm->readingPenalty("ㄧˊ", "一");
  double buSandhi = lm->readingPenalty("ㄅㄨˊ", "不");
  double hePrimary = lm->readingPenalty("ㄏㄜˊ", "和");
  assert(huiKuai < -2.0);
  assert(huiHui == 0.0);
  assert(yiSandhi == 0.0);
  assert(buSandhi == 0.0);
  assert(hePrimary == 0.0);
  std::printf("  [ok] ReadingPrior (ㄎㄨㄞˋ 會=%.2f, ㄏㄜˊ 和=%.2f)\n", huiKuai, hePrimary);
}

void TestRecurrence64AndSandhi(std::shared_ptr<Lexicon> lm) {
  // 1. 64-char recurrence across an intervening clause with punctuation.
  std::string bgPath = TempPath("UpgradesTest-recur-bg.bin");
  assert(ProjectKey::Bigram::save(bgPath, {"反映", "反應"}, {{0ull << 32 | 0, -5.0f}}));
  auto bg = std::make_shared<ProjectKey::Bigram>();
  assert(bg->load(bgPath));
  Composer c(lm, bg);
  TypeKeys(c, "z03u/4");  // without prior context -> 反應
  assert(c.text() == "反應");
  c.clear();
  c.setTextBefore("我們先整理一下用戶的反映，接下來還要確認這三十個字之後再繼續討論大家的");
  TypeKeys(c, "z03u/4");  // ㄈㄢˇ ㄧㄥˋ -> boosted to 反映 by 64-char recurrence!
  assert(c.text() == "反映");
  std::remove(bgPath.c_str());

  // 2. Tone-3 sandhi fallback for a tone-2 syllable absent from dictionary (ㄨㄛˊ -> ㄨㄛˇ).
  Composer sandhi(lm);
  assert(sandhi.typeReadingKey('j') == Composer::KeyResult::kHandled);
  assert(sandhi.typeReadingKey('i') == Composer::KeyResult::kHandled);
  assert(sandhi.typeReadingKey('6') == Composer::KeyResult::kHandled);  // ㄨㄛˊ -> ㄨㄛˇ
  assert(sandhi.text() == "我");
  std::printf("  [ok] Recurrence64 & Tone-3 Sandhi\n");
}

void TestPksmV2AndLearnGuard(std::shared_ptr<Lexicon> lm) {
  std::string v2Path = TempPath("UpgradesTest-v2.bin");
  WriteSentenceModelV2(v2Path, {"候", "選", "字", "自"}, "自", /*flags=*/1);
  auto model = std::make_shared<SentenceModel>();
  assert(model->load(v2Path));
  assert(model->formatVersion() == 2 && model->flags() == 1);
  SentenceModel::Cache cache;
  auto enc = model->encode(ProjectKey::CharModel::CodePoints("候選自"));
  auto encAlt = model->encode(ProjectKey::CharModel::CodePoints("候選字"));
  assert(enc && encAlt);
  auto scores = model->log10Probabilities({*enc, *encAlt}, cache);
  assert(scores[0] > scores[1] + 2.0);

  // Self-normalized PKSM0002 (flags |= kFlagSelfNormalized) with trailing float32 logZConst = 5.0.
  std::string v2SnPath = TempPath("UpgradesTest-v2-sn.bin");
  WriteSentenceModelV2(v2SnPath, {"候", "選", "字", "自"}, "自", SentenceModel::kFlagSelfNormalized);
  auto snModel = std::make_shared<SentenceModel>();
  assert(snModel->load(v2SnPath));
  assert(snModel->flags() == SentenceModel::kFlagSelfNormalized);
  SentenceModel::Cache snCache;
  auto snScores = snModel->log10Probabilities({*snModel->encode(ProjectKey::CharModel::CodePoints("候選自")),
                                               *snModel->encode(ProjectKey::CharModel::CodePoints("候選字"))},
                                              snCache);
  // 4 transitions: first 3 tokens have dot=0, last token "自" has dot=8 (vs 0 for "字"), each minus logZ=5.0.
  const double expectedWin = (8.0 - 4 * 5.0) / std::log(10.0);
  const double expectedLose = (-4 * 5.0) / std::log(10.0);
  assert(std::abs(snScores[0] - expectedWin) < 0.05);
  assert(std::abs(snScores[1] - expectedLose) < 1e-4);
  snModel.reset();
  std::remove(v2SnPath.c_str());

  // Learn Guard: once user explicitly picks 字, SentenceModel favoring 自 must NOT revert it.
  std::string bgPath = TempPath("UpgradesTest-guard-bg.bin");
  assert(ProjectKey::Bigram::save(bgPath, {"候選", "字", "自"}, {{0ull << 32 | 0, -5.0f}}));
  auto bg = std::make_shared<ProjectKey::Bigram>();
  assert(bg->load(bgPath));
  Composer c(lm, bg);
  c.setSentenceModel(model);
  TypeKeys(c, "c.4vm03y4");  // 候選自 (sentence model favors 自)
  assert(c.text() == "候選自");
  assert(c.choose(c.segments().back(), "字", /*fromEnd=*/true));
  assert(c.text() == "候選字");  // Learn Guard keeps user's explicit choice!
  std::remove(v2Path.c_str());
  std::remove(bgPath.c_str());

  // Wide SIMD exercise (embd=32 > 16, context=64): verifies AVX2/FMA/F16C paths on both PKSM0001 and PKSM0002.
  auto floatToHalf = [](float value) -> uint16_t {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    uint32_t sign = (bits >> 16) & 0x8000u;
    int exp = static_cast<int>((bits >> 23) & 0xff) - 127 + 15;
    uint32_t mant = (bits >> 13) & 0x3ffu;
    if ((bits & 0x7fffffffu) == 0) return static_cast<uint16_t>(sign);
    if (exp <= 0) return static_cast<uint16_t>(sign);
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | mant);
  };
  const std::vector<std::string> simdChars = {"候", "選", "字", "自", "今", "天", "好"};
  const uint32_t sVocab = 5 + static_cast<uint32_t>(simdChars.size());
  const uint32_t sLayers = 1, sHeads = 2, sEmbd = 32, sContext = 64;
  std::vector<uint32_t> sCodePoints(5, 0);
  for (const std::string& ch : simdChars) sCodePoints.push_back(ProjectKey::CharModel::CodePoints(ch)[0]);

  auto buildFp16Wide = [&](const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    out.write("PKSM0001", 8);
    for (uint32_t v : {sVocab, sLayers, sHeads, sEmbd, sContext}) out.write(reinterpret_cast<const char*>(&v), 4);
    out.write(reinterpret_cast<const char*>(sCodePoints.data()), sCodePoints.size() * 4);
    auto writeH = [&](size_t count, const std::function<float(size_t)>& fn) {
      std::vector<uint16_t> buf(count);
      for (size_t i = 0; i < count; i++) buf[i] = floatToHalf(fn(i));
      out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * sizeof(uint16_t)));
    };
    writeH(sVocab * sEmbd, [&](size_t idx) {
      size_t r = idx / sEmbd, c = idx % sEmbd;
      if (r == 5 + 3 && c == 0) return 2.0f;  // "自" favored
      return (c == (r % sEmbd)) ? 0.25f : 0.0f;
    });
    writeH(sContext * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 7) - 3) * 0.01f; });
    writeH(sEmbd, [](size_t) { return 1.0f; });
    writeH(sEmbd, [](size_t) { return 0.0f; });
    writeH(sEmbd * 3 * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 11) - 5) * 0.01f; });
    writeH(3 * sEmbd, [](size_t) { return 0.0f; });
    writeH(sEmbd * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 9) - 4) * 0.01f; });
    writeH(sEmbd, [](size_t) { return 0.0f; });
    writeH(sEmbd, [](size_t) { return 1.0f; });
    writeH(sEmbd, [](size_t) { return 0.0f; });
    writeH(sEmbd * 4 * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 13) - 6) * 0.01f; });
    writeH(4 * sEmbd, [](size_t) { return 0.0f; });
    writeH(4 * sEmbd * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 13) - 6) * 0.01f; });
    writeH(sEmbd, [](size_t) { return 0.0f; });
    writeH(sEmbd, [](size_t) { return 0.02f; });
    writeH(sEmbd, [](size_t c) { return c == 0 ? 3.5f : 0.0f; });
  };
  auto buildInt8Wide = [&](const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    out.write("PKSM0002", 8);
    for (uint32_t v : {sVocab, sLayers, sHeads, sEmbd, sContext, 0u}) out.write(reinterpret_cast<const char*>(&v), 4);
    out.write(reinterpret_cast<const char*>(sCodePoints.data()), sCodePoints.size() * 4);
    auto writeF32 = [&](size_t count, const std::function<float(size_t)>& fn) {
      std::vector<float> buf(count);
      for (size_t i = 0; i < count; i++) buf[i] = fn(i);
      out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * sizeof(float)));
    };
    auto writeQ8 = [&](size_t rows, size_t cols, const std::function<float(size_t)>& fn) {
      std::vector<float> scales(rows, 1.0f);
      std::vector<int8_t> data(rows * cols, 0);
      for (size_t r = 0; r < rows; r++) {
        float rowMax = 0.0f;
        for (size_t c = 0; c < cols; c++) rowMax = std::max(rowMax, std::abs(fn(r * cols + c)));
        scales[r] = rowMax > 0.0f ? rowMax / 127.0f : 1.0f;
        for (size_t c = 0; c < cols; c++) {
          data[r * cols + c] = static_cast<int8_t>(std::lround(fn(r * cols + c) / scales[r]));
        }
      }
      out.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * sizeof(float)));
      out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    };
    writeQ8(sVocab, sEmbd, [&](size_t idx) {
      size_t r = idx / sEmbd, c = idx % sEmbd;
      if (r == 5 + 3 && c == 0) return 2.0f;
      return (c == (r % sEmbd)) ? 0.25f : 0.0f;
    });
    writeF32(sContext * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 7) - 3) * 0.01f; });
    writeF32(sEmbd, [](size_t) { return 1.0f; });
    writeF32(sEmbd, [](size_t) { return 0.0f; });
    writeQ8(sEmbd, 3 * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 11) - 5) * 0.01f; });
    writeF32(3 * sEmbd, [](size_t) { return 0.0f; });
    writeQ8(sEmbd, sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 9) - 4) * 0.01f; });
    writeF32(sEmbd, [](size_t) { return 0.0f; });
    writeF32(sEmbd, [](size_t) { return 1.0f; });
    writeF32(sEmbd, [](size_t) { return 0.0f; });
    writeQ8(sEmbd, 4 * sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 13) - 6) * 0.01f; });
    writeF32(4 * sEmbd, [](size_t) { return 0.0f; });
    writeQ8(4 * sEmbd, sEmbd, [&](size_t idx) { return (static_cast<int>(idx % 13) - 6) * 0.01f; });
    writeF32(sEmbd, [](size_t) { return 0.0f; });
    writeF32(sEmbd, [](size_t) { return 0.02f; });
    writeF32(sEmbd, [](size_t c) { return c == 0 ? 3.5f : 0.0f; });
  };

  std::string fp16Path = TempPath("UpgradesTest-wide-fp16.bin");
  std::string int8Path = TempPath("UpgradesTest-wide-int8.bin");
  buildFp16Wide(fp16Path);
  buildInt8Wide(int8Path);
  auto wideFp16 = std::make_shared<SentenceModel>();
  auto wideInt8 = std::make_shared<SentenceModel>();
  assert(wideFp16->load(fp16Path) && wideInt8->load(int8Path));
  SentenceModel::Cache c1, c2;
  std::vector<uint32_t> longSeq;
  for (int i = 0; i < 10; i++) longSeq.push_back(ProjectKey::CharModel::CodePoints("候")[0]);
  longSeq.push_back(ProjectKey::CharModel::CodePoints("自")[0]);
  std::vector<uint32_t> altSeq = longSeq;
  altSeq.back() = ProjectKey::CharModel::CodePoints("字")[0];
  auto sFp16 = wideFp16->log10Probabilities({*wideFp16->encode(longSeq), *wideFp16->encode(altSeq)}, c1);
  auto sInt8 = wideInt8->log10Probabilities({*wideInt8->encode(longSeq), *wideInt8->encode(altSeq)}, c2);
  assert(sFp16[0] > sFp16[1] + 2.0 && sInt8[0] > sInt8[1] + 2.0);
  assert(std::abs(sFp16[0] - sInt8[0]) < 0.2 && std::abs(sFp16[1] - sInt8[1]) < 0.2);

  // Compare two layers and 37 positions (runs of 32 and 5) with scalar GPT-2.
  // At width 136 even four workers get full 32-column strips plus a tail.
  for (uint32_t oEmbd : {40u, 136u}) {
    const std::vector<std::string> oddChars = {
        "候", "選", "字", "自", "今", "天", "好", "日", "一",
        "二", "三", "四", "五", "六", "七", "八", "九", "十",
    };
    const uint32_t oVocab = 5 + static_cast<uint32_t>(oddChars.size());  // 23 (non-multiple of 8/16)
    const uint32_t oLayers = 2, oHeads = 2, oContext = 32;
    std::vector<uint32_t> oCps(5, 0);
    for (const std::string& ch : oddChars) oCps.push_back(ProjectKey::CharModel::CodePoints(ch)[0]);

    auto tokFn = [&](size_t idx) -> float {
      size_t r = idx / oEmbd, c = idx % oEmbd;
      if (r == 5 + 3 && c == 0) return 1.5f;
      return (c == (r % oEmbd)) ? 0.25f : ((static_cast<int>((idx * 7) % 13) - 6) * 0.01f);
    };
    auto posFn = [&](size_t idx) -> float { return (static_cast<int>((idx * 5) % 11) - 5) * 0.01f; };
    auto lnwFn = [&](size_t c) -> float { return 0.9f + static_cast<float>(c % 5) * 0.05f; };
    auto lnbFn = [&](size_t c) -> float { return (static_cast<int>(c % 7) - 3) * 0.01f; };
    auto qkvFn = [&](size_t layer, size_t idx) -> float {
      return (static_cast<int>((idx * 3 + layer * 17) % 15) - 7) * 0.01f;
    };
    auto projFn = [&](size_t layer, size_t idx) -> float {
      return (static_cast<int>((idx * 5 + layer * 13) % 11) - 5) * 0.01f;
    };
    auto fcFn = [&](size_t layer, size_t idx) -> float {
      return (static_cast<int>((idx * 7 + layer * 19) % 13) - 6) * 0.01f;
    };
    auto fcProjFn = [&](size_t layer, size_t idx) -> float {
      return (static_cast<int>((idx * 9 + layer * 23) % 13) - 6) * 0.01f;
    };
    auto biasFn = [&](size_t layer, size_t idx) -> float {
      return (static_cast<int>((idx + layer * 3) % 9) - 4) * 0.005f;
    };
    auto lnfWFn = [&](size_t c) -> float { return 0.1f + static_cast<float>(c % 3) * 0.02f; };
    auto lnfBFn = [&](size_t c) -> float { return c == 0 ? 1.0f : (static_cast<int>(c % 5) - 2) * 0.02f; };

    std::string oddFp16Path = TempPath("UpgradesTest-odd-fp16.bin");
    std::string oddInt8Path = TempPath("UpgradesTest-odd-int8.bin");
    std::vector<std::vector<float>> refFp16Tok(oVocab, std::vector<float>(oEmbd));
    std::vector<std::vector<float>> refInt8Tok(oVocab, std::vector<float>(oEmbd));

    auto halfRound = [&](float v) -> float {
      uint16_t h = floatToHalf(v);
      uint32_t sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ff, bits;
      if (e == 0) {
        if (m == 0) {
          bits = sign;
        } else {
          e = 113;
          while (!(m & 0x400)) { m <<= 1; e--; }
          bits = sign | (e << 23) | ((m & 0x3ff) << 13);
        }
      } else if (e == 31) {
        bits = sign | 0x7f800000u | (m << 13);
      } else {
        bits = sign | ((e + 112) << 23) | (m << 13);
      }
      float outF;
      std::memcpy(&outF, &bits, sizeof(outF));
      return outF;
    };

    struct LayerMats {
      std::vector<float> ln1w, ln1b, attnW, attnB, projW, projB, ln2w, ln2b, fcW, fcB, fcProjW, fcProjB;
    };
    struct ScalarWeights {
      std::vector<float> tok, pos, lnfW, lnfB;
      std::vector<LayerMats> layers;
    } refFp16W, refInt8W;

    auto writeFp16Odd = [&]() {
      std::ofstream out(oddFp16Path, std::ios::binary);
      out.write("PKSM0001", 8);
      for (uint32_t v : {oVocab, oLayers, oHeads, oEmbd, oContext}) out.write(reinterpret_cast<const char*>(&v), 4);
      out.write(reinterpret_cast<const char*>(oCps.data()), oCps.size() * 4);
      auto putH = [&](size_t count, const std::function<float(size_t)>& fn, std::vector<float>& dst) {
        dst.resize(count);
        std::vector<uint16_t> buf(count);
        for (size_t i = 0; i < count; i++) {
          buf[i] = floatToHalf(fn(i));
          dst[i] = halfRound(fn(i));
        }
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * 2));
      };
      putH(oVocab * oEmbd, tokFn, refFp16W.tok);
      putH(oContext * oEmbd, posFn, refFp16W.pos);
      refFp16W.layers.resize(oLayers);
      for (size_t l = 0; l < oLayers; l++) {
        auto& lmRef = refFp16W.layers[l];
        putH(oEmbd, lnwFn, lmRef.ln1w);
        putH(oEmbd, lnbFn, lmRef.ln1b);
        putH(oEmbd * 3 * oEmbd, [&](size_t i) { return qkvFn(l, i); }, lmRef.attnW);
        putH(3 * oEmbd, [&](size_t i) { return biasFn(l, i); }, lmRef.attnB);
        putH(oEmbd * oEmbd, [&](size_t i) { return projFn(l, i); }, lmRef.projW);
        putH(oEmbd, [&](size_t i) { return biasFn(l, i + 100); }, lmRef.projB);
        putH(oEmbd, lnwFn, lmRef.ln2w);
        putH(oEmbd, lnbFn, lmRef.ln2b);
        putH(oEmbd * 4 * oEmbd, [&](size_t i) { return fcFn(l, i); }, lmRef.fcW);
        putH(4 * oEmbd, [&](size_t i) { return biasFn(l, i + 200); }, lmRef.fcB);
        putH(4 * oEmbd * oEmbd, [&](size_t i) { return fcProjFn(l, i); }, lmRef.fcProjW);
        putH(oEmbd, [&](size_t i) { return biasFn(l, i + 300); }, lmRef.fcProjB);
      }
      putH(oEmbd, lnfWFn, refFp16W.lnfW);
      putH(oEmbd, lnfBFn, refFp16W.lnfB);
    };

    auto writeInt8Odd = [&]() {
      std::ofstream out(oddInt8Path, std::ios::binary);
      out.write("PKSM0002", 8);
      for (uint32_t v : {oVocab, oLayers, oHeads, oEmbd, oContext, 0u}) out.write(reinterpret_cast<const char*>(&v), 4);
      out.write(reinterpret_cast<const char*>(oCps.data()), oCps.size() * 4);
      auto putF = [&](size_t count, const std::function<float(size_t)>& fn, std::vector<float>& dst) {
        dst.resize(count);
        for (size_t i = 0; i < count; i++) dst[i] = fn(i);
        out.write(reinterpret_cast<const char*>(dst.data()), static_cast<std::streamsize>(dst.size() * 4));
      };
      auto putQ = [&](size_t rows, size_t cols, const std::function<float(size_t)>& fn, std::vector<float>& dst) {
        dst.resize(rows * cols);
        std::vector<float> scales(rows, 1.0f);
        std::vector<int8_t> data(rows * cols, 0);
        for (size_t r = 0; r < rows; r++) {
          float rMax = 0.0f;
          for (size_t c = 0; c < cols; c++) rMax = std::max(rMax, std::abs(fn(r * cols + c)));
          scales[r] = rMax > 0.0f ? rMax / 127.0f : 1.0f;
          for (size_t c = 0; c < cols; c++) {
            int8_t q = static_cast<int8_t>(std::lround(fn(r * cols + c) / scales[r]));
            data[r * cols + c] = q;
            dst[r * cols + c] = static_cast<float>(q) * scales[r];
          }
        }
        out.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * 4));
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
      };
      putQ(oVocab, oEmbd, tokFn, refInt8W.tok);
      putF(oContext * oEmbd, posFn, refInt8W.pos);
      refInt8W.layers.resize(oLayers);
      for (size_t l = 0; l < oLayers; l++) {
        auto& lmRef = refInt8W.layers[l];
        putF(oEmbd, lnwFn, lmRef.ln1w);
        putF(oEmbd, lnbFn, lmRef.ln1b);
        putQ(oEmbd, 3 * oEmbd, [&](size_t i) { return qkvFn(l, i); }, lmRef.attnW);
        putF(3 * oEmbd, [&](size_t i) { return biasFn(l, i); }, lmRef.attnB);
        putQ(oEmbd, oEmbd, [&](size_t i) { return projFn(l, i); }, lmRef.projW);
        putF(oEmbd, [&](size_t i) { return biasFn(l, i + 100); }, lmRef.projB);
        putF(oEmbd, lnwFn, lmRef.ln2w);
        putF(oEmbd, lnbFn, lmRef.ln2b);
        putQ(oEmbd, 4 * oEmbd, [&](size_t i) { return fcFn(l, i); }, lmRef.fcW);
        putF(4 * oEmbd, [&](size_t i) { return biasFn(l, i + 200); }, lmRef.fcB);
        putQ(4 * oEmbd, oEmbd, [&](size_t i) { return fcProjFn(l, i); }, lmRef.fcProjW);
        putF(oEmbd, [&](size_t i) { return biasFn(l, i + 300); }, lmRef.fcProjB);
      }
      putF(oEmbd, lnfWFn, refInt8W.lnfW);
      putF(oEmbd, lnfBFn, refInt8W.lnfB);
    };

    auto scalarLog10 = [&](const ScalarWeights& w, const std::vector<uint32_t>& seq) -> double {
      std::vector<uint32_t> full;
      full.push_back(2);  // kStart
      full.insert(full.end(), seq.begin(), seq.end());
      full.push_back(3);  // kEnd
      size_t T = full.size() - 1;
      const int e = static_cast<int>(oEmbd), hs = e / static_cast<int>(oHeads);
      std::vector<float> x(T * e), a(T * e);
      for (size_t t = 0; t < T; t++) {
        for (int c = 0; c < e; c++) x[t * e + c] = w.tok[full[t] * e + c] + w.pos[t * e + c];
      }
      auto ln = [&](const std::vector<float>& inV, const std::vector<float>& lw, const std::vector<float>& lb,
                    std::vector<float>& outV) {
        for (size_t t = 0; t < T; t++) {
          float mean = 0, var = 0;
          for (int i = 0; i < e; i++) mean += inV[t * e + i];
          mean /= e;
          for (int i = 0; i < e; i++) { float d = inV[t * e + i] - mean; var += d * d; }
          float sc = 1.0f / std::sqrt(var / e + 1e-5f);
          for (int i = 0; i < e; i++) outV[t * e + i] = (inV[t * e + i] - mean) * sc * lw[i] + lb[i];
        }
      };
      auto mm = [&](const std::vector<float>& inV, int inD, int outD, const std::vector<float>& mat,
                    const std::vector<float>& b) {
        std::vector<float> y(T * outD);
        for (size_t t = 0; t < T; t++) {
          for (int o = 0; o < outD; o++) {
            float acc = b[o];
            for (int k = 0; k < inD; k++) acc += inV[t * inD + k] * mat[k * outD + o];
            y[t * outD + o] = acc;
          }
        }
        return y;
      };
      for (size_t l = 0; l < oLayers; l++) {
        const auto& lmRef = w.layers[l];
        ln(x, lmRef.ln1w, lmRef.ln1b, a);
        auto qkv = mm(a, e, 3 * e, lmRef.attnW, lmRef.attnB);
        std::vector<float> att(T * e, 0.0f);
        float invSqrt = 1.0f / std::sqrt(static_cast<float>(hs));
        for (size_t t = 0; t < T; t++) {
          for (int h = 0; h < static_cast<int>(oHeads); h++) {
            std::vector<float> sc(t + 1);
            float mx = -1e30f;
            for (size_t s = 0; s <= t; s++) {
              float d = 0;
              for (int i = 0; i < hs; i++) d += qkv[t * 3 * e + h * hs + i] * qkv[s * 3 * e + e + h * hs + i];
              sc[s] = d * invSqrt;
              mx = std::max(mx, sc[s]);
            }
            float sm = 0;
            for (size_t s = 0; s <= t; s++) sm += (sc[s] = std::exp(sc[s] - mx));
            for (size_t s = 0; s <= t; s++) {
              float wt = sc[s] / sm;
              for (int i = 0; i < hs; i++) att[t * e + h * hs + i] += wt * qkv[s * 3 * e + 2 * e + h * hs + i];
            }
          }
        }
        auto prj = mm(att, e, e, lmRef.projW, lmRef.projB);
        for (size_t i = 0; i < x.size(); i++) x[i] += prj[i];
        ln(x, lmRef.ln2w, lmRef.ln2b, a);
        auto hid = mm(a, e, 4 * e, lmRef.fcW, lmRef.fcB);
        for (float& v : hid) v = 0.5f * v * (1.0f + std::tanh(0.7978845608f * (v + 0.044715f * v * v * v)));
        auto fp = mm(hid, 4 * e, e, lmRef.fcProjW, lmRef.fcProjB);
        for (size_t i = 0; i < x.size(); i++) x[i] += fp[i];
      }
      ln(x, w.lnfW, w.lnfB, a);
      double total = 0.0;
      for (size_t t = 0; t < T; t++) {
        std::vector<float> logits(oVocab, 0.0f);
        float mx = -1e30f;
        for (size_t v = 0; v < oVocab; v++) {
          float dot = 0;
          for (int i = 0; i < e; i++) dot += a[t * e + i] * w.tok[v * e + i];
          logits[v] = dot;
          mx = std::max(mx, dot);
        }
        double sm = 0.0;
        for (size_t v = 0; v < oVocab; v++) sm += std::exp(logits[v] - mx);
        total += logits[full[t + 1]] - (mx + std::log(sm));
      }
      return total / std::log(10.0);
    };

    writeFp16Odd();
    writeInt8Odd();
    auto oddFp16 = std::make_shared<SentenceModel>();
    auto oddInt8 = std::make_shared<SentenceModel>();
    assert(oddFp16->load(oddFp16Path) && oddInt8->load(oddInt8Path));
    const std::vector<const char*> batchTexts = {"候今天好日一", "選天好日一二", "字日一二三四", "自二三四五六", "今四五六七八", "天六七八九十"};
    std::vector<std::vector<uint32_t>> batchEnc;
    for (const char* txt : batchTexts) batchEnc.push_back(*oddFp16->encode(ProjectKey::CharModel::CodePoints(txt)));
    SentenceModel::Cache oc1, oc2;
    auto actualFp16 = oddFp16->log10Probabilities(batchEnc, oc1);
    auto actualInt8 = oddInt8->log10Probabilities(batchEnc, oc2);
    for (size_t i = 0; i < batchEnc.size(); i++) {
      double rf = scalarLog10(refFp16W, batchEnc[i]);
      double ri = scalarLog10(refInt8W, batchEnc[i]);
      assert(std::abs(actualFp16[i] - rf) < 1e-4);
      assert(std::abs(actualInt8[i] - ri) < 1e-4);
    }
    std::remove(oddFp16Path.c_str());
    std::remove(oddInt8Path.c_str());
  }

  // Verify Composer feeds >16 char left-context into SentenceModel without error.
  Composer longCtx(lm);
  longCtx.setSentenceModel(wideInt8);
  longCtx.setTextBefore("今天天氣很好今天天氣很好今天天氣很好今天天氣很好");
  TypeKeys(longCtx, "c.4vm03y4");
  assert(longCtx.text() == "候選自");
  std::remove(fp16Path.c_str());
  std::remove(int8Path.c_str());
  std::printf("  [ok] PKSM0002 INT8, Wide-SIMD & Long-Context LearnGuard\n");
}

void TestUserChoicesAndDictationFlywheel(std::shared_ptr<Lexicon> lm) {
  UserChoices choices;
  const int64_t day0 = UserChoices::Today();

  // 1. Single-char anti-pollution: no context & no nextSyllable must NOT store globally.
  choices.observe("", "", "ㄗˋ", "自", "字", day0);
  assert(choices.empty());

  // 2. Single-char WITH 2-char Han context works only in that context.
  choices.observe("候選", "", "ㄗˋ", "自", "字", day0);
  double bSame = choices.boost("候選", "", "ㄗˋ", "自", day0);
  double bOther = choices.boost("其他", "", "ㄗˋ", "自", day0);
  assert(bSame > 0.3 && bOther == 0.0);

  // 3. 14-day half-life decay halves weight after 14 days.
  double bLater = choices.boost("候選", "", "ㄗˋ", "自", day0 + 28);
  assert(bLater > 0.0 && bLater < bSame);

  // 4. Displaced word weight is halved on opposite pick.
  choices.observe("候選", "", "ㄗˋ", "字", "自", day0);
  double bAfterDisplace = choices.boost("候選", "", "ㄗˋ", "自", day0);
  assert(bAfterDisplace < bSame);

  // 5. Auto new-word learning: rejects function words & strong dict shadow; accepts valid 2-4 Han word.
  assert(!choices.learnNewWord("ㄨㄛˇ-ㄉㄜ˙", "我的", false, day0));
  assert(!choices.learnNewWord("ㄎㄜ-ㄋㄢˊ", "柯南", true, day0));
  assert(choices.learnNewWord("ㄎㄜ-ㄋㄢˊ", "柯南", false, day0));
  auto nw = choices.newWordsFor("ㄎㄜ-ㄋㄢˊ", day0);
  assert(nw.size() == 1 && nw[0] == "柯南");

  // 6. Save (atomic 0600) + reload + DictationWords flywheel.
  std::string path = TempPath("UpgradesTest-choices.txt");
  assert(choices.save(path));
#ifndef _WIN32
  using std::filesystem::perms;
  assert(std::filesystem::status(path).permissions() == (perms::owner_read | perms::owner_write));
#endif
  auto reloaded = std::make_shared<UserChoices>();
  assert(reloaded->load(path));
  assert(reloaded->newWordsFor("ㄎㄜ-ㄋㄢˊ", day0).size() == 1);

  Environment env;
  env.userChoices = reloaded;
  auto dictWords = ProjectKey::DictationWords(env);
  assert(std::find(dictWords.begin(), dictWords.end(), "柯南") != dictWords.end());

  // 7. Forget removes all records for (reading, word).
  assert(reloaded->forget("ㄎㄜ-ㄋㄢˊ", "柯南"));
  assert(reloaded->newWordsFor("ㄎㄜ-ㄋㄢˊ", day0).empty());
  std::remove(path.c_str());

  // 8. Composer integration: learned new word surfaces in lookup & forget works.
  auto uc = std::make_shared<UserChoices>();
  uc->learnNewWord("ㄇㄛˊ-ㄌㄚ", "魔拉", false);
  Composer comp(lm);
  comp.setUserChoices(uc);
  TypeKeys(comp, "ai6x8 ");  // ㄇㄛˊ ㄌㄚ
  assert(comp.text() == "魔拉");
  std::printf("  [ok] UserChoices (decay, anti-pollution, new-word, 0600 save, forget, dictation flywheel)\n");
}

void TestMixedWordsAndControllerPrivacy(std::shared_ptr<Lexicon> lm, const std::string& mixedPath) {
  auto mixed = std::make_shared<MixedWords>();
  assert(mixed->load(mixedPath));
  auto cp = mixed->matches("cp", "ㄓˊ");
  assert(!cp.empty() && cp[0] == "CP值");
  auto hold = mixed->matches("HOLD", "ㄓㄨˋ");
  assert(!hold.empty() && hold[0] == "hold住");
  assert(mixed->officialCase("chatgpt") == std::optional<std::string>("ChatGPT"));
  assert(mixed->officialCase("macos") == std::optional<std::string>("macOS"));
  assert(mixed->officialCase("tsmc") == std::optional<std::string>("TSMC"));
  auto net5g = mixed->matches("5g", "ㄨㄤˇ-ㄌㄨˋ");
  assert(std::find(net5g.begin(), net5g.end(), "5G網路") != net5g.end());

  // Controller official-casing on Tab conversion + dynamic setPersonalEnabled privacy gate.
  Environment env;
  env.lm = lm;
  env.userModel = ProjectKey::NewUserModel();
  env.personal = std::make_shared<ProjectKey::PersonalModel>();
  env.userChoices = std::make_shared<UserChoices>();
  env.mixedWords = mixed;
  MemorySettings settings;
  env.settings = &settings;
  env.isEnglish = [](const std::string&) { return false; };  // even when spellchecker doesn't know "macos"
  MockClient client;
  Controller ctrl(env, client, /*personal=*/true);

  for (char c : std::string("macos")) {
    KeyEvent ev;
    ev.characters = std::string(1, c);
    ctrl.handleKey(ev);
  }
  KeyEvent tab;
  tab.key = Key::kTab;
  assert(ctrl.handleKey(tab));
  assert(client.inserted == "macOS");

  // Privacy gate: pausing personal prevents PersonalModel learning on commit.
  ctrl.toggleMode();  // back to Chinese
  ctrl.setPersonalEnabled(false);
  assert(!ctrl.personalEnabled());
  for (char c : std::string("rup wu0 ")) {
    KeyEvent ev;
    ev.key = (c == ' ') ? Key::kSpace : Key::kCharacter;
    ev.characters = std::string(1, c);
    ctrl.handleKey(ev);
  }
  KeyEvent ret;
  ret.key = Key::kReturn;
  ctrl.handleKey(ret);
  assert(env.personal->empty());

  // DiagLog must never leak user text or non-ASCII characters.
  ProjectKey::DiagLog::Shared().clear();
  ProjectKey::DiagLog::Shared().record(ProjectKey::DiagEvent::kPrivacyPause, "com.1password.1password 秘密密碼");
  std::string report = ProjectKey::DiagLog::Shared().formatReport();
  assert(report.find("privacy_pause") != std::string::npos);
  assert(report.find("com.1password.1password") != std::string::npos);
  assert(report.find("秘密") == std::string::npos);
  std::printf("  [ok] MixedWords, Controller Privacy Gate & DiagLog\n");
}

void TestChoosingKeepsDeferredRerank(std::shared_ptr<Lexicon> lm) {
  constexpr int kHanyuPinyinLayout = 5;
  const std::string walked = "候選字", reranked = "候選自";
  std::string modelPath = TempPath("UpgradesTest-choosing-rerank.bin");
  WriteSentenceModelV2(modelPath, {"候", "選", "字", "自"}, "自");
  auto model = std::make_shared<SentenceModel>();
  assert(model->load(modelPath));
  MemorySettings settings;
  settings.set(Setting::kKeyboardLayout, kHanyuPinyinLayout);
  Environment env;
  env.lm = lm;
  env.sentences = model;
  env.settings = &settings;
  env.userModel = ProjectKey::NewUserModel();
  MockClient client;
  Controller controller(env, client);
  controller.setDeferredRerank(true);
  for (char letter : std::string("houxuanzi")) {
    KeyEvent event;
    event.characters = std::string(1, letter);
    controller.handleKey(event);
  }
  auto press = [&](Key key) {
    KeyEvent event;
    event.key = key;
    assert(controller.handleKey(event));
  };
  assert(client.sentence == walked);
  // Moving the cursor closes the open syllable, so Down walks the sentence again.
  press(Key::kLeft);
  press(Key::kEnd);
  controller.refine();
  assert(client.sentence == reranked);
  press(Key::kDown);
  assert(client.sentence == reranked);
  std::remove(modelPath.c_str());
  std::printf("  [ok] Choosing keeps the deferred rerank\n");
}

void TestTypingRowClickTakesShownWord(std::shared_ptr<Lexicon> lm) {
  const std::string walked = "候選字", shownWord = walked;
  std::string modelPath = TempPath("UpgradesTest-click-rerank.bin");
  WriteSentenceModelV2(modelPath, {"候", "選", "字", "自"}, "自");
  auto model = std::make_shared<SentenceModel>();
  assert(model->load(modelPath));
  MemorySettings settings;
  settings.set(Setting::kTypingCandidates, 1);
  Environment env;
  env.lm = lm;
  env.sentences = model;
  env.settings = &settings;
  env.userModel = ProjectKey::NewUserModel();
  MockClient client;
  Controller controller(env, client);
  controller.setDeferredRerank(true);
  for (char key : std::string("c.4vm03y4")) {
    KeyEvent event;
    event.characters = std::string(1, key);
    controller.handleKey(event);
  }
  // A click can arrive before the front end asks for the refinement, on the row drawn without it.
  assert(client.sentence == walked);
  assert(!client.panel.rows.empty() && !client.panel.rows[0].empty() && client.panel.rows[0][0] == shownWord);
  controller.clickCandidate(0, 0);
  // A shorter word would look the same until the rest of the sentence is reranked.
  controller.refine();
  assert(client.sentence == walked);
  std::remove(modelPath.c_str());
  std::printf("  [ok] A click on the typing row takes the word shown\n");
}

void TestContextAwareKeyOdds(std::shared_ptr<Lexicon> lm) {
  std::string charsPath = TempPath("UpgradesTest-keyodds-chars.bin");
  auto code = [](const char* utf8) { return static_cast<uint64_t>(ProjectKey::CharModel::CodePoints(utf8)[0]); };
  ProjectKey::CharModel::Tables tables;
  for (const char* ch : {"今", "天", "年"}) tables.unigrams.push_back({code(ch), 0.01f});
  std::sort(tables.unigrams.begin(), tables.unigrams.end(),
            [](const auto& a, const auto& b) { return a.key < b.key; });
  tables.bigramContexts = {{code("今"), 0.1f}};
  tables.bigrams = {{code("今") << ProjectKey::CharModel::kBits | code("天"), 0.9f}};
  assert(ProjectKey::CharModel::save(charsPath, tables));
  ProjectKey::CharModel chars;
  assert(chars.load(charsPath));

  KeyOdds odds(*lm);
  auto base = odds.after("");
  auto afterJin = odds.after("", "今", &chars);
  // With CharModel strongly predicting 天 (ㄊㄧㄢ) after 今, ㄊ must jump dramatically.
  assert(afterJin["ㄊ"] > base["ㄊ"] * 2.0);
  std::remove(charsPath.c_str());
  std::printf("  [ok] Context-Aware iOS KeyOdds (ㄊ base=%.4f -> after 今=%.4f)\n", base["ㄊ"], afterJin["ㄊ"]);
}

void TestPkbmBidirectional(std::shared_ptr<Lexicon> lm, const std::string& dataPath) {
  auto writePkbm = [](const std::string& path, const std::vector<std::string>& characters, uint32_t embd,
                      uint32_t layers, uint32_t heads, const char* favored, float favoredBias,
                      bool nonZeroWeights = false) {
    const uint32_t context = 32;
    const uint32_t vocab = 5 + static_cast<uint32_t>(characters.size());
    std::ofstream out(path, std::ios::binary);
    out.write("PKBM0001", 8);
    for (uint32_t v : {vocab, layers, heads, embd, context, SentenceModel::kFlagBidirectional}) {
      out.write(reinterpret_cast<const char*>(&v), 4);
    }
    std::vector<uint32_t> codePoints(5, 0);
    for (const std::string& c : characters) codePoints.push_back(ProjectKey::CharModel::CodePoints(c)[0]);
    out.write(reinterpret_cast<const char*>(codePoints.data()), static_cast<std::streamsize>(codePoints.size() * 4));

    auto writeFloats = [&](size_t count, float val) {
      std::vector<float> buf(count, val);
      out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * sizeof(float)));
    };
    auto writeInt8Matrix = [&](size_t rows, size_t cols, int8_t fill) {
      std::vector<float> scales(rows, fill ? 0.01f : 1.0f);
      std::vector<int8_t> data(rows * cols, fill);
      if (fill) {
        for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<int8_t>(((i * 7 + 3) % 11) - 5);
      }
      out.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * sizeof(float)));
      out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    };

    writeInt8Matrix(vocab, embd, nonZeroWeights ? 1 : 0);       // tokenEmbedding
    writeFloats(static_cast<size_t>(context) * embd, 0.0f);     // positionEmbedding
    writeFloats(embd, 1.0f);                                    // embLnW
    writeFloats(embd, 0.0f);                                    // embLnB
    for (uint32_t l = 0; l < layers; ++l) {
      writeInt8Matrix(embd, 3 * embd, nonZeroWeights ? 1 : 0);  // attnW
      writeFloats(3 * embd, 0.0f);                              // attnB
      writeInt8Matrix(embd, embd, nonZeroWeights ? 1 : 0);      // projW
      writeFloats(embd, 0.0f);                                  // projB
      writeFloats(embd, 1.0f);                                  // ln1w
      writeFloats(embd, 0.0f);                                  // ln1b
      writeInt8Matrix(embd, 4 * embd, nonZeroWeights ? 1 : 0);  // fcW
      writeFloats(4 * embd, 0.0f);                              // fcB
      writeInt8Matrix(4 * embd, embd, nonZeroWeights ? 1 : 0);  // fcProjW
      writeFloats(embd, 0.0f);                                  // fcProjB
      writeFloats(embd, 1.0f);                                  // ln2w
      writeFloats(embd, 0.0f);                                  // ln2b
    }
    writeInt8Matrix(embd, embd, nonZeroWeights ? 1 : 0);        // headW
    writeFloats(embd, 0.0f);                                    // headB
    writeFloats(embd, 1.0f);                                    // headLnW
    writeFloats(embd, 0.0f);                                    // headLnB
    std::vector<float> outB(vocab, 0.0f);
    for (size_t v = 5; v < vocab; ++v) {
      if (favored && characters[v - 5] == favored) outB[v] = favoredBias;
    }
    out.write(reinterpret_cast<const char*>(outB.data()), static_cast<std::streamsize>(outB.size() * sizeof(float)));
  };

  // 1. Exact log10 softmax math + malformed file rejection + wide SIMD path (embd=32, 2 layers, 4 heads).
  std::string bidirPath = TempPath("UpgradesTest-bidir.bin");
  std::string wideBidirPath = TempPath("UpgradesTest-bidir-wide.bin");
  std::string truncatedPath = TempPath("UpgradesTest-bidir-trunc.bin");
  writePkbm(bidirPath, {"我", "自", "字", "選", "候"}, /*embd=*/2, /*layers=*/1, /*heads=*/1, "自", 6.0f);
  writePkbm(wideBidirPath, {"我", "自", "字", "選", "候"}, /*embd=*/32, /*layers=*/2, /*heads=*/4, "自", 6.0f, true);
  {
    std::ofstream trunc(truncatedPath, std::ios::binary);
    trunc.write("PKBM0001", 8);
    uint32_t bad[6] = {10, 2, 2, 16, 32, SentenceModel::kFlagBidirectional};
    trunc.write(reinterpret_cast<const char*>(bad), sizeof(bad));
  }

  SentenceModel badModel;
  assert(!badModel.load(truncatedPath));
  assert(!badModel.isLoaded() && !badModel.isBidirectional());

  auto bidir = std::make_shared<SentenceModel>();
  assert(bidir->load(bidirPath));
  assert(bidir->isLoaded() && bidir->isBidirectional());
  assert(bidir->formatVersion() == 3 && bidir->flags() == SentenceModel::kFlagBidirectional);

  // Causal APIs on a bidirectional model must safely return zeros / NaN without crashing.
  SentenceModel::Cache dummyCache;
  auto tidZi = *bidir->tokenId(ProjectKey::CharModel::CodePoints("自")[0]);
  auto tidWord = *bidir->tokenId(ProjectKey::CharModel::CodePoints("字")[0]);
  auto tidHou = *bidir->tokenId(ProjectKey::CharModel::CodePoints("候")[0]);
  auto tidXuan = *bidir->tokenId(ProjectKey::CharModel::CodePoints("選")[0]);
  assert(bidir->log10Probabilities({{tidHou, tidXuan, tidZi}}, dummyCache)[0] == 0.0);
  assert(std::isnan(bidir->log10Next({tidHou, tidXuan, tidZi}, 1, tidZi, dummyCache)));

  std::vector<uint32_t> maskedSeq = {SentenceModel::kStartToken, tidHou, tidXuan, SentenceModel::kMaskToken,
                                     SentenceModel::kEndToken};
  std::vector<uint32_t> allVocab;
  for (uint32_t v = 0; v < 10; ++v) allVocab.push_back(v);
  auto exactScores = bidir->scoreMaskedQueries({maskedSeq}, {3}, {allVocab});
  double probSum = 0.0;
  for (double s : exactScores[0]) probSum += std::pow(10.0, s);
  assert(std::abs(probSum - 1.0) < 1e-4);
  const double expectedDiff = 6.0 / std::log(10.0);
  assert(std::abs((exactScores[0][tidZi] - exactScores[0][tidWord]) - expectedDiff) < 1e-4);

  // Wide SIMD model (embd=32, 2 layers, 4 heads): normalized probabilities + CancelToken cancellation.
  auto wideBidir = std::make_shared<SentenceModel>();
  assert(wideBidir->load(wideBidirPath));
  auto wideScores = wideBidir->scoreMaskedQueries({maskedSeq}, {3}, {allVocab});
  double wideSum = 0.0;
  for (double s : wideScores[0]) wideSum += std::pow(10.0, s);
  assert(std::abs(wideSum - 1.0) < 1e-4);
  assert(wideScores[0][tidZi] > wideScores[0][tidWord] + 2.0);

  std::atomic<uint64_t> activeGen{2};
  ProjectKey::CancelToken staleCancel{&activeGen, 1};
  bool cancelled = false;
  try {
    (void)wideBidir->scoreMaskedQueries({maskedSeq}, {3}, {{tidZi, tidWord}}, &staleCancel);
  } catch (const ProjectKey::Cancelled&) {
    cancelled = true;
  }
  assert(cancelled);

  // 2. End-to-end Composer integration (sync + deferred refine + distinct vocab with textBefore + Learn Guard).
  std::string uniformPath = TempPath("UpgradesTest-uniform-v2.bin");
  std::string bgPath = TempPath("UpgradesTest-bidir-bg.bin");
  WriteSentenceModelV2(uniformPath, {"候", "選", "字", "自"}, nullptr, /*flags=*/1);
  assert(ProjectKey::Bigram::save(bgPath, {"候選", "字", "自"}, {{uint64_t{0} /* 候選 after 候選 */, -1.0f}}));
  auto uniformCausal = std::make_shared<SentenceModel>();
  auto bg = std::make_shared<ProjectKey::Bigram>();
  assert(uniformCausal->load(uniformPath) && !uniformCausal->isBidirectional());
  assert(bg->load(bgPath));

  Composer c(lm, bg);
  c.setSentenceModel(uniformCausal);
  c.setTextBefore("我");  // present in bidir vocab, absent from uniformCausal vocab -> tests independent vocab encoding
  TypeKeys(c, "c.4vm03y4");  // 候選字 without bidir
  assert(c.text() == "候選字");

  // Passing a causal model as bidirectional (or vice versa) must be safely ignored.
  c.setBidirectionalModel(uniformCausal);
  assert(c.text() == "候選字");

  // Enabling the wide PKBM0001 model flips 候選字 -> 候選自, and disabling flips back.
  c.setBidirectionalModel(wideBidir);
  assert(c.text() == "候選自");
  assert(c.choose(c.segments().back(), "字", /*fromEnd=*/true));
  assert(c.text() == "候選字");  // Learn Guard still holds with bidirectional rescoring enabled.

  // Deferred rerank (refine) must produce the exact same result as sync.
  Composer deferred(lm, bg);
  deferred.setSentenceModel(uniformCausal);
  deferred.setBidirectionalModel(wideBidir);
  deferred.setDeferredRerank(true);
  deferred.setTextBefore("我");
  TypeKeys(deferred, "c.4vm03y4");
  assert(deferred.text() == "候選字");
  assert(deferred.refine());
  assert(deferred.text() == "候選自");

  // 3. UseNewestModels auto-loads optional bidir.bin and ReleaseModelPages releases it cleanly.
  std::filesystem::path modelRoot = std::filesystem::temp_directory_path() / "UpgradesTest-bidir-models";
  std::error_code ec;
  std::filesystem::remove_all(modelRoot, ec);
  std::filesystem::create_directories(modelRoot, ec);
  std::filesystem::copy_file(dataPath, modelRoot / "data.txt", std::filesystem::copy_options::overwrite_existing);
  std::filesystem::copy_file(uniformPath, modelRoot / "sentence.bin", std::filesystem::copy_options::overwrite_existing);
  Environment env;
  assert(ProjectKey::UseNewestModels(env, modelRoot.string(), ""));
  assert(env.sentences && !env.bidirectional);
  std::filesystem::copy_file(wideBidirPath, modelRoot / "bidir.bin", std::filesystem::copy_options::overwrite_existing);
  assert(ProjectKey::UseNewestModels(env, modelRoot.string(), ""));
  assert(env.sentences && env.bidirectional && env.bidirectional->isBidirectional());
  // A download whose files are of the other direction leaves both roles to the bundled models.
  std::filesystem::path download = modelRoot / "downloaded" / "2026-02-01";
  std::filesystem::create_directories(download, ec);
  std::filesystem::copy_file(dataPath, download / "data.txt", std::filesystem::copy_options::overwrite_existing);
  std::filesystem::copy_file(wideBidirPath, download / "sentence.bin", std::filesystem::copy_options::overwrite_existing);
  std::filesystem::copy_file(uniformPath, download / "bidir.bin", std::filesystem::copy_options::overwrite_existing);
  std::ofstream(download / "models-version.txt") << "2026-02-01\n";
  assert(ProjectKey::UseNewestModels(env, modelRoot.string(), (modelRoot / "downloaded").string()));
  assert(env.sentences && !env.sentences->isBidirectional());
  assert(env.bidirectional && env.bidirectional->isBidirectional());
  ProjectKey::ReleaseModelPages(env);
  env = {};

  // 4. PKBM0002 Group-32 symmetric INT4 (18 bytes per 32 cols) numerical parity against PKBM0001 + Composer.
  std::string q4Path = TempPath("UpgradesTest-bidir-q4.bin");
  std::string refInt8Path = TempPath("UpgradesTest-bidir-q4ref.bin");
  {
    const uint32_t embd = 32, layers = 2, heads = 4, context = 32;
    const std::vector<std::string> chars = {"我", "自", "字", "選", "候"};
    const uint32_t vocab = 5 + static_cast<uint32_t>(chars.size());
    std::vector<uint32_t> codePoints(5, 0);
    for (const std::string& ch : chars) codePoints.push_back(ProjectKey::CharModel::CodePoints(ch)[0]);

    std::ofstream outQ4(q4Path, std::ios::binary);
    std::ofstream outI8(refInt8Path, std::ios::binary);
    outQ4.write("PKBM0002", 8);
    outI8.write("PKBM0001", 8);
    for (uint32_t v : {vocab, layers, heads, embd, context, SentenceModel::kFlagBidirectional}) {
      outQ4.write(reinterpret_cast<const char*>(&v), 4);
      outI8.write(reinterpret_cast<const char*>(&v), 4);
    }
    outQ4.write(reinterpret_cast<const char*>(codePoints.data()), static_cast<std::streamsize>(codePoints.size() * 4));
    outI8.write(reinterpret_cast<const char*>(codePoints.data()), static_cast<std::streamsize>(codePoints.size() * 4));

    auto writeBothF32 = [&](const std::vector<float>& buf) {
      outQ4.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * sizeof(float)));
      outI8.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * sizeof(float)));
    };
    auto writeBothTok = [&]() {
      std::vector<float> scales(vocab, 0.02f);
      std::vector<int8_t> data(vocab * embd);
      for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<int8_t>(((i * 5 + 1) % 13) - 6);
      outQ4.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * sizeof(float)));
      outQ4.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
      outI8.write(reinterpret_cast<const char*>(scales.data()), static_cast<std::streamsize>(scales.size() * sizeof(float)));
      outI8.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    };
    // Exact FP16 scale 0.0625 (2^-4 -> 0x2C00) so PKBM0002 Q4 and PKBM0001 INT8 represent identical weights!
    auto writeExactQ4AndI8 = [&](size_t rows, size_t cols) {
      const uint16_t scaleHalf = 0x2C00;  // 0.0625 exact in FP16
      const float scaleF32 = 0.0625f;
      const size_t groups = cols / 32;
      std::vector<uint8_t> q4Buf(rows * groups * 18, 0);
      std::vector<float> i8Scales(rows, scaleF32);
      std::vector<int8_t> i8Data(rows * cols, 0);
      for (size_t r = 0; r < rows; ++r) {
        for (size_t g = 0; g < groups; ++g) {
          uint8_t* blk = q4Buf.data() + (r * groups + g) * 18;
          blk[0] = static_cast<uint8_t>(scaleHalf & 0xFF);
          blk[1] = static_cast<uint8_t>(scaleHalf >> 8);
          for (size_t i = 0; i < 16; ++i) {
            int qLo = static_cast<int>(((r * 13 + g * 7 + i * 3) % 15) - 7);
            int qHi = static_cast<int>(((r * 11 + g * 5 + i * 7 + 2) % 15) - 7);
            blk[2 + i] = static_cast<uint8_t>((qLo + 8) | ((qHi + 8) << 4));
            i8Data[r * cols + g * 32 + i] = static_cast<int8_t>(qLo);
            i8Data[r * cols + g * 32 + 16 + i] = static_cast<int8_t>(qHi);
          }
        }
      }
      outQ4.write(reinterpret_cast<const char*>(q4Buf.data()), static_cast<std::streamsize>(q4Buf.size()));
      outI8.write(reinterpret_cast<const char*>(i8Scales.data()), static_cast<std::streamsize>(i8Scales.size() * sizeof(float)));
      outI8.write(reinterpret_cast<const char*>(i8Data.data()), static_cast<std::streamsize>(i8Data.size()));
    };

    writeBothTok();
    writeBothF32(std::vector<float>(context * embd, 0.0f));
    writeBothF32(std::vector<float>(embd, 1.0f));
    writeBothF32(std::vector<float>(embd, 0.0f));
    for (uint32_t l = 0; l < layers; ++l) {
      writeExactQ4AndI8(embd, 3 * embd);
      writeBothF32(std::vector<float>(3 * embd, 0.0f));
      writeExactQ4AndI8(embd, embd);
      writeBothF32(std::vector<float>(embd, 0.0f));
      writeBothF32(std::vector<float>(embd, 1.0f));
      writeBothF32(std::vector<float>(embd, 0.0f));
      writeExactQ4AndI8(embd, 4 * embd);
      writeBothF32(std::vector<float>(4 * embd, 0.0f));
      writeExactQ4AndI8(4 * embd, embd);
      writeBothF32(std::vector<float>(embd, 0.0f));
      writeBothF32(std::vector<float>(embd, 1.0f));
      writeBothF32(std::vector<float>(embd, 0.0f));
    }
    writeExactQ4AndI8(embd, embd);
    writeBothF32(std::vector<float>(embd, 0.0f));
    writeBothF32(std::vector<float>(embd, 1.0f));
    writeBothF32(std::vector<float>(embd, 0.0f));
    std::vector<float> outB(vocab, 0.0f);
    outB[6] = 6.0f;  // "自"
    writeBothF32(outB);
  }
  auto q4Model = std::make_shared<SentenceModel>();
  auto q4Ref = std::make_shared<SentenceModel>();
  assert(q4Model->load(q4Path) && q4Model->isBidirectional() && q4Model->formatVersion() == 4);
  assert(q4Ref->load(refInt8Path) && q4Ref->isBidirectional() && q4Ref->formatVersion() == 3);
  auto q4Scores = q4Model->scoreMaskedQueries({maskedSeq}, {3}, {allVocab});
  auto refScores = q4Ref->scoreMaskedQueries({maskedSeq}, {3}, {allVocab});
  for (size_t v = 0; v < allVocab.size(); ++v) {
    assert(std::abs(q4Scores[0][v] - refScores[0][v]) < 1e-4);
  }
  Composer q4Comp(lm, bg);
  q4Comp.setSentenceModel(uniformCausal);
  q4Comp.setBidirectionalModel(q4Model);
  TypeKeys(q4Comp, "c.4vm03y4");
  assert(q4Comp.text() == "候選自");

  // Minimum-length-3 guard: standalone 2-char input without left context skips bidirectional
  // rescoring, whereas adding 1 char of left context brings targetLen + leftPrefix >= 3 and enables it.
  {
    Composer noCtx2(lm, bg);
    noCtx2.setSentenceModel(uniformCausal);
    noCtx2.setBidirectionalModel(q4Model);
    TypeKeys(noCtx2, "vm03y4");  // 選字 (2 chars, no textBefore)
    assert(noCtx2.text() == "選字");

    Composer withCtx2(lm, bg);
    withCtx2.setSentenceModel(uniformCausal);
    withCtx2.setBidirectionalModel(q4Model);
    withCtx2.setTextBefore("候");  // 1-char left context + 2-char target = 3 chars
    TypeKeys(withCtx2, "vm03y4");
    assert(withCtx2.text() == "選自");
  }

  // The pronoun guard holds when the walk's 他 is too far behind for the bidirectional model to compare: that model's
  // preference for 她 over 它 is no evidence against 他. Close enough to be compared, 她 wins.
  {
    const std::vector<std::string> chars = {"他", "她", "它", "候", "選", "字"};
    std::string guardBidirPath = TempPath("UpgradesTest-guard-bidir.bin");
    std::string guardPath = TempPath("UpgradesTest-guard-causal.bin");
    std::string charsPath = TempPath("UpgradesTest-guard-chars.bin");
    writePkbm(guardBidirPath, chars, /*embd=*/2, /*layers=*/1, /*heads=*/1, "她", 6.0f);
    auto guardBidir = std::make_shared<SentenceModel>();
    assert(guardBidir->load(guardBidirPath));
    ProjectKey::CharModel::Tables tables;
    for (const std::string& ch : chars) tables.unigrams.push_back({ProjectKey::CharModel::CodePoints(ch)[0], 0.01f});
    std::sort(tables.unigrams.begin(), tables.unigrams.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    assert(ProjectKey::CharModel::save(charsPath, tables));
    auto charModel = std::make_shared<ProjectKey::CharModel>();
    assert(charModel->load(charsPath));
    // What ㄊㄚ ㄏㄡˋ ㄒㄩㄢˇ ㄗˋ gives when the causal model holds 他 this far below 她 and 它.
    auto typed = [&](float below, bool rescored) {
      WriteSentenceModelV2(guardPath, chars, "他", /*flags=*/1, -below);
      auto causal = std::make_shared<SentenceModel>();
      assert(causal->load(guardPath));
      Composer guarded(lm, bg, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, charModel);
      guarded.setSentenceModel(causal);
      if (rescored) guarded.setBidirectionalModel(guardBidir);
      TypeKeys(guarded, "w8 c.4vm03y4");
      return guarded.text();
    };
    const float compared = 2.0f, tooFarToCompare = 3.5f;
    assert(typed(compared, false) == "他候選字" && typed(tooFarToCompare, false) == "他候選字");
    assert(typed(compared, true) == "她候選字");
    assert(typed(tooFarToCompare, true) == "他候選字");
    std::remove(guardBidirPath.c_str());
    std::remove(guardPath.c_str());
    std::remove(charsPath.c_str());
  }

  // Local-span bidirectional composition: two disjoint ambiguities separated by >= 2 identical chars
  // (pos 0: 他->她 and pos 3: 字->自 in 他候選字) are scored in one batch and spliced together into 她候選自.
  {
    const std::vector<std::string> mChars = {"他", "她", "候", "選", "字", "自"};
    std::string multiBidirPath = TempPath("UpgradesTest-multi-span-bidir.bin");
    std::string multiCausalPath = TempPath("UpgradesTest-multi-span-causal.bin");
    WriteSentenceModelV2(multiCausalPath, mChars, "他", /*flags=*/1, 0.0f);
    // Write a tiny PKBM0001 that strongly prefers both 她 and 自 at their respective masked positions.
    {
      const uint32_t vocab = 5 + static_cast<uint32_t>(mChars.size());
      const uint32_t layers = 1, heads = 1, embd = 2, context = 16, flags = 4;
      std::ofstream out(multiBidirPath, std::ios::binary);
      out.write("PKBM0001", 8);
      uint32_t hdr[6] = {vocab, layers, heads, embd, context, flags};
      out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
      std::vector<uint32_t> cp(vocab, 0);
      for (size_t i = 0; i < mChars.size(); ++i) cp[5 + i] = ProjectKey::CharModel::CodePoints(mChars[i])[0];
      out.write(reinterpret_cast<const char*>(cp.data()), static_cast<std::streamsize>(cp.size() * sizeof(uint32_t)));
      auto writeF32 = [&](const std::vector<float>& v) {
        out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
      };
      auto writeZeroI8 = [&](size_t rows, size_t cols) {
        writeF32(std::vector<float>(rows, 1.0f));
        std::vector<int8_t> z(rows * cols, 0);
        out.write(reinterpret_cast<const char*>(z.data()), static_cast<std::streamsize>(z.size()));
      };
      writeZeroI8(vocab, embd);
      writeF32(std::vector<float>(context * embd, 0.0f));
      writeF32(std::vector<float>(embd, 1.0f));
      writeF32(std::vector<float>(embd, 0.0f));
      writeZeroI8(embd, 3 * embd); writeF32(std::vector<float>(3 * embd, 0.0f));
      writeZeroI8(embd, embd);     writeF32(std::vector<float>(embd, 0.0f));
      writeF32(std::vector<float>(embd, 1.0f)); writeF32(std::vector<float>(embd, 0.0f));
      writeZeroI8(embd, 4 * embd); writeF32(std::vector<float>(4 * embd, 0.0f));
      writeZeroI8(4 * embd, embd); writeF32(std::vector<float>(embd, 0.0f));
      writeF32(std::vector<float>(embd, 1.0f)); writeF32(std::vector<float>(embd, 0.0f));
      writeZeroI8(embd, embd);     writeF32(std::vector<float>(embd, 0.0f));
      writeF32(std::vector<float>(embd, 1.0f)); writeF32(std::vector<float>(embd, 0.0f));
      std::vector<float> outB(vocab, 0.0f);
      outB[5 + 1] = 6.0f;  // "她"
      outB[5 + 5] = 6.0f;  // "自"
      writeF32(outB);
    }
    auto multiCausal = std::make_shared<SentenceModel>();
    auto multiBidir = std::make_shared<SentenceModel>();
    assert(multiCausal->load(multiCausalPath) && multiBidir->load(multiBidirPath));
    Composer noBidir(lm, bg);
    noBidir.setSentenceModel(multiCausal);
    TypeKeys(noBidir, "w8 c.4vm03y4");
    assert(noBidir.text() == "他候選字");

    Composer withMulti(lm, bg);
    withMulti.setSentenceModel(multiCausal);
    withMulti.setBidirectionalModel(multiBidir);
    TypeKeys(withMulti, "w8 c.4vm03y4");
    assert(withMulti.text() == "她候選自");

    multiCausal.reset();
    multiBidir.reset();
    std::remove(multiBidirPath.c_str());
    std::remove(multiCausalPath.c_str());
  }

  q4Model.reset();
  q4Ref.reset();
  std::remove(q4Path.c_str());
  std::remove(refInt8Path.c_str());

  bidir.reset();
  wideBidir.reset();
  uniformCausal.reset();
  bg.reset();
  std::filesystem::remove_all(modelRoot, ec);
  std::remove(bidirPath.c_str());
  std::remove(wideBidirPath.c_str());
  std::remove(truncatedPath.c_str());
  std::remove(uniformPath.c_str());
  std::remove(bgPath.c_str());
  // Verify PKSM0003 (Group-32 INT4 causal sentence model) matches PKSM0002 (INT8) on exact Q4-representable weights.
  {
    const std::string q4CausalPath = TempPath("UpgradesTest-pksm0003.bin");
    const std::string i8CausalPath = TempPath("UpgradesTest-pksm0002-ref.bin");
    const std::vector<std::string> qChars = {"候", "選", "字", "自", "測", "試"};
    const uint32_t vocab = 5 + static_cast<uint32_t>(qChars.size());
    const uint32_t layers = 2, heads = 2, embd = 64, context = 16, flags = 1;
    std::ofstream outQ4(q4CausalPath, std::ios::binary);
    std::ofstream outI8(i8CausalPath, std::ios::binary);
    outQ4.write("PKSM0003", 8);
    outI8.write("PKSM0002", 8);
    uint32_t hdr[6] = {vocab, layers, heads, embd, context, flags};
    outQ4.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    outI8.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    std::vector<uint32_t> cp(vocab, 0);
    for (size_t i = 0; i < qChars.size(); ++i) cp[5 + i] = ProjectKey::CharModel::CodePoints(qChars[i])[0];
    outQ4.write(reinterpret_cast<const char*>(cp.data()), static_cast<std::streamsize>(cp.size() * sizeof(uint32_t)));
    outI8.write(reinterpret_cast<const char*>(cp.data()), static_cast<std::streamsize>(cp.size() * sizeof(uint32_t)));
    auto writeBothF32 = [&](const std::vector<float>& v) {
      outQ4.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
      outI8.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
    };
    auto writeExactQ4AndI8 = [&](size_t rows, size_t cols) {
      const uint16_t scaleHalf = 0x2C00;  // 0.0625f exact in FP16
      const float scaleF32 = 0.0625f;
      const size_t groups = cols / 32;
      std::vector<uint8_t> q4Buf(rows * groups * 18, 0);
      std::vector<float> i8Scales(rows, scaleF32);
      std::vector<int8_t> i8Data(rows * cols, 0);
      for (size_t r = 0; r < rows; ++r) {
        for (size_t g = 0; g < groups; ++g) {
          uint8_t* blk = q4Buf.data() + (r * groups + g) * 18;
          blk[0] = static_cast<uint8_t>(scaleHalf & 0xFF);
          blk[1] = static_cast<uint8_t>(scaleHalf >> 8);
          for (size_t i = 0; i < 16; ++i) {
            int qLo = static_cast<int>(((r * 13 + g * 7 + i * 3) % 15) - 7);
            int qHi = static_cast<int>(((r * 11 + g * 5 + i * 7 + 2) % 15) - 7);
            blk[2 + i] = static_cast<uint8_t>((qLo + 8) | ((qHi + 8) << 4));
            i8Data[r * cols + g * 32 + i] = static_cast<int8_t>(qLo);
            i8Data[r * cols + g * 32 + 16 + i] = static_cast<int8_t>(qHi);
          }
        }
      }
      outQ4.write(reinterpret_cast<const char*>(q4Buf.data()), static_cast<std::streamsize>(q4Buf.size()));
      outI8.write(reinterpret_cast<const char*>(i8Scales.data()), static_cast<std::streamsize>(i8Scales.size() * sizeof(float)));
      outI8.write(reinterpret_cast<const char*>(i8Data.data()), static_cast<std::streamsize>(i8Data.size()));
    };
    // Token embedding (INT8 in both)
    {
      std::vector<float> sc(vocab, 0.01f);
      std::vector<int8_t> q(vocab * embd, 0);
      for (size_t v = 0; v < vocab; ++v)
        for (size_t d = 0; d < embd; ++d) q[v * embd + d] = static_cast<int8_t>(((v * 19 + d * 7) % 101) - 50);
      writeBothF32(sc);
      outQ4.write(reinterpret_cast<const char*>(q.data()), static_cast<std::streamsize>(q.size()));
      outI8.write(reinterpret_cast<const char*>(q.data()), static_cast<std::streamsize>(q.size()));
    }
    writeBothF32(std::vector<float>(context * embd, 0.02f));
    for (uint32_t l = 0; l < layers; ++l) {
      writeBothF32(std::vector<float>(embd, 1.0f));
      writeBothF32(std::vector<float>(embd, 0.0f));
      writeExactQ4AndI8(embd, 3 * embd);
      writeBothF32(std::vector<float>(3 * embd, 0.01f));
      writeExactQ4AndI8(embd, embd);
      writeBothF32(std::vector<float>(embd, -0.01f));
      writeBothF32(std::vector<float>(embd, 1.0f));
      writeBothF32(std::vector<float>(embd, 0.0f));
      writeExactQ4AndI8(embd, 4 * embd);
      writeBothF32(std::vector<float>(4 * embd, 0.01f));
      writeExactQ4AndI8(4 * embd, embd);
      writeBothF32(std::vector<float>(embd, -0.01f));
    }
    writeBothF32(std::vector<float>(embd, 1.0f));
    writeBothF32(std::vector<float>(embd, 0.0f));
    outQ4.close();
    outI8.close();

    auto q4Causal = std::make_shared<SentenceModel>();
    auto i8Causal = std::make_shared<SentenceModel>();
    assert(q4Causal->load(q4CausalPath) && !q4Causal->isBidirectional() && q4Causal->formatVersion() == 5);
    assert(i8Causal->load(i8CausalPath) && !i8Causal->isBidirectional() && i8Causal->formatVersion() == 2);
    SentenceModel::Cache cQ4, cI8;
    std::vector<std::vector<uint32_t>> seqs = {{5, 6, 7}, {5, 6, 8}, {9, 10, 5, 6, 7}};
    auto sQ4 = q4Causal->log10Probabilities(seqs, cQ4);
    auto sI8 = i8Causal->log10Probabilities(seqs, cI8);
    assert(sQ4.size() == seqs.size() && sI8.size() == seqs.size());
    for (size_t i = 0; i < seqs.size(); ++i) {
      assert(std::isfinite(sQ4[i]) && std::abs(sQ4[i] - sI8[i]) < 1e-4);
    }
    q4Causal.reset();
    i8Causal.reset();
    std::remove(q4CausalPath.c_str());
    std::remove(i8CausalPath.c_str());
  }

  // 5. UnreadToken maps sentence-ending punctuation and trailing clause punctuation to [SEP] (kEndToken)
  //    matching prepare.py's BREAK boundary, while leaving mid-sentence soft punctuation & Latin letters as [UNK].
  {
    const std::u32string q = U"可以嗎？";
    assert(ProjectKey::UnreadToken(q, 3) == SentenceModel::kEndToken);
    const std::u32string midQ = U"可以嗎？好的。";
    assert(ProjectKey::UnreadToken(midQ, 3) == SentenceModel::kEndToken);
    assert(ProjectKey::UnreadToken(midQ, 6) == SentenceModel::kEndToken);
    const std::u32string trailComma = U"可以嗎，";
    assert(ProjectKey::UnreadToken(trailComma, 3) == SentenceModel::kEndToken);
    const std::u32string midComma = U"可以嗎，好";
    assert(ProjectKey::UnreadToken(midComma, 3) == SentenceModel::kUnknownToken);
    const std::u32string latin = U"A好";
    assert(ProjectKey::UnreadToken(latin, 0) == SentenceModel::kUnknownToken);
    const std::u32string num = U"6個";
    assert(ProjectKey::UnreadToken(num, 0) == SentenceModel::kStartToken);
  }

  // 6. Bidirectional reranker runner-up invariants:
  //    (a) A runner-up created by joinDifferences() and then promoted via functionBest (在->再) must clear runnerUp_
  //        and stay best_ under a neutral bidirectional model (joint path: edits at pos 1 and 2 form one cluster).
  //    (b) Three retained runner-ups slightly above best_ + walkScored_ restoration must not evict best_ in the
  //        kBidirectionalTopK (=4) trim (joint path: edits at pos 1 and 2 form one cluster).
  {
    const std::string rCausalPath = TempPath("UpgradesTest-runnerup-causal.bin");
    const std::string rBidirPath = TempPath("UpgradesTest-runnerup-bidir.bin");
    const std::string rBgPath = TempPath("UpgradesTest-runnerup-bg.bin");
    const std::vector<std::string> rChars = {"在", "再", "自", "字", "候", "選", "是", "勢", "適", "看", "事"};
    const uint32_t vocab = 5 + static_cast<uint32_t>(rChars.size());
    const uint32_t layers = 1, heads = 1, embd = 4, context = 16;
    auto writeZeroI8 = [](std::ofstream& out, size_t rows, size_t cols) {
      std::vector<float> s(rows, 1.0f);
      std::vector<int8_t> z(rows * cols, 0);
      out.write(reinterpret_cast<const char*>(s.data()), static_cast<std::streamsize>(s.size() * sizeof(float)));
      out.write(reinterpret_cast<const char*>(z.data()), static_cast<std::streamsize>(z.size()));
    };
    auto writeF32 = [](std::ofstream& out, const std::vector<float>& v) {
      out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
    };
    // Bigram words (UTF-8 sorted: 候選 < 再 < 在 < 字 < 自) and pairs (key sorted):
    // 自/字->在 (-0.01) + 在->候選 (-2.1) gives 在 a ~3.19 advantage over 再 (-5.0), so:
    //   - 看自再候選 (~-3.19) survives scorePaths() (> -kSentencePathPruneGap = -4.5)
    //   - 看字再候選 differs from the walk in two places (absent from pathsThroughWords()), is combined by
    //     joinDifferences() with regular net ~-0.02 (< 0.05) so it is stored with runnerUp_=true, and is then
    //     promoted by tryProposals() functionBest (worse capped to -2.0).
    assert(ProjectKey::Bigram::save(
        rBgPath, {"候選", "再", "在", "字", "自"},
        {{(uint64_t{1} << 32) | 0, -5.0f},
         {(uint64_t{2} << 32) | 0, -2.1f},
         {(uint64_t{3} << 32) | 1, -5.0f},
         {(uint64_t{3} << 32) | 2, -0.01f},
         {(uint64_t{4} << 32) | 1, -5.0f},
         {(uint64_t{4} << 32) | 2, -0.01f}}));
    auto rBg = std::make_shared<ProjectKey::Bigram>();
    assert(rBg->load(rBgPath));

    // 1-layer PKSM0002 whose final LN outputs [1,0,0,0] so logit[t] == emb[t][0] (scale=0.03f, q in [-127..127]).
    {
      std::ofstream out(rCausalPath, std::ios::binary);
      out.write("PKSM0002", 8);
      uint32_t hdr[6] = {vocab, layers, heads, embd, context, 1u};
      out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
      std::vector<uint32_t> cp(vocab, 0);
      for (size_t i = 0; i < rChars.size(); ++i) cp[5 + i] = ProjectKey::CharModel::CodePoints(rChars[i])[0];
      out.write(reinterpret_cast<const char*>(cp.data()), static_cast<std::streamsize>(cp.size() * sizeof(uint32_t)));
      std::vector<float> embScales(vocab, 0.03f);
      std::vector<int8_t> embData(vocab * embd, 0);
      // (a) 自(-2.947) -> 字(-3.595, +1.41 => net +1.19, best_=看字在候選);
      //     在 -> 再 (+2.43 => regular net ~-0.02 -> runnerUp_=true in joinDifferences(), functionBest net ~+1.17).
      // (b) 自 -> 字 (+1.41 => wins +1.19 over walk 看自是);
      //     是(-2.230) -> 事(-3.069, +0.66): joins in joinDifferences() with net +0.02 (< kSentenceSwapMargin = 0.05)
      //     above best_ (runnerUp_ #1);
      //     是(-2.230) -> 勢(-3.856, +1.32) & 適(-3.863, +1.35): ranks 11-12 (outside kWordsPerNode = 10), so they
      //     enter via tryProposals() acceptBest() with net +0.09/+0.13 above best_ (runnerUp_ #2 and #3).
      //     With 3 retained runner-ups above best_ + walkScored_ + 看自事 (6 > kBidirectionalTopK = 4), plain fused_
      //     sorting would place best_ at index 3 and walkScored_ restoration would evict it.
      embData[(5 + 1) * embd] = 81;   // "再": +2.43 logit
      embData[(5 + 3) * embd] = 47;   // "字": +1.41 logit
      embData[(5 + 7) * embd] = 44;   // "勢": +1.32 logit
      embData[(5 + 8) * embd] = 45;   // "適": +1.35 logit
      embData[(5 + 10) * embd] = 22;  // "事": +0.66 logit
      writeF32(out, embScales);
      out.write(reinterpret_cast<const char*>(embData.data()), static_cast<std::streamsize>(embData.size()));
      writeF32(out, std::vector<float>(context * embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeZeroI8(out, embd, 3 * embd); writeF32(out, std::vector<float>(3 * embd, 0.0f));
      writeZeroI8(out, embd, embd);     writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeZeroI8(out, embd, 4 * embd); writeF32(out, std::vector<float>(4 * embd, 0.0f));
      writeZeroI8(out, 4 * embd, embd); writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, {1.0f, 0.0f, 0.0f, 0.0f});
    }
    // Uniform PKBM0001: neutral MLM scores across all candidates.
    {
      std::ofstream out(rBidirPath, std::ios::binary);
      out.write("PKBM0001", 8);
      uint32_t hdr[6] = {vocab, layers, heads, embd, context, SentenceModel::kFlagBidirectional};
      out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
      std::vector<uint32_t> cp(vocab, 0);
      for (size_t i = 0; i < rChars.size(); ++i) cp[5 + i] = ProjectKey::CharModel::CodePoints(rChars[i])[0];
      out.write(reinterpret_cast<const char*>(cp.data()), static_cast<std::streamsize>(cp.size() * sizeof(uint32_t)));
      writeZeroI8(out, vocab, embd);
      writeF32(out, std::vector<float>(context * embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeZeroI8(out, embd, 3 * embd); writeF32(out, std::vector<float>(3 * embd, 0.0f));
      writeZeroI8(out, embd, embd);     writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeZeroI8(out, embd, 4 * embd); writeF32(out, std::vector<float>(4 * embd, 0.0f));
      writeZeroI8(out, 4 * embd, embd); writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeZeroI8(out, embd, embd); writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(embd, 1.0f)); writeF32(out, std::vector<float>(embd, 0.0f));
      writeF32(out, std::vector<float>(vocab, 0.0f));
    }
    auto rCausal = std::make_shared<SentenceModel>();
    auto rBidir = std::make_shared<SentenceModel>();
    assert(rCausal->load(rCausalPath) && rBidir->load(rBidirPath));

    // (a) Promoted functionBest ("看字再候選") must survive neutral bidir in the joint path.
    Composer causalA(lm, rBg), bidirA(lm, rBg);
    causalA.setSentenceModel(rCausal);
    bidirA.setSentenceModel(rCausal);
    bidirA.setBidirectionalModel(rBidir);
    TypeKeys(causalA, "d04y4y94c.4vm03");
    TypeKeys(bidirA, "d04y4y94c.4vm03");
    assert(causalA.text() == "看字再候選");
    assert(bidirA.text() == "看字再候選");

    // (b) Top-K (=4) trim with 3 retained runner-ups ("看字適"/"看字勢"/"看字事") + walk ("看自是") must preserve best_ ("看字是").
    Composer causalB(lm, rBg), bidirB(lm, rBg);
    causalB.setSentenceModel(rCausal);
    bidirB.setSentenceModel(rCausal);
    bidirB.setBidirectionalModel(rBidir);
    TypeKeys(causalB, "d04y4g4");
    TypeKeys(bidirB, "d04y4g4");
    assert(causalB.text() == "看字是");
    assert(bidirB.text() == "看字是");

    rCausal.reset();
    rBidir.reset();
    rBg.reset();
    std::remove(rCausalPath.c_str());
    std::remove(rBidirPath.c_str());
    std::remove(rBgPath.c_str());
  }

  std::printf("  [ok] PKBM0001 Bidirectional MLM (exact softmax, wide SIMD, CancelToken, Composer/UseNewestModels) + PKSM0003 Q4\n");
}

void TestWasmBridge(const std::string& dataPath, const std::string& mixedPath) {
  assert(pk_init(dataPath.c_str(), mixedPath.c_str()) == 1);
  for (char c : std::string("rup wu0 ")) assert(pk_type_key(c) == 1);
  std::string json = pk_state_json();
  assert(json.find("\"text\":\"今天\"") != std::string::npos);
  assert(json.find("\"segments\":[") != std::string::npos);
  pk_reset();
  assert(std::string(pk_state_json()).find("\"text\":\"\"") != std::string::npos);
  std::printf("  [ok] WASM Bridge C-ABI & JSON\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <data.txt> <mixed-words>\n", argv[0]);
    return 2;
  }
  auto lm = std::make_shared<Lexicon>();
  lm->loadLanguageModel(argv[1]);
  assert(lm->isDataModelLoaded());

  std::printf("Running Project Key UpgradesTest...\n");
  TestReadingPrior(lm);
  TestRecurrence64AndSandhi(lm);
  TestPksmV2AndLearnGuard(lm);
  TestUserChoicesAndDictationFlywheel(lm);
  TestMixedWordsAndControllerPrivacy(lm, argv[2]);
  TestChoosingKeepsDeferredRerank(lm);
  TestTypingRowClickTakesShownWord(lm);
  TestContextAwareKeyOdds(lm);
  TestPkbmBidirectional(lm, argv[1]);
  TestWasmBridge(argv[1], argv[2]);
  std::printf("UpgradesTest passed (all 10 suites)!\n");
  return 0;
}
