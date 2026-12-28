// Engine adapter for Project Key's macOS composer: McBopomofo's grid and
// dictionary, plus the context model when one is given, and the character model
// when chars.bin is beside it.
// Usage: projectkey <data.txt> [bigram.bin] [context weight] [trigram weight] [character weight]
// A line may start with the text before the caret and a tab. With PK_CANDIDATES
// set, each output line also carries, tab-separated, every segment's candidates
// of the same length, '|' between them and '/' between segments, the engine's
// word first (for rerank.py). With PK_LEARN naming a text file, the composer first learns
// each of its lines as text the user committed (PersonalModel).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engines/Composer.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: " << argv[0] << " <data.txt> [bigram.bin] [context weight] [trigram weight] [character weight]\n";
    return 2;
  }
  auto model = std::make_shared<ProjectKey::Lexicon>();
  model->loadLanguageModel(argv[1]);
  if (std::getenv("PK_REQUIRE_FLAT") && !model->hasFlatLexicon()) {
    std::cerr << "missing or invalid binary lexicon for " << argv[1] << "\n";
    return 1;
  }
  if (!model->isDataModelLoaded()) {
    std::cerr << "cannot load " << argv[1] << "\n";
    return 1;
  }
  std::shared_ptr<ProjectKey::Bigram> bigram;
  auto chars = std::make_shared<ProjectKey::CharModel>();
  std::shared_ptr<ProjectKey::SentenceModel> sentences;
  std::shared_ptr<ProjectKey::SentenceModel> bidirectional;
  if (argc >= 3) {
    bigram = std::make_shared<ProjectKey::Bigram>();
    if (!bigram->load(argv[2])) {
      std::cerr << "cannot load " << argv[2] << "\n";
      return 1;
    }
    std::string dir = argv[2];
    dir = dir.substr(0, dir.find_last_of("/\\") + 1);
    std::string charsPath = dir + "chars.bin";
    if (std::FILE* file = std::fopen(charsPath.c_str(), "rb")) {
      std::fclose(file);
      if (!chars->load(charsPath)) {
        std::cerr << "cannot load " << charsPath << "\n";
        return 1;
      }
    }
    if (!std::getenv("PK_NO_SENTENCE")) {
      const char* overridePath = std::getenv("PK_SENTENCE_PATH");
      std::string sentPath = overridePath ? std::string(overridePath) : (dir + "sentence.bin");
      if (std::FILE* file = std::fopen(sentPath.c_str(), "rb")) {
        std::fclose(file);
        auto modelPtr = std::make_shared<ProjectKey::SentenceModel>();
        if (!modelPtr->load(sentPath)) {
          std::cerr << "cannot load " << sentPath << "\n";
          return 1;
        }
        sentences = std::move(modelPtr);
      }
      if (!std::getenv("PK_NO_BIDIR")) {
        const char* bidirOverride = std::getenv("PK_BIDIR_PATH");
        std::string bidirPath = bidirOverride ? std::string(bidirOverride) : (dir + "bidir.bin");
        if (std::FILE* file = std::fopen(bidirPath.c_str(), "rb")) {
          std::fclose(file);
          auto modelPtr = std::make_shared<ProjectKey::SentenceModel>();
          if (!modelPtr->load(bidirPath) || !modelPtr->isBidirectional()) {
            std::cerr << "cannot load " << bidirPath << "\n";
            return 1;
          }
          bidirectional = std::move(modelPtr);
        }
      }
    }
  }
  std::shared_ptr<ProjectKey::PersonalModel> personal;
  if (const char* learn = std::getenv("PK_LEARN")) {
    personal = std::make_shared<ProjectKey::PersonalModel>();
    std::ifstream text(learn);
    for (std::string sentence; std::getline(text, sentence);) personal->learn(sentence);
  }
  ProjectKey::Romanization romanization = ProjectKey::Romanization::kNone;
  if (const char* rom = std::getenv("PK_ROMANIZATION")) {
    std::string r(rom);
    if (r == "hanyu") romanization = ProjectKey::Romanization::kHanyu;
    else if (r == "microsoft") romanization = ProjectKey::Romanization::kMicrosoft;
    else if (r == "xiaohe") romanization = ProjectKey::Romanization::kXiaohe;
    else if (r == "gwoyeu") romanization = ProjectKey::Romanization::kGwoyeu;
    else if (r == "wadegiles") romanization = ProjectKey::Romanization::kWadeGiles;
    else if (r == "postal") romanization = ProjectKey::Romanization::kPostal;
  }
  ProjectKey::Composer composer(model, bigram, nullptr, argc >= 4 ? std::stod(argv[3]) : ProjectKey::Composer::kContextWeight, argc >= 5 ? std::stod(argv[4]) : ProjectKey::Composer::kTrigramWeight,
                                chars, argc >= 6 ? std::stod(argv[5]) : ProjectKey::Composer::kCharWeight, personal,
                                true, false, false, Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(), romanization);
  if (sentences) composer.setSentenceModel(sentences);
  if (bidirectional) composer.setBidirectionalModel(bidirectional);
  // PK_DEFER: rerank after the key as a front end does (Composer::refine), timed apart from the
  // key; standard error gets the refine times.
  const bool defer = std::getenv("PK_DEFER") != nullptr;
  composer.setDeferredRerank(defer);
  std::vector<double> refines, tones;
  // Standard Zhuyin layout only. Include the initial walk and deferred update,
  // excluding trace I/O, client rendering and platform event dispatch.
  const bool measureTones = defer && romanization == ProjectKey::Romanization::kNone &&
                            std::getenv("PK_TONE_STATS") != nullptr;
  // PK_TRACE names a file that gets the text after every key, to compare two builds key by key.
  std::FILE* trace = std::getenv("PK_TRACE") ? std::fopen(std::getenv("PK_TRACE"), "wb") : nullptr;

  std::string line;
  while (std::getline(std::cin, line)) {
    composer.clear();
    // "<text before the caret>\t<keys>" starts the composition after that text.
    if (size_t tab = line.find('\t'); tab != std::string::npos) {
      composer.setTextBefore(line.substr(0, tab));
      line.erase(0, tab + 1);
    }
    for (size_t i = 0; i < line.size(); i++) {
      auto start = std::chrono::steady_clock::now();
      if (line[i] == ' ') {
        composer.completeWithFirstTone();
      } else {
        composer.typeReadingKey(line[i]);
      }
      std::string text = composer.text();
      std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
      double keyMs = elapsed.count();
      std::printf("%s%.3f", i == 0 ? "" : ",", elapsed.count());
      if (trace) std::fprintf(trace, "%s\n", text.c_str());
      if (composer.refinePending()) {
        start = std::chrono::steady_clock::now();
        composer.refine();
        elapsed = std::chrono::steady_clock::now() - start;
        refines.push_back(elapsed.count());
        keyMs += elapsed.count();
        if (trace) std::fprintf(trace, "\t%s\n", composer.text().c_str());
      }
      if (measureTones && std::string_view(" 3467").find(line[i]) != std::string_view::npos) tones.push_back(keyMs);
    }
    std::printf("\t%s", composer.text().c_str());
    if (std::getenv("PK_DOUBTFUL")) {
      std::string mask;
      for (const ProjectKey::Segment& segment : composer.segments()) {
        size_t charsCount = ProjectKey::CharModel::CodePoints(segment.text).size();
        mask.append(charsCount, segment.doubtful ? '1' : '0');
      }
      std::printf("\t%s", mask.c_str());
    }
    if (std::getenv("PK_CANDIDATES")) {
      std::string column;
      for (const ProjectKey::Segment& segment : composer.segments()) {
        column += column.empty() ? "" : "/";
        column += segment.text;
        for (const std::string& candidate : composer.candidates(segment)) {
          if (candidate != segment.text && candidate.size() == segment.text.size()) column += "|" + candidate;
        }
      }
      std::printf("\t%s", column.c_str());
    }
    std::printf("\n");
    std::fflush(stdout);
  }
  if (defer && !refines.empty()) {
    std::sort(refines.begin(), refines.end());
    std::fprintf(stderr, "refine: %zu runs, P50 %.2fms, P95 %.2fms, max %.2fms\n", refines.size(), refines[refines.size() / 2],
                 refines[refines.size() * 95 / 100], refines.back());
  }
  if (!tones.empty()) {
    std::sort(tones.begin(), tones.end());
    std::fprintf(stderr, "tone (engine): %zu keys, P50 %.2fms, P95 %.2fms, max %.2fms\n", tones.size(),
                 tones[tones.size() / 2], tones[tones.size() * 95 / 100], tones.back());
  }
  if (std::getenv("PK_INFERENCE_STATS")) {
    const auto stats = ProjectKey::SentenceModel::inferenceStats();
    std::cerr << "inference: " << stats.batches << " batches, " << stats.prefixes << " prefixes\n";
  }
  return 0;
}
