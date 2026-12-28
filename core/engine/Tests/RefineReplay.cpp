// Replays Zhuyin keys (tools/fair-eval's, one sentence a line, standard layout) through Controller as a front end
// that reranks in the background does (Environment::refines): the keys come one right after another, each followed
// by the front end's refine(), so the reranks of all but the last are mostly dropped, and Enter waits for the last
// (Controller::settleRefine). Prints what each Enter sent and how long it took, a tab between them, and on stderr
// how long the tone keys (with their refine()) and the Enters took.
// With "sync", the front end reranks after each key in refine() instead, as before Environment::refines; with
// "pause", Enter comes once the last rerank has shown.
// With "cancel", it measures instead how long a rerank takes to stop once dropped (RefineCoordinator::cancelAndWait),
// at a random point of each sentence's rerank.
// "strict" preserves the final rerank even after the join deadline. "wide" also allows eight threads and waits for the first reusable batch.
// Pass core/data for mixed input without abbreviations, and optionally a file for the settled typing rows.
// Usage: RefineReplay <data.txt> <bigram.bin> [sync|pause|cancel|strict|wide] [core/data [candidate-trace]] < keys
// Put chars.bin and sentence.bin beside bigram.bin.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

#include "controller/Controller.h"
#include "model/EnglishWords.h"

using namespace ProjectKey;
using Clock = std::chrono::steady_clock;

namespace {

class ReplaySettings : public Settings {
 public:
  std::optional<int> stored(Setting setting) const override {
    auto it = values_.find(setting);
    return it == values_.end() ? std::nullopt : std::optional<int>(it->second);
  }
  void set(Setting setting, int value) override { values_[setting] = value; }

