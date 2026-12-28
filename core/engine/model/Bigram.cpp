#include "model/Bigram.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <fstream>

#include <sys/mman.h>

namespace ProjectKey {

namespace {

template <typename T>
void Write(std::ofstream& out, const T& value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof value);
}

// Records start at any offset in the file, so they are read byte by byte, not as Pairs.
uint64_t KeyAt(const char* record) {
  uint64_t key;
  std::memcpy(&key, record + offsetof(Bigram::Pair, key), sizeof key);
  return key;
}

}  // namespace

bool Bigram::load(const std::string& path) {
  offsets_.clear();
  buckets_.clear();
  entries_.clear();
  pairs_ = triples_ = {};
  // The pair and triple tables stay in the mapped file: the system can drop those pages
  // under memory pressure, which an iOS keyboard needs.
  file_.close();
  if (!file_.open(path.c_str())) return false;
  reads_.open(path.c_str(), file_.data());
  const char* at = file_.data();
  const char* end = at + file_.length();
  auto take = [&](void* value, size_t size) {
    if (static_cast<size_t>(end - at) < size) return false;
    std::memcpy(value, at, size);
    at += size;
    return true;
  };
  auto table = [&](Table& table) {
    uint32_t count = 0;
    if (!take(&count, sizeof count) || static_cast<size_t>(end - at) / sizeof(Pair) < count) return false;
    table = {at, count, {}, &reads_};
    table.groups.reserve((count + kGroup - 1) / kGroup);
    for (size_t i = 0; i < count; i += kGroup) {
      table.groups.push_back(KeyAt(at + i * sizeof(Pair)));
      // Every 1 MB read goes back, or the whole file is in memory at once while a program starts.
      if (i / kGroup % 256 == 255) reads_.release(0, at + i * sizeof(Pair) - file_.data());
    }
    at += count * sizeof(Pair);
    return true;
  };
  auto fail = [&] {
    offsets_.clear();
    buckets_.clear();
    entries_.clear();
    pairs_ = {};
    file_.close();
    reads_.close();
    return false;
  };
  char magic[sizeof kMagic];
  if (!take(magic, sizeof magic) || std::memcmp(magic, kMagic, sizeof kMagic) != 0) return fail();
  uint32_t wordCount = 0;
  if (!take(&wordCount, sizeof wordCount)) return fail();
  offsets_.reserve(std::min<size_t>(wordCount, (end - at) / sizeof(uint16_t)));  // a word is at least its length
  for (uint32_t id = 0; id < wordCount; id++) {
    uint16_t length = 0;
    if (static_cast<size_t>(at - file_.data()) > UINT32_MAX) return fail();
    offsets_.push_back(static_cast<uint32_t>(at - file_.data()));
    if (!take(&length, sizeof length) || static_cast<size_t>(end - at) < length) return fail();
    at += length;
  }
  // Counting sort by hash bucket, with no temporary copy of the ids.
  // Fill backwards to preserve the first id of a duplicate word.
  const size_t count = std::bit_ceil(offsets_.size() / 8 + 1);
  buckets_.assign(count + 1, 0);
  entries_.resize(offsets_.size());
  for (uint32_t id = 0; id < wordCount; ++id) {
    ++buckets_[std::hash<std::string_view>{}(word(id)) & (count - 1)];
  }
  for (size_t i = 1; i <= count; ++i) buckets_[i] += buckets_[i - 1];
  for (uint32_t id = wordCount; id > 0;) {
    --id;
    const size_t hash = std::hash<std::string_view>{}(word(id));
    entries_[--buckets_[hash & (count - 1)]] = id | tag(hash);
  }
  if (!table(pairs_)) return fail();
  if (!table(triples_)) triples_ = {};  // a bigram-only model
  releasePages();  // loading read every page; lookups read back only the groups they need
  return true;
}

void Bigram::releasePages() const {
  // The pages stay in the system's file cache, so the next lookups map them back cheaply.
  reads_.release(0, file_.length());
}

bool Bigram::save(const std::string& path, const std::vector<std::string>& words, const std::vector<Pair>& pairs,
                  const std::vector<Pair>& triples) {
  std::ofstream out(path, std::ios::binary);
  out.write(kMagic, sizeof kMagic);
  Write(out, static_cast<uint32_t>(words.size()));
  for (const std::string& word : words) {
    Write(out, static_cast<uint16_t>(word.size()));
    out.write(word.data(), static_cast<std::streamsize>(word.size()));
  }
  Write(out, static_cast<uint32_t>(pairs.size()));
  out.write(reinterpret_cast<const char*>(pairs.data()), static_cast<std::streamsize>(pairs.size() * sizeof(Pair)));
  if (!triples.empty()) {
    Write(out, static_cast<uint32_t>(triples.size()));
    out.write(reinterpret_cast<const char*>(triples.data()), static_cast<std::streamsize>(triples.size() * sizeof(Pair)));
  }
  return static_cast<bool>(out);
}

