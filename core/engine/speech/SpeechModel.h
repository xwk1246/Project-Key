// The speech model (語音模型) for dictation (Setting::kDictation), which the settings windows download
// apart from the models, a GGUF file with its audio encoder in a second one: BlackBear-ASR
// (BlackBear.h), run with ggml, or Qwen3-ASR 0.6B, run by llama.cpp's mtmd, both on the CPU; the
// encoder file says which. The platforms record while the dictation key is held
// (Controller::dictationKey) and transcribe on a thread of their own, since it takes a fraction of
// the recording's length. Only platforms built with llama.cpp compile this file.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ProjectKey {

class BlackBear;

class SpeechModel {
 public:
  SpeechModel();
  ~SpeechModel();
  SpeechModel(const SpeechModel&) = delete;
  SpeechModel& operator=(const SpeechModel&) = delete;

  // The model in folder dir (UTF-8), as a release downloads it (kFileName, kEncoderFileName). A transcription
  // under way asks abandoned often, on its own thread, and gives up once true: a recording that has ended does
  // not wait for the preview of what was said before (DictationPreview).
  bool load(const std::string& dir, int threads, std::function<bool()> abandoned);
  bool isLoaded() const;
  // The rate, in samples per second, the recording must be in (16 kHz for both).
  int sampleRate() const;
  // What was said in mono samples from -1 to 1, in Traditional Chinese as Taiwan writes it. words, the
  // user's own words (DictationWords), bias it toward their spelling. Empty when nothing was
  // recognized or it failed. One call at a time.
  std::string transcribe(const std::vector<float>& samples, const std::vector<std::string>& words);

  // Its files in a downloaded release's folder, kept as the models' are (NewestDownload, Models.h).
  static constexpr char kFileName[] = "speech.gguf";
  static constexpr char kEncoderFileName[] = "speech-encoder.gguf";

 private:
  struct Llama;
  std::function<bool()> abandoned_;  // before the models, which hold on to it
  std::unique_ptr<Llama> llama_;
  std::unique_ptr<BlackBear> blackbear_;
};

}  // namespace ProjectKey
