#include "model/CharModel.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <optional>
#include <utility>

#include <sys/mman.h>

#include "common/Utf8.h"

namespace ProjectKey {

namespace {

// A character the text never had.
constexpr double kUnseen = 1e-8;

void WriteTable(std::ofstream& out, const std::vector<CharModel::Record>& records) {
  uint32_t count = static_cast<uint32_t>(records.size());
  out.write(reinterpret_cast<const char*>(&count), sizeof count);
  out.write(reinterpret_cast<const char*>(records.data()), static_cast<std::streamsize>(count * sizeof(CharModel::Record)));
}

// Records start at any offset in the file, so they are read byte by byte.
uint64_t KeyAt(const char* record) {
  uint64_t key;
  std::memcpy(&key, record + offsetof(CharModel::Record, key), sizeof key);
  return key;
}

// Every key already contains the entire context. A single group search
// suffices without storing three pairs of range boundaries per character.
std::optional<double> Find(const CharModel::Table& table, uint64_t key) {
  const auto group = std::lower_bound(table.groups.begin(), table.groups.end(), key);
  const size_t end = std::min(static_cast<size_t>(group - table.groups.begin()) * CharModel::kGroup, table.count);
  const char* record = nullptr;
  if (end > 0) {
    const size_t first = ((end - 1) / CharModel::kGroup) * CharModel::kGroup;
    const char* block = table.reads->view(table.data + first * sizeof(CharModel::Record),
                                         (end - first) * sizeof(CharModel::Record));
    size_t low = first, high = end;
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      if (KeyAt(block + (mid - first) * sizeof(CharModel::Record)) < key) low = mid + 1;
      else high = mid;
    }
    if (low < end) record = block + (low - first) * sizeof(CharModel::Record);
  }
  // A repeated key can start in the preceding block. Only consult the
  // group's first record after ruling out an earlier match there.
  if (!record && group != table.groups.end() && *group == key) {
    record = table.reads->view(table.data + end * sizeof(CharModel::Record), sizeof(CharModel::Record));
  }
  if (!record || KeyAt(record) != key) return std::nullopt;
  float value;
  std::memcpy(&value, record + offsetof(CharModel::Record, value), sizeof value);
  return value;
}

template <class Emit>
void ScanRange(const CharModel::Table& table, uint64_t minKey, uint64_t maxKey, Emit&& emit) {
  if (table.count == 0) return;
  const auto g = std::lower_bound(table.groups.begin(), table.groups.end(), minKey);
  size_t grp = g == table.groups.begin() ? 0 : static_cast<size_t>(g - table.groups.begin()) - 1;
  bool firstGroup = true;
  constexpr uint64_t kMask = (uint64_t{1} << CharModel::kBits) - 1;
  for (; grp * CharModel::kGroup < table.count; ++grp) {
    const size_t first = grp * CharModel::kGroup;
    const size_t end = std::min(first + CharModel::kGroup, table.count);
    const char* block = table.reads->view(table.data + first * sizeof(CharModel::Record),
                                          (end - first) * sizeof(CharModel::Record));
    size_t low = first;
    if (firstGroup) {
      firstGroup = false;
      size_t high = end;
      while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (KeyAt(block + (mid - first) * sizeof(CharModel::Record)) < minKey) low = mid + 1;
        else high = mid;
      }
    }
    for (size_t i = low; i < end; ++i) {
      const char* record = block + (i - first) * sizeof(CharModel::Record);
      const uint64_t k = KeyAt(record);
      if (k > maxKey) return;
      float value;
      std::memcpy(&value, record + offsetof(CharModel::Record, value), sizeof value);
      emit(static_cast<uint32_t>(k & kMask), static_cast<double>(value));
    }
  }
}

}  // namespace