void Bigram::readAhead() const {
  if (file_.data()) madvise(const_cast<char*>(file_.data()), file_.length(), MADV_WILLNEED);  // advice: failing it changes nothing
}

std::string_view Bigram::word(uint32_t id) const {
  const char* at = file_.data() + offsets_[id];
  uint16_t length;
  std::memcpy(&length, at, sizeof length);
  return {at + sizeof length, length};
}

uint32_t Bigram::tag(size_t hash) const {
  // Skip unrelated words without touching their mapped pages. Large models
  // need all 32 id bits and still work without the hash shortcut.
  return offsets_.size() <= (1u << 24) ? static_cast<uint32_t>(hash) & 0xff000000u : 0;
}

std::optional<uint32_t> Bigram::id(const std::string& value) const {
  if (buckets_.empty()) return std::nullopt;
  const size_t hash = std::hash<std::string_view>{}(value);
  const size_t bucket = hash & (buckets_.size() - 2);
  const uint32_t fingerprint = tag(hash);
  for (uint32_t i = buckets_[bucket]; i < buckets_[bucket + 1]; ++i) {
    const uint32_t id = entries_[i] ^ fingerprint;
    if (id < offsets_.size() && word(id) == value) return id;
  }
  return std::nullopt;
}

namespace {
std::optional<double> Find(const Bigram::Table& table, uint64_t key) {
  // The group of the last record whose key is not above `key`.
  size_t group = std::upper_bound(table.groups.begin(), table.groups.end(), key) - table.groups.begin();
  if (group == 0) return std::nullopt;
  size_t first = (group - 1) * Bigram::kGroup, count = std::min(Bigram::kGroup, table.count - first);
  const char* records = table.reads->view(table.data + first * sizeof(Bigram::Pair), count * sizeof(Bigram::Pair));
  size_t low = 0, high = count;
  while (low < high) {
    size_t middle = low + (high - low) / 2;
    if (KeyAt(records + middle * sizeof(Bigram::Pair)) < key) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  const char* record = records + low * sizeof(Bigram::Pair);
  if (low == count || KeyAt(record) != key) return std::nullopt;  // past the group: a key above `key`
  float probability;
  std::memcpy(&probability, record + offsetof(Bigram::Pair, log10Probability), sizeof probability);
  return probability;
}
}  // namespace

std::optional<double> Bigram::log10Probability(uint32_t previous, uint32_t next) const {
  return Find(pairs_, static_cast<uint64_t>(previous) << 32 | next);
}

std::optional<double> Bigram::log10Probability(uint32_t first, uint32_t second, uint32_t next) const {
  return Find(triples_, TripleKey(first, second, next));
}

std::vector<std::string> Bigram::nextWords(const std::string& previous, size_t maxCount) const {
  if (maxCount == 0 || pairs_.count == 0 || pairs_.groups.empty()) return {};
  auto prevId = id(previous);
  if (!prevId) return {};
  const uint64_t prefix = static_cast<uint64_t>(*prevId) << 32;
  size_t group = std::upper_bound(pairs_.groups.begin(), pairs_.groups.end(), prefix) - pairs_.groups.begin();
  if (group > 0) --group;

  constexpr size_t kMaxScan = 2048;
  std::vector<std::pair<float, uint32_t>> scored;
  scored.reserve(std::min<size_t>(maxCount * 4, 128));
  size_t scanned = 0;
  bool passed = false;
  for (; group < pairs_.groups.size() && !passed && scanned < kMaxScan; ++group) {
    const size_t first = group * kGroup;
    const size_t count = std::min(kGroup, pairs_.count - first);
    const char* records = pairs_.reads->view(pairs_.data + first * sizeof(Pair), count * sizeof(Pair));
    size_t i = 0;
    if (KeyAt(records) < prefix) {
      size_t low = 0, high = count;
      while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (KeyAt(records + mid * sizeof(Pair)) < prefix) low = mid + 1;
        else high = mid;
      }
      i = low;
    }
    for (; i < count && scanned < kMaxScan; ++i) {
      const char* rec = records + i * sizeof(Pair);
      const uint64_t key = KeyAt(rec);
      const uint32_t prev = static_cast<uint32_t>(key >> 32);
      if (prev != *prevId) {
        if (prev > *prevId) passed = true;
        break;
      }
      ++scanned;
      const uint32_t nextId = static_cast<uint32_t>(key & 0xffffffffu);
      if (nextId >= offsets_.size()) continue;
      if (word(nextId).empty()) continue;
      float prob = 0.0f;
      std::memcpy(&prob, rec + offsetof(Pair, log10Probability), sizeof prob);
      scored.emplace_back(prob, nextId);
    }
  }
  if (scored.empty()) return {};
  const size_t take = std::min(maxCount, scored.size());
  std::partial_sort(scored.begin(), scored.begin() + static_cast<ptrdiff_t>(take), scored.end(),
                    [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> out;
  out.reserve(take);
  for (size_t i = 0; i < take; ++i) out.emplace_back(word(scored[i].second));
  return out;
}

}  // namespace ProjectKey
