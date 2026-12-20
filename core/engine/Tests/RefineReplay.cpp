// Replays Zhuyin keys (tools/fair-eval's, one sentence a line, standard layout) through Controller as a front end
// that reranks in the background does (Environment::refines): the keys come one right after another, each followed
// by the front end's refine(), so the reranks of all but the last are mostly dropped, and Enter waits for the last
// (Controller::settleRefine). Prints what each Enter sent and how long it took, a tab between them, and on stderr
// how long the tone keys (with their refine()) and the Enters took.
// With "sync", the front end reranks after each key in refine() instead, as before Environment::refines; with
// "pause", Enter comes once the last rerank has shown.
// With "cancel", it measures instead how long a rerank takes to stop once dropped (RefineCoordinator::cancelAndWait),
// at a random point of each sentence's rerank.
// Usage: RefineReplay <data.txt> <bigram.bin> [sync|pause|cancel] < keys   (chars.bin and sentence.bin beside bigram.bin)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "controller/Controller.h"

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
  void insertText(const std::string& text) override { sent += text; }
  void setComposition(const Composition&) override {}
  void showPanel(const PanelContent&) override {}
  void hidePanel() override {}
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
  std::string dir = argv[2];
  dir = dir.substr(0, dir.find_last_of('/') + 1);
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

  if (mode == "cancel") {
    RefineCoordinator refines;
    refines.setPost([] {});
    Composer composer(lm, bigram, nullptr, Composer::kContextWeight, Composer::kTrigramWeight, chars);
    composer.setSentenceModel(sentences);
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
  settings.set(Setting::kAbbreviated, 1);
  settings.set(Setting::kMixedInput, 0);
  settings.set(Setting::kZhuyinToEnglish, 0);
  settings.set(Setting::kAssociatedPhrases, 0);
  std::atomic<bool> posted{false};
  Environment env;
  env.settings = &settings;
  env.lm = lm;
  env.bigram = bigram;
  env.chars = chars;
  env.sentences = sentences;
  if (mode != "sync") env.refines->setPost([&] { posted = true; });
  SentClient client;
  Controller controller(env, client, /*personal=*/false);
  controller.setDeferredRerank(true);
  auto runPosted = [&] {
    if (posted.exchange(false)) env.refines->deliver();
  };
  std::vector<double> enters, tones;
  for (std::string line; std::getline(std::cin, line);) {
    for (char key : line) {
      runPosted();
      auto start = Clock::now();
      controller.handleKey(KeyFor(key));
      if (controller.refinePending()) controller.refine();
      if (key == ' ' || key == '3' || key == '4' || key == '6' || key == '7') {
        tones.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
      }
    }
    if (mode == "pause") {
      env.refines->waitIdle();
      env.refines->deliver();  // post may not have run yet when the worker goes idle
      posted = false;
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
  Report("tone", tones);
  Report("enter", enters);
  std::fprintf(stderr, "enter past 30 ms: %zu\n",
               static_cast<size_t>(std::count_if(enters.begin(), enters.end(), [](double ms) { return ms >= 30; })));
  return 0;
}
