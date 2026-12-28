// The microphone, for dictation (SpeechModel.h): records the default input device while the
// dictation key is held, through miniaudio (vendored by llama.cpp), which opens the system's audio
// at run time (PulseAudio or PipeWire, Core Audio, WASAPI). Only platforms built with llama.cpp
// compile this file.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace ProjectKey {

class Microphone {
 public:
  Microphone();
  ~Microphone();
  Microphone(const Microphone&) = delete;
  Microphone& operator=(const Microphone&) = delete;

  // The names of the microphones the system offers, without its loopbacks of what plays, for choosing
  // one to start with.
  static std::vector<std::string> Names();
  // Starts recording mono samples at sampleRate from the microphone of that name, or the system's
  // default when it is empty or not among Names, dropping any earlier recording; false when there is
  // no microphone or it cannot be opened (or, on macOS, the user has not allowed it).
  bool start(int sampleRate, const std::string& name = {});
  // Stops and returns what was recorded, at most kDictationLimit (Controller.h) and without the
  // silence at either end (TrimSilence); empty when it was not recording or nothing was said.
  std::vector<float> stop();
  // What was recorded from sample from on (DictationPreview::next), going on recording; empty before there are
  // least samples in all. On the same thread as level.
  std::vector<float> since(size_t from, size_t least) const;
  // The RMS level of what it heard last, 0 to 1, for the bars (Controller::dictationTick); 0 when
  // not recording. On the thread that starts and stops it.
  float level() const;

 private:
  struct Device;
  std::unique_ptr<Device> device_;
};

}  // namespace ProjectKey
