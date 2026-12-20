#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace ProjectKey {

// Keys pack at most three 21-bit code points. Separate arrays avoid padding
// every 64-bit key and 32-bit count to 16 bytes. Zero is a valid key and count.
template <typename Key>
class PersonalCounts {
 public:
  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  void clear() {
    keys_.clear();
    counts_.clear();
    size_ = 0;
  }

  uint32_t get(Key key) const {
    if (empty() || key >= kRemoved) return 0;
    size_t i = slot(key);
    return keys_[i] == key ? counts_[i] : 0;
  }

  void add(Key key, uint32_t count) {
    assert(key < kRemoved);  // the two largest keys mark empty and removed slots
    if (keys_.empty()) grow(8);
    size_t i = slot(key);
    if (keys_[i] == key) {
      counts_[i] += count;
      return;
    }
    if (size_ >= keys_.size() * 3 / 4) {
      grow(keys_.size() * 2);
      i = slot(key);
    }
    keys_[i] = key;
    counts_[i] = count;
    ++size_;
  }

  // Only used by forget(), which rebuilds after the batch. Keep probe
  // chains intact until then, even when the batch includes duplicates.
  bool markRemoved(Key key) {
    if (empty()) return false;
    size_t i = slot(key);
    if (keys_[i] != key) return false;
    keys_[i] = kRemoved;
    --size_;
    return true;
  }

  template <typename Visit>
  void each(Visit visit) const {
    for (size_t i = 0; i < keys_.size(); ++i) {
      if (keys_[i] < kRemoved) visit(keys_[i], counts_[i]);
    }
  }

 private:
  static constexpr Key kEmpty = std::numeric_limits<Key>::max();
  static constexpr Key kRemoved = kEmpty - 1;

  size_t slot(Key key) const {
    // MurmurHash3 finalizer mixes the high context bits into the index.
    uint64_t h = key;
    h = (h ^ (h >> 33)) * 0xff51afd7ed558ccdULL;
    h = (h ^ (h >> 33)) * 0xc4ceb9fe1a85ec53ULL;
    const size_t mask = keys_.size() - 1;
    size_t i = (h ^ (h >> 33)) & mask;
    while (keys_[i] != kEmpty && keys_[i] != key) i = (i + 1) & mask;
    return i;
  }

  void grow(size_t capacity) {
    PersonalCounts larger;
    larger.keys_.assign(capacity, kEmpty);
    larger.counts_.resize(capacity);
    each([&](Key key, uint32_t count) { larger.add(key, count); });
    keys_.swap(larger.keys_);
    counts_.swap(larger.counts_);
  }

  std::vector<Key> keys_;
  std::vector<uint32_t> counts_;
  size_t size_ = 0;
};

}  // namespace ProjectKey
