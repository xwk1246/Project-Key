// What to transcribe while a recording goes on, so that what was said shows before it ends
// (Controller::previewDictation). A transcription takes longer the longer the recording is, so only the last
// seconds are read again; what came before a pause in them is read once more and kept. The whole recording is
// still transcribed when it ends, and that is what gets typed.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

#include "speech/Dictation.h"

namespace ProjectKey {

class DictationPreview {
 public:
  // The samples to transcribe now, whose text goes to said; empty while the last ones are being transcribed, or
  // when nothing was said since. microphone is a Microphone, recording.
  template <class Recorder>
  std::vector<float> next(const Recorder& microphone) {
    if (asked_) return {};
    std::vector<float> samples = microphone.since(from_, heard_ + kStep);
    if (samples.empty()) return {};
    settling_ = samples.size() > kLongest ? pause(samples) : 0;
    if (settling_) samples.resize(settling_);
    else heard_ = from_ + samples.size();
    samples = TrimSilence(samples, kSpeechSampleRate);
    if (settling_ && samples.empty()) settle({});
    // Trimmed to the length of the last: only silence since.
    if (samples.empty() || (!settling_ && samples.size() == spoken_)) return {};
    if (!settling_) spoken_ = samples.size();
    asked_ = true;
    return samples;
  }
  // The text of the samples next gave; what was said so far.
  std::string said(const std::string& text) {
    asked_ = false;
    if (settling_) settle(text);
    else shown_ = join(settled_, text);
    return shown_;
  }

 private:
  static constexpr size_t kStep = kSpeechSampleRate / 2;                                  // new samples worth reading
  static constexpr size_t kLongest = kSpeechSampleRate * 8;                               // read again as a whole
  static constexpr size_t kEarliest = kSpeechSampleRate * 3, kLatest = kSpeechSampleRate * 7;  // where to cut longer

  static size_t pause(const std::vector<float>& samples) {
    constexpr size_t hop = kSpeechSampleRate / 100;
    std::vector<double> energy = SmoothedEnergy(samples, kSpeechSampleRate);
    auto quietest = std::min_element(energy.begin() + kEarliest / hop, energy.begin() + kLatest / hop);
    return static_cast<size_t>(quietest - energy.begin()) * hop;
  }
  // English words on either side of a cut keep the space a transcription is trimmed of.
  static std::string join(const std::string& before, const std::string& after) {
    if (before.empty() || after.empty()) return before + after;
    bool words = static_cast<unsigned char>(before.back()) < 0x80 && std::isalnum(static_cast<unsigned char>(after.front()));
    return before + (words ? " " : "") + after;
  }
  void settle(const std::string& text) {
    settled_ = join(settled_, text);
    from_ += settling_;
    settling_ = spoken_ = 0;
    heard_ = from_;  // the rest is due at once
  }

  bool asked_ = false;
  size_t from_ = 0;      // where in the recording what is still read again starts
  size_t heard_ = 0;     // how much of the recording was read
  size_t settling_ = 0;  // the samples being read for the last time; 0 for none
  size_t spoken_ = 0;    // what was last read, without the silence around it
  std::string settled_;  // what was said before from_
  std::string shown_;    // kept while settling, which reads less than was shown
};

}  // namespace ProjectKey
