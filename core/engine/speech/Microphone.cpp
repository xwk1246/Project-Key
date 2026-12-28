#include "speech/Microphone.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string_view>

#include "speech/Dictation.h"

// Its own copy of miniaudio with the device API that mtmd's leaves out; static, so the two never clash.
#define MINIAUDIO_IMPLEMENTATION
#define MA_API static
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define ma_atomic_global_lock projectkey_ma_atomic_global_lock  // the one global MA_API does not make static
#include "miniaudio/miniaudio.h"

namespace ProjectKey {

struct Microphone::Device {
  ma_context context;
  ma_device device;
  std::mutex mutex;
  std::vector<float> samples;
  size_t limit = 0;
  int sampleRate = 0;
  std::atomic<float> level{0};
  bool contextReady = false;
  bool opened = false;
  ~Device() {
    if (opened) ma_device_uninit(&device);
    if (contextReady) ma_context_uninit(&context);
  }

  static void Received(ma_device* device, void*, const void* input, ma_uint32 frames) {
    auto* self = static_cast<Device*>(device->pUserData);
    const float* in = static_cast<const float*>(input);
    float energy = 0;
    for (ma_uint32 i = 0; i < frames; i++) energy += in[i] * in[i];
    if (frames) self->level = std::sqrt(energy / static_cast<float>(frames));
    std::lock_guard<std::mutex> lock(self->mutex);
    size_t room = self->limit - std::min(self->limit, self->samples.size());
    self->samples.insert(self->samples.end(), in, in + std::min<size_t>(frames, room));
  }
};

Microphone::Microphone() = default;
Microphone::~Microphone() = default;

// PulseAudio's (and PipeWire's) monitor sources record what the speakers play: not microphones.
static bool IsMonitor(const ma_context& context, const ma_device_info& info) {
  return context.backend == ma_backend_pulseaudio && std::string_view(info.id.pulse).ends_with(".monitor");
}

std::vector<std::string> Microphone::Names() {
  ma_context context;
  if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return {};
  std::vector<std::string> names;
  ma_device_info* captures = nullptr;
  ma_uint32 count = 0;
  if (ma_context_get_devices(&context, nullptr, nullptr, &captures, &count) == MA_SUCCESS) {
    for (ma_uint32 i = 0; i < count; i++) {
      if (!IsMonitor(context, captures[i])) names.push_back(captures[i].name);
    }
  }
  ma_context_uninit(&context);
  return names;
}

bool Microphone::start(int sampleRate, const std::string& name) {
  device_.reset();
  auto device = std::make_unique<Device>();
  device->limit = static_cast<size_t>(sampleRate) * kDictationLimit.count();
  device->sampleRate = sampleRate;
  device->samples.reserve(device->limit);
  ma_device_config config = ma_device_config_init(ma_device_type_capture);
  config.capture.format = ma_format_f32;
  config.capture.channels = 1;
  config.sampleRate = static_cast<ma_uint32>(sampleRate);
  config.dataCallback = Device::Received;
  config.pUserData = device.get();
  if (ma_context_init(nullptr, 0, nullptr, &device->context) != MA_SUCCESS) return false;
  device->contextReady = true;
  ma_device_info* captures = nullptr;
  ma_uint32 count = 0;
  if (!name.empty() && ma_context_get_devices(&device->context, nullptr, nullptr, &captures, &count) == MA_SUCCESS) {
    for (ma_uint32 i = 0; i < count; i++) {
      if (name == captures[i].name) config.capture.pDeviceID = &captures[i].id;
    }
  }
  if (ma_device_init(&device->context, &config, &device->device) != MA_SUCCESS) return false;
  device->opened = true;
  if (ma_device_start(&device->device) != MA_SUCCESS) return false;
  device_ = std::move(device);
  return true;
}

std::vector<float> Microphone::stop() {
  if (!device_) return {};
  ma_device_stop(&device_->device);
  std::vector<float> samples;
  {
    std::lock_guard<std::mutex> lock(device_->mutex);
    samples = std::move(device_->samples);
  }
  int sampleRate = device_->sampleRate;
  device_.reset();
  return TrimSilence(samples, sampleRate);
}

std::vector<float> Microphone::since(size_t from, size_t least) const {
  if (!device_) return {};
  std::lock_guard<std::mutex> lock(device_->mutex);
  const std::vector<float>& samples = device_->samples;
  if (samples.size() < least || samples.size() <= from) return {};
  return {samples.begin() + static_cast<std::ptrdiff_t>(from), samples.end()};
}

float Microphone::level() const { return device_ ? device_->level.load() : 0; }

}  // namespace ProjectKey
