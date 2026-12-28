// BlackBear-ASR (OpenFormosa, Apache-2.0), one of the speech models SpeechModel runs: a streaming acoustic
// encoder trained from scratch whose 12.5 Hz output is read by Barbet, a 1.1B language model of Mamba2 and
// attention layers, which writes what was said in Taiwanese Mandarin. Run on the CPU with ggml as the
// upstream PyTorch code computes it offline (blackbear_ice.api.BlackBearASR.transcribe); the files are
// made by tools/speech-model/convert_blackbear.py.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace ProjectKey {

class BlackBear {
 public:
  ~BlackBear();
  BlackBear(const BlackBear&) = delete;
  BlackBear& operator=(const BlackBear&) = delete;

  // Whether the encoder file (UTF-8 path) is BlackBear's rather than another model's.
  static bool Recognizes(const std::string& encoderPath);
  // The model in folder dir (UTF-8): kFileName and kEncoderFileName of SpeechModel. nullptr if they
  // cannot be read. abandoned(data), asked throughout a transcription, ends it early once true; drop what it returns then.
  static std::unique_ptr<BlackBear> Load(const std::string& dir, int threads, bool (*abandoned)(void*) = nullptr, void* data = nullptr);

  // What was said in 16 kHz mono samples from -1 to 1; words, the user's own, bias the spelling.
  // Empty when nothing was said. One call at a time.
  std::string transcribe(const std::vector<float>& samples, const std::vector<std::string>& words);
  // The audio embeddings Barbet reads, [frames][1536] row by row; for tests against the upstream code.
  std::vector<float> audioEmbeddings(const std::vector<float>& samples);

  static constexpr int kSampleRate = 16000;
  static constexpr char kFileName[] = "speech.gguf";
  static constexpr char kEncoderFileName[] = "speech-encoder.gguf";

 private:
  BlackBear();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ProjectKey