 private:
  std::map<Setting, int> values_;
};

class SentClient : public Client {
 public:
  std::string sent;
  std::vector<std::vector<std::string>> rows;
  bool trace = false;
  void insertText(const std::string& text) override { sent += text; }
  void setComposition(const Composition&) override {}
  void showPanel(const PanelContent& panel) override {
    if (trace) rows = panel.rows;
  }
  void hidePanel() override { rows.clear(); }
  void showIndicator(const std::string&) override {}
  void beep() override {}
  std::string textBeforeCaret() override { return {}; }  // each sentence in a field of its own
};

KeyEvent KeyFor(char key) {
  KeyEvent event;
  event.key = key == ' ' ? Key::kSpace : Key::kCharacter;
  event.characters = std::string(1, key);
  return event;
}

void Report(const char* what, std::vector<double> ms) {
  if (ms.empty()) return;
  std::sort(ms.begin(), ms.end());
  std::fprintf(stderr, "%s: %zu, P50 %.2f ms, P95 %.2f ms, P99 %.2f ms, max %.2f ms\n", what, ms.size(), ms[ms.size() / 2],
               ms[ms.size() * 95 / 100], ms[ms.size() * 99 / 100], ms.back());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  const std::string mode = argc > 3 ? argv[3] : "";
  const bool mixed = argc > 4;
  if (mode == "wide") SentenceModel::SetWorkerStart(nullptr, true);
  std::string dir = argv[2];
  const size_t slash = dir.find_last_of("/\\");
  dir.resize(slash == std::string::npos ? 0 : slash + 1);
  auto lm = std::make_shared<Lexicon>();
  lm->loadLanguageModel(argv[1]);
  auto bigram = std::make_shared<Bigram>();
  auto chars = std::make_shared<CharModel>();
  auto sentences = std::make_shared<SentenceModel>();
  if (!lm->isDataModelLoaded() || !bigram->load(argv[2]) || !chars->load(dir + "chars.bin") ||
      !sentences->load(dir + "sentence.bin")) {
    std::cerr << "cannot load the models\n";
    return 1;
  }
  std::shared_ptr<SentenceModel> bidirectional;
  if (std::FILE* file = std::fopen((dir + "bidir.bin").c_str(), "rb")) {
    std::fclose(file);
    auto modelPtr = std::make_shared<SentenceModel>();
    if (!modelPtr->load(dir + "bidir.bin") || !modelPtr->isBidirectional()) {
      std::cerr << "cannot load " << dir << "bidir.bin\n";
      return 1;
    }
    bidirectional = std::move(modelPtr);
  }

  if (mode == "cancel") {
    RefineCoordinator refines;
    refines.setPost([] {});
    Composer composer(lm, bigram, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, chars);
    composer.setSentenceModel(sentences);
    if (bidirectional) composer.setBidirectionalModel(bidirectional);
    composer.setDeferredRerank(true);
    std::mt19937 random(7);
    std::vector<double> stops;
    int finished = 0;
    for (std::string line; std::getline(std::cin, line);) {
      composer.clear();
      for (char key : line) {
        if (key == ' ') composer.completeWithFirstTone();
        else composer.typeReadingKey(key);
      }
      IComposer::RefineJob job = composer.refineJob();
      if (!job) continue;
      uint64_t generation = refines.submit(std::move(job), [](RefineCoordinator::Apply) {});
      std::this_thread::sleep_for(std::chrono::microseconds(random() % 10000));
      if (refines.join(generation, std::chrono::milliseconds(0))) {
        finished++;  // before the cancel: nothing to measure
        continue;
      }
      auto start = Clock::now();
      refines.cancelAndWait();
      stops.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    Report("cancel to idle", stops);
    std::fprintf(stderr, "finished before the cancel: %d\n", finished);
    return 0;
  }

  ReplaySettings settings;
  settings.set(Setting::kKeyboardLayout, 0);
  settings.set(Setting::kAbbreviated, !mixed);
  settings.set(Setting::kMixedInput, mixed);
  settings.set(Setting::kZhuyinToEnglish, mixed);
  std::atomic<bool> posted{false};
  Environment env;
  if (mixed) {
    env.mixedWords = std::make_shared<MixedWords>();
    const std::string data = argv[4];
    auto english = std::make_shared<EnglishWords>();
    if (!env.mixedWords->load(data + "/mixed-words") || !english->load(data + "/english-words.txt")) return 1;
    env.isEnglish = [english](const std::string& word) { return english->contains(word); };
  }
  env.settings = &settings;
  env.lm = lm;
  env.bigram = bigram;
  env.chars = chars;
  env.sentences = sentences;
  env.bidirectional = bidirectional;
  if (mode != "sync") env.refines->setPost([&] { posted = true; });
  SentClient client;
  std::ofstream candidates;
  if (argc > 5) {
    candidates.open(argv[5]);
    if (!candidates) return 1;
    client.trace = true;
    settings.set(Setting::kTypingCandidates, 1);
  }
  Controller controller(env, client, /*personal=*/false);
  controller.setDeferredRerank(true);
  if (mode == "strict" || mode == "wide") controller.requireSettledRefine(mode == "wide");  // Windows commit policy
  auto runPosted = [&] {
    if (posted.exchange(false)) controller.pollRefine();
  };
  std::vector<double> enters, tones;
  for (std::string line; std::getline(std::cin, line);) {
    for (char key : line) {
      runPosted();
      auto start = Clock::now();
      KeyEvent event = KeyFor(key);
      event.shift = mixed && key >= 'A' && key <= 'Z';
      if (!controller.handleKey(event) && mixed) client.sent += key;
      if (controller.refinePending()) controller.refineAfterKey();
      if (key == ' ' || key == '3' || key == '4' || key == '6' || key == '7') {
        tones.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
      }
    }
    if (mode == "pause" || client.trace) {
      env.refines->waitIdle();
      env.refines->deliver();  // post may not have run yet when the worker goes idle
      posted = false;
    }
    // Trace only after settlement, in a separate run from immediate Enter timings.
    if (client.trace) {
      for (const auto& row : client.rows) {
        candidates << '[';
        for (const auto& word : row) candidates << word.size() << ':' << word;
        candidates << ']';
      }
      candidates << '\n';
    }
    KeyEvent enter;
    enter.key = Key::kReturn;
    auto start = Clock::now();
    controller.handleKey(enter);
    enters.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    runPosted();
    std::printf("%s\t%.2f\n", client.sent.c_str(), enters.back());
    std::fflush(stdout);
    client.sent.clear();
  }
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
    std::fprintf(stderr, "peak working set: %zu KiB, peak commit: %zu KiB\n",
                 counters.PeakWorkingSetSize / 1024, counters.PeakPagefileUsage / 1024);
  }
#endif
  Report("tone", tones);
  Report("enter", enters);
  std::fprintf(stderr, "enter past 30 ms: %zu\n",
               static_cast<size_t>(std::count_if(enters.begin(), enters.end(), [](double ms) { return ms >= 30; })));
  return 0;
}
