#include "model/PersonalModel.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

#include "model/CharModel.h"
#include "common/LearningFile.h"
#include "common/Utf8.h"

namespace ProjectKey {

namespace {

constexpr int kBits = CharModel::kBits;
constexpr uint64_t kMask = (uint64_t{1} << kBits) - 1;
constexpr char kBoundaryMark = '^';

uint64_t Key(uint64_t a, uint64_t b) { return a << kBits | b; }

std::string TripleText(uint64_t triple) {
  std::string text;
  for (uint64_t c : {triple >> (2 * kBits), triple >> kBits & kMask, triple & kMask}) {
    if (c == CharModel::kBoundary) {
      text += kBoundaryMark;
    } else {
      AppendUtf8(text, static_cast<uint32_t>(c));
    }
  }
  return text;
}

// False for text that is not three characters.
bool ParseTriple(const std::string& text, uint64_t& triple) {
  std::vector<uint32_t> chars;
  for (uint32_t c : CharModel::CodePoints(text)) chars.push_back(c == static_cast<uint32_t>(kBoundaryMark) ? CharModel::kBoundary : c);
  if (chars.size() != 3) return false;
  triple = Key(Key(chars[0], chars[1]), chars[2]);
  return true;
}

}  // namespace

void PersonalModel::learn(const std::string& text) {
  std::lock_guard<std::mutex> lock(countsMutex_);
  uint64_t learned = 0;
  std::vector<uint32_t> run;
  auto endRun = [&] {
    if (run.empty()) return;
    run.insert(run.begin(), {CharModel::kBoundary, CharModel::kBoundary});
    run.push_back(CharModel::kBoundary);
    for (size_t k = 2; k < run.size(); k++) add(Key(Key(run[k - 2], run[k - 1]), run[k]), 1);
    learned += run.size() - 2;
    run.clear();
  };
  for (uint32_t c : CharModel::CodePoints(text)) {
    if (CharModel::IsHan(c)) {
      run.push_back(c);
    } else {
      endRun();
    }
  }
  endRun();
  fade(learned);
}

void PersonalModel::merge(const std::vector<std::pair<std::string, uint32_t>>& counts) {
  std::lock_guard<std::mutex> lock(countsMutex_);
  uint64_t learned = 0;
  for (const auto& [text, count] : counts) {
    uint64_t triple = 0;
    if (!ParseTriple(text, triple)) continue;
    add(triple, count);
    learned += count;
  }
  fade(learned);
}

void PersonalModel::fade(uint64_t learned) {
  sinceHalving_ += learned;
  if (sinceHalving_ >= kHalfLife) halve();
  if (triples_.size() > kMaxTriples) {
    // shortcut: drops everything typed once, however recent; a typing history this large
    // would want counts that decay with age instead.
    rebuild(1, 2);
  }
  version_++;
}

void PersonalModel::halve() {
  rebuild(2, 1);
  sinceHalving_ = 0;
}

void PersonalModel::clear() {
  sinceHalving_ = 0;
  triples_.clear();
  rebuild();
  version_++;
}

void PersonalModel::add(uint64_t triple, uint32_t count) {
  uint64_t a = triple >> (2 * kBits), b = triple >> kBits & kMask, c = triple & kMask;
  triples_.add(triple, count);
  pairs_.add(Key(b, c), count);
  contexts_.add(Key(a, b), count);
  singles_.add(static_cast<uint32_t>(b), count);
}

void PersonalModel::rebuild(uint32_t divisor, uint32_t minimum) {
  auto triples = std::exchange(triples_, {});
  pairs_.clear();
  contexts_.clear();
  singles_.clear();
  triples.each([&](uint64_t triple, uint32_t count) {
    count /= divisor;
    if (count >= minimum) add(triple, count);
  });
}

double PersonalModel::blend(double base, uint32_t first, uint32_t second, uint32_t next) const {
  std::lock_guard<std::mutex> lock(countsMutex_);
  double p = base;
  if (double seen = singles_.get(second)) {
    double weight = seen / (seen + kConfidence);
    p = weight * pairs_.get(Key(second, next)) / seen + (1 - weight) * p;
  }
  if (double seen = contexts_.get(Key(first, second))) {
    double weight = seen / (seen + kConfidence);
    p = weight * triples_.get(Key(Key(first, second), next)) / seen + (1 - weight) * p;
  }
  return p;
}

bool PersonalModel::load(const std::string& path) {
  LearningInput in;
  if (!OpenLearningFile(path, in)) return false;
  triples_.clear();
  sinceHalving_ = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    if (line[0] == '#') {
      sinceHalving_ = std::strtoull(line.c_str() + tab + 1, nullptr, 10);
      continue;
    }
    unsigned long count = std::strtoul(line.c_str(), nullptr, 10);
    uint64_t triple = 0;
    if (count == 0 || !ParseTriple(line.substr(tab + 1), triple)) continue;
    triples_.add(triple, static_cast<uint32_t>(count));
  }
  rebuild();
  version_++;
  return !in.bad();
}

bool PersonalModel::save(const std::string& path) const {
  std::string text = "#\t" + std::to_string(sinceHalving_) + "\n";
  triples_.each([&](uint64_t triple, uint32_t count) {
    text += std::to_string(count);
    text += '\t';
    text += TripleText(triple);
    text += '\n';
  });
  return SaveLearningFile(path, [&](std::ostream& out) {
    out << text;
  });
}

std::vector<std::pair<std::string, uint32_t>> PersonalModel::counts() const {
  std::vector<std::pair<std::string, uint32_t>> result;
  result.reserve(triples_.size());
  triples_.each([&](uint64_t triple, uint32_t count) { result.emplace_back(TripleText(triple), count); });
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
  return result;
}

bool PersonalModel::forget(const std::vector<std::string>& triples) {
  bool forgot = false;
  for (const std::string& text : triples) {
    uint64_t triple = 0;
    if (ParseTriple(text, triple)) forgot |= triples_.markRemoved(triple);
  }
  if (!forgot) return false;
  rebuild();
  version_++;
  return true;
}

}  // namespace ProjectKey
