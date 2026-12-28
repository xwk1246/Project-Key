// Length-prefixed binary protocol between ProjectKey and its speech helper (SpeechHelper.cpp)
// over a dedicated stdin/stdout pipe pair.
#pragma once

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <unistd.h>

#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace ProjectKey::SpeechIPC {

constexpr uint32_t kMaxSamples = 16000u * 120u;  // generous cap above kDictationLimit (60s @ 16 kHz)
constexpr uint32_t kMaxWords = 4096u;
constexpr uint32_t kMaxWordBytes = 1024u;
constexpr uint32_t kMaxTextBytes = 1u << 20;

inline bool ReadExact(int fd, void* dst, size_t size) {
  auto* p = static_cast<uint8_t*>(dst);
  while (size > 0) {
    ssize_t n = read(fd, p, size);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    p += static_cast<size_t>(n);
    size -= static_cast<size_t>(n);
  }
  return true;
}

inline bool WriteExact(int fd, const void* src, size_t size) {
  const auto* p = static_cast<const uint8_t*>(src);
  while (size > 0) {
    ssize_t n = write(fd, p, size);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    p += static_cast<size_t>(n);
    size -= static_cast<size_t>(n);
  }
  return true;
}

inline bool WriteU32(int fd, uint32_t v) { return WriteExact(fd, &v, sizeof(v)); }
inline bool ReadU32(int fd, uint32_t& v) { return ReadExact(fd, &v, sizeof(v)); }
inline bool WriteI32(int fd, int32_t v) { return WriteExact(fd, &v, sizeof(v)); }
inline bool ReadI32(int fd, int32_t& v) { return ReadExact(fd, &v, sizeof(v)); }

inline bool WriteRequest(int fd, const std::vector<float>& samples, const std::vector<std::string>& words) {
  if (samples.size() > kMaxSamples || words.size() > kMaxWords) return false;
  uint32_t sampleCount = static_cast<uint32_t>(samples.size());
  if (!WriteU32(fd, sampleCount)) return false;
  if (sampleCount > 0 && !WriteExact(fd, samples.data(), static_cast<size_t>(sampleCount) * sizeof(float))) return false;
  uint32_t wordCount = static_cast<uint32_t>(words.size());
  if (!WriteU32(fd, wordCount)) return false;
  for (const std::string& word : words) {
    if (word.size() > kMaxWordBytes) return false;
    uint32_t len = static_cast<uint32_t>(word.size());
    if (!WriteU32(fd, len)) return false;
    if (len > 0 && !WriteExact(fd, word.data(), len)) return false;
  }
  return true;
}

inline bool ReadRequest(int fd, std::vector<float>& samples, std::vector<std::string>& words) {
  uint32_t sampleCount = 0;
  if (!ReadU32(fd, sampleCount) || sampleCount > kMaxSamples) return false;
  samples.resize(sampleCount);
  if (sampleCount > 0 && !ReadExact(fd, samples.data(), static_cast<size_t>(sampleCount) * sizeof(float))) return false;
  uint32_t wordCount = 0;
  if (!ReadU32(fd, wordCount) || wordCount > kMaxWords) return false;
  words.clear();
  words.reserve(wordCount);
  for (uint32_t i = 0; i < wordCount; i++) {
    uint32_t len = 0;
    if (!ReadU32(fd, len) || len > kMaxWordBytes) return false;
    std::string word(len, '\0');
    if (len > 0 && !ReadExact(fd, word.data(), len)) return false;
    words.push_back(std::move(word));
  }
  return true;
}

inline bool WriteResponse(int fd, const std::string& text) {
  if (text.size() > kMaxTextBytes) return false;
  uint32_t len = static_cast<uint32_t>(text.size());
  return WriteU32(fd, len) && (len == 0 || WriteExact(fd, text.data(), len));
}

inline bool ReadResponse(int fd, std::string& text) {
  uint32_t len = 0;
  if (!ReadU32(fd, len) || len > kMaxTextBytes) return false;
  text.assign(len, '\0');
  return len == 0 || ReadExact(fd, text.data(), len);
}

// Has the helper transcribe samples; false when it is gone. Once superseded, it returns at once with no text and
// owed set: the next Ask makes the helper abandon this one, and reads off the answer owed before its own.
inline bool Ask(int toHelper, int fromHelper, const std::vector<float>& samples, const std::vector<std::string>& words,
                std::string& text, bool& owed, const std::function<bool()>& superseded) {
  if (!WriteRequest(toHelper, samples, words)) return false;
  if (owed && !ReadResponse(fromHelper, text)) return false;
  owed = false;
  text.clear();
  pollfd answer{fromHelper, POLLIN, 0};
  while (poll(&answer, 1, 10) <= 0) {
    if (!superseded()) continue;
    owed = true;
    return true;
  }
  return ReadResponse(fromHelper, text);
}

}  // namespace ProjectKey::SpeechIPC