bool CharModel::load(const std::string& path) {
  unigrams_ = bigramContexts_ = bigrams_ = trigramContexts_ = trigrams_ = {};
  // The tables stay in the mapped file: the system can drop those pages under memory
  // pressure, which an iOS keyboard needs.
  file_.close();
  if (!file_.open(path.c_str())) return false;
  reads_.open(path.c_str(), file_.data());
  const char* at = file_.data();
  const char* end = at + file_.length();
  bool ok = file_.length() >= sizeof kMagic && std::memcmp(at, kMagic, sizeof kMagic) == 0;
  at += sizeof kMagic;
  for (Table* table : {&unigrams_, &bigramContexts_, &bigrams_, &trigramContexts_, &trigrams_}) {
    uint32_t count = 0;
    ok = ok && static_cast<size_t>(end - at) >= sizeof count;
    if (ok) std::memcpy(&count, at, sizeof count);
    ok = ok && static_cast<size_t>(end - at - sizeof count) / sizeof(Record) >= count;
    if (!ok) break;
    *table = {at + sizeof count, count, {}, &reads_};
    table->groups.reserve((count + kGroup - 1) / kGroup);
    for (size_t i = 0; i < count; i += kGroup) {
      table->groups.push_back(KeyAt(table->data + i * sizeof(Record)));
      // Every 1 MB read goes back, or the whole file is in memory at once while a program starts.
      if (i / kGroup % 256 == 255) reads_.release(0, table->data + i * sizeof(Record) - file_.data());
    }
    at += sizeof count + count * sizeof(Record);
  }
  if (!ok) {
    unigrams_ = bigramContexts_ = bigrams_ = trigramContexts_ = trigrams_ = {};
    file_.close();
    reads_.close();
    return false;
  }
  entries_.clear();
  entries_.reserve(unigrams_.count + 1);
  // The start of a run is no character the text has, but it begins pairs and triples.
  {
    Entry boundary;
    boundary.codePoint = kBoundary;
    boundary.backoff = static_cast<float>(Find(bigramContexts_, kBoundary).value_or(-1));
    entries_.push_back(boundary);
  }
  for (size_t i = 0; i < unigrams_.count; i++) {
    const char* record = unigrams_.data + i * sizeof(Record);
    uint32_t c = static_cast<uint32_t>(KeyAt(record));
    Entry entry;
    entry.codePoint = c;
    std::memcpy(&entry.probability, record + offsetof(Record, value), sizeof entry.probability);
    entry.backoff = static_cast<float>(Find(bigramContexts_, c).value_or(-1));
    if (c == kBoundary) {
      entries_[0] = entry;
    } else {
      entries_.push_back(entry);
    }
  }
  std::sort(entries_.begin(), entries_.end(),
            [](const Entry& a, const Entry& b) { return a.codePoint < b.codePoint; });
  entries_.shrink_to_fit();
  releasePages();  // loading read every page; lookups read back only the groups they need
  return true;
}

const CharModel::Entry* CharModel::findEntry(uint32_t c) const {
  auto it = std::lower_bound(entries_.begin(), entries_.end(), c,
                             [](const Entry& e, uint32_t key) { return e.codePoint < key; });
  return it != entries_.end() && it->codePoint == c ? &*it : nullptr;
}

void CharModel::releasePages() const {
  // The pages stay in the system's file cache, so the next lookups map them back cheaply.
  reads_.release(0, file_.length());
}

bool CharModel::save(const std::string& path, const Tables& tables) {
  std::ofstream out(path, std::ios::binary);
  out.write(kMagic, sizeof kMagic);
  for (const std::vector<Record>* table : {&tables.unigrams, &tables.bigramContexts, &tables.bigrams, &tables.trigramContexts, &tables.trigrams}) {
    WriteTable(out, *table);
  }
  return static_cast<bool>(out);
}

void CharModel::readAhead() const {
  if (file_.data()) madvise(const_cast<char*>(file_.data()), file_.length(), MADV_WILLNEED);  // advice: failing it changes nothing
}

double CharModel::probability(uint32_t next) const {
  const Entry* entry = findEntry(next);
  return entry && entry->probability > 0 ? entry->probability : kUnseen;
}

double CharModel::probability(uint32_t second, uint32_t next) const {
  const Entry* entry = findEntry(second);
  if (!entry || entry->backoff < 0) return probability(next);
  double kept = Find(bigrams_, static_cast<uint64_t>(second) << kBits | next).value_or(0);
  return kept + entry->backoff * probability(next);
}

double CharModel::probability(uint32_t first, uint32_t second, uint32_t next) const {
  const Entry* entry = findEntry(first);
  if (!entry) return probability(second, next);
  uint64_t context = static_cast<uint64_t>(first) << kBits | second;
  std::optional<double> backoff = Find(trigramContexts_, context);
  if (!backoff) return probability(second, next);
  double kept = Find(trigrams_, context << kBits | next).value_or(0);
  return kept + *backoff * probability(second, next);
}

double CharModel::continuations(uint32_t first, uint32_t second, std::vector<Continuation>& deltas) const {
  deltas.clear();
  bool hasTri = false;
  double triBackoff = 1.0;
  if (findEntry(first)) {
    const uint64_t triCtx = (static_cast<uint64_t>(first) << kBits) | second;
    if (std::optional<double> backoff = Find(trigramContexts_, triCtx)) {
      hasTri = true;
      triBackoff = *backoff;
    }
  }
  bool hasBi = false;
  double biBackoff = 1.0;
  if (const Entry* sec = findEntry(second); sec && sec->backoff >= 0) {
    hasBi = true;
    biBackoff = sec->backoff;
  }
  constexpr uint64_t kMask = (uint64_t{1} << kBits) - 1;
  if (hasBi) {
    const uint64_t biBase = static_cast<uint64_t>(second) << kBits;
    ScanRange(bigrams_, biBase, biBase | kMask, [&](uint32_t cp, double v) {
      deltas.push_back({cp, triBackoff * v});
    });
  }
  if (hasTri) {
    const uint64_t triBase = ((static_cast<uint64_t>(first) << kBits) | second) << kBits;
    ScanRange(trigrams_, triBase, triBase | kMask, [&](uint32_t cp, double v) {
      deltas.push_back({cp, v});
    });
  }
  return triBackoff * biBackoff;
}

}  // namespace ProjectKey
