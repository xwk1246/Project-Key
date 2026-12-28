// Dictation state and audio/text helpers shared by Microphone and Controller without coupling
// audio capture to the full input controller or composer.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "common/Utf8.h"

namespace ProjectKey {

inline constexpr int kSpeechSampleRate = 16000;  // what both speech models record in (SpeechModel::sampleRate)

// Dictation under way, shared by the sessions as the one microphone and speech model are
// (Controller::dictationKey).
struct DictationState {
  enum Phase {
    kIdle,
    kHolding,       // recording while the key is held
    kHandsFree,     // recording after a double tap, until the key is pressed again
    kTranscribing,  // until Controller::insertDictation
  } phase = kIdle;
  std::chrono::steady_clock::time_point since;   // recording started
  std::chrono::steady_clock::time_point tapped;  // a tap ended: a press soon after records hands-free
  float level = 0;          // the bars', smoothed from the microphone's
  bool heard = false;       // the microphone rose above kSilentLevel since recording started
  bool confirming = false;  // Escape once in a long hands-free recording: a second cancels it
  // False once the app ended the preview's marked text itself (Controller::dictationPreviewEnded). Some apps keep
  // that as text, so another preview could be left in the document as well.
  bool previews = true;
};

// The longest recording: dictation stops and transcribes at it.
inline constexpr std::chrono::seconds kDictationLimit{60};
// The microphone's RMS level (Microphone::level) below which nothing is being said.
inline constexpr float kSilentLevel = 0.006f;  // about -44 dBFS

// A transcription without the fillers said between clauses (嗯、呃、欸), and without spaces at its end;
// one that is nothing but a filler stays as it is.
inline std::string CleanDictation(const std::string& text) {
  auto isFiller = [](char32_t c) { return c == U'嗯' || c == U'呃' || c == U'欸'; };
  auto isBreak = [](char32_t c) {
    return c == U'，' || c == U'。' || c == U'、' || c == U'！' || c == U'？' || c == U'；' || c == U'：' || c == ',' ||
           c == '.' || c == '!' || c == '?' || c == ' ';
  };
  std::string out;
  bool clauseStart = true;
  for (size_t i = 0; i < text.size();) {
    size_t start = i;
    char32_t c = NextCodePoint(text, i);
    if (clauseStart && isFiller(c)) {
      size_t end = i;
      while (end < text.size()) {
        size_t next = end;
        char32_t following = NextCodePoint(text, next);
        if (!isFiller(following) && !isBreak(following)) break;
        end = next;
      }
      i = end;
      continue;
    }
    if (isBreak(c) && out.empty()) continue;
    clauseStart = isBreak(c);
    out.append(text, start, i - start);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out.empty() && !text.empty() ? text : out;
}

// The energy of every 10 ms of a recording, averaged over the 300 ms around it: lowest in the middle of a pause.
inline std::vector<double> SmoothedEnergy(const std::vector<float>& samples, int sampleRate) {
  const size_t hop = static_cast<size_t>(sampleRate) / 100;
  std::vector<double> energy(samples.size() / hop);
  for (size_t f = 0; f < energy.size(); f++) {
    double sum = 0;
    for (size_t i = f * hop; i < (f + 1) * hop; i++) sum += double(samples[i]) * samples[i];
    energy[f] = sum / static_cast<double>(hop);
  }
  std::vector<double> smooth(energy.size());  // numpy convolve mode='same', as BlackBear's upstream cuts
  for (size_t f = 0; f < energy.size(); f++) {
    double sum = 0;
    for (int j = -15; j < 15; j++) {
      std::ptrdiff_t at = static_cast<std::ptrdiff_t>(f) + j;
      if (at >= 0 && at < static_cast<std::ptrdiff_t>(energy.size())) sum += energy[static_cast<size_t>(at)];
    }
    smooth[f] = sum / 30;
  }
  return smooth;
}

// A recording without its silence at either end (kSilentLevel, in 20 ms frames), keeping a little
// around what was said; empty when it is silent throughout.
inline std::vector<float> TrimSilence(const std::vector<float>& samples, int sampleRate) {
  if (sampleRate <= 0 || samples.empty()) return {};
  const size_t frame = static_cast<size_t>(sampleRate) / 50;  // 20 ms
  const size_t before = static_cast<size_t>(sampleRate) / 5, after = static_cast<size_t>(sampleRate) * 3 / 10;
  size_t first = samples.size(), last = 0;
  for (size_t start = 0; frame && start < samples.size(); start += frame) {
    size_t end = std::min(start + frame, samples.size());
    double energy = 0;
    for (size_t i = start; i < end; i++) energy += samples[i] * samples[i];
    if (std::sqrt(energy / static_cast<double>(end - start)) <= kSilentLevel) continue;
    first = std::min(first, start);
    last = end;
  }
  if (first >= last) return {};
  first = first > before ? first - before : 0;
  last = std::min(last + after, samples.size());
  return {samples.begin() + static_cast<std::ptrdiff_t>(first), samples.begin() + static_cast<std::ptrdiff_t>(last)};
}

}  // namespace ProjectKey
