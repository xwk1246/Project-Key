// On-demand speech inference helper (Contents/Helpers/ProjectKeySpeech on macOS, projectkey-speech beside
// the Fcitx5 addon on Linux): hosts llama.cpp, mtmd and ggml outside the input method process so ProjectKey
// pays zero memory when dictation is off, and releases all model memory back to the OS as soon as dictation
// is turned off or the IME exits.
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "speech/SpeechModel.h"
#include "speech/SpeechProtocol.h"

int main(int argc, char* argv[]) {
  signal(SIGPIPE, SIG_IGN);
  // Claim stdout for binary IPC before llama.cpp or ggml can print anything to it.
  int outFd = dup(STDOUT_FILENO);
  if (outFd < 0) return 1;
  dup2(STDERR_FILENO, STDOUT_FILENO);

  if (argc < 3) {
    ProjectKey::SpeechIPC::WriteI32(outFd, 0);
    close(outFd);
    return 1;
  }

  std::string dir = argv[1];
  int threads = std::clamp(std::atoi(argv[2]), 1, 16);

  // A request that comes while another is transcribed takes its place (SpeechIPC::Ask), as does the end of them all.
  auto superseded = [] {
    pollfd input{STDIN_FILENO, POLLIN, 0};
    return poll(&input, 1, 0) > 0;
  };
  ProjectKey::SpeechModel model;
  if (!model.load(dir, threads, superseded) || model.sampleRate() <= 0) {
    ProjectKey::SpeechIPC::WriteI32(outFd, 0);
    close(outFd);
    return 1;
  }

  if (!ProjectKey::SpeechIPC::WriteI32(outFd, static_cast<int32_t>(model.sampleRate()))) {
    close(outFd);
    return 0;
  }

  std::vector<float> samples;
  std::vector<std::string> words;
  while (ProjectKey::SpeechIPC::ReadRequest(STDIN_FILENO, samples, words)) {
    std::string text = samples.empty() ? std::string() : model.transcribe(samples, words);
    if (!ProjectKey::SpeechIPC::WriteResponse(outFd, text)) break;
  }

  close(outFd);
  return 0;
}
