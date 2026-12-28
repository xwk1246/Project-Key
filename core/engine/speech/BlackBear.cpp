#include "speech/BlackBear.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <numeric>

#include "common/Utf8.h"
#include "speech/Dictation.h"
#include "ggml-alloc.h"
#include "ggml-backend.h"
#include "ggml-cpu.h"
#include "ggml.h"
#include "gguf.h"
#include "llama.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __GLIBC__
#include <malloc.h>  // malloc_trim
#endif

namespace ProjectKey {

namespace {

constexpr int kMaxOutputTokens = 448;       // as upstream transcribe()
constexpr double kSinglePassSeconds = 30;   // the model saw windows of at most 30 s; longer recordings are cut
constexpr double kWindowSeconds = 25, kMinWindowSeconds = 10, kWindowPad = 0.2;
constexpr int kResampleRadius = 16;         // blackbear_ice.frontend.StatefulResampler
constexpr int kGraphNodes = 8192;
constexpr double kPi = 3.14159265358979323846;

// A file mapped read-only, so the weights are pages the system can drop and read again.
class Mapping {
 public:
  explicit Mapping(const std::filesystem::path& path) {
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER length;
    HANDLE mapping = GetFileSizeEx(file, &length) ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    CloseHandle(file);
    if (!mapping) return;
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping);
    if (!view) return;
    data_ = static_cast<uint8_t*>(view);
    size_ = static_cast<size_t>(length.QuadPart);
#else
    int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) return;
    struct stat info;
    void* view = fstat(file, &info) == 0 ? mmap(nullptr, info.st_size, PROT_READ, MAP_SHARED, file, 0) : MAP_FAILED;
    close(file);
    if (view == MAP_FAILED) return;
    data_ = static_cast<uint8_t*>(view);
    size_ = static_cast<size_t>(info.st_size);
#endif
  }
  ~Mapping() {
    if (!data_) return;
#ifdef _WIN32
    UnmapViewOfFile(data_);
#else
    munmap(data_, size_);
#endif
  }
  Mapping(const Mapping&) = delete;
  Mapping& operator=(const Mapping&) = delete;
  uint8_t* data() const { return data_; }
  size_t size() const { return size_; }

 private:
  uint8_t* data_ = nullptr;
  size_t size_ = 0;
};

// A GGUF file whose tensors point into its mapping.
class Weights {
 public:
  ~Weights() {
    if (buffer_) ggml_backend_buffer_free(buffer_);
    if (ctx_) ggml_free(ctx_);
    if (gguf_) gguf_free(gguf_);
  }
  bool open(const std::filesystem::path& path) {
    gguf_init_params params{/*no_alloc=*/true, &ctx_};
    gguf_ = gguf_init_from_file(Utf8(path).c_str(), params);
    if (!gguf_) return false;
    map_ = std::make_unique<Mapping>(path);
    size_t offset = gguf_get_data_offset(gguf_);
    if (!map_->data() || map_->size() < offset) return false;
    size_t avail = map_->size() - offset;
    size_t align = ggml_backend_buft_get_alignment(ggml_backend_cpu_buffer_type());
    if (align > 1 && (reinterpret_cast<uintptr_t>(map_->data() + offset) % align) != 0) return false;
    buffer_ = ggml_backend_cpu_buffer_from_ptr(map_->data() + offset, avail);
    if (!buffer_) return false;
    for (int64_t i = 0; i < gguf_get_n_tensors(gguf_); i++) {
      ggml_tensor* tensor = ggml_get_tensor(ctx_, gguf_get_tensor_name(gguf_, i));
      size_t at = gguf_get_tensor_offset(gguf_, i);
      if (!tensor) return false;
      size_t nbytes = ggml_nbytes(tensor);
      if (at > avail || nbytes > avail - at) return false;
      if (ggml_backend_tensor_alloc(buffer_, tensor, map_->data() + offset + at) != GGML_STATUS_SUCCESS) return false;
    }
    return true;
  }
  // Frees the file's key-value pairs once the load has read them: speech.gguf's tokenizer lists take 7 MB.
  void dropMetadata() {
    if (gguf_) gguf_free(gguf_);
    gguf_ = nullptr;
  }
  // nullptr when missing, which fails the load (Missing).
  ggml_tensor* get(const std::string& name) {
    ggml_tensor* tensor = ggml_get_tensor(ctx_, name.c_str());
    if (!tensor) missing_ = true;
    return tensor;
  }
  bool missing() const { return missing_; }
  int64_t key(const char* name) const { return gguf_find_key(gguf_, name); }
  uint32_t u32(const char* name) {
    int64_t id = key(name);
    if (id < 0 || gguf_get_kv_type(gguf_, id) != GGUF_TYPE_UINT32) { missing_ = true; return 0; }
    return gguf_get_val_u32(gguf_, id);
  }
  float f32(const char* name) {
    int64_t id = key(name);
    if (id < 0 || gguf_get_kv_type(gguf_, id) != GGUF_TYPE_FLOAT32) { missing_ = true; return 0; }
    return gguf_get_val_f32(gguf_, id);
  }
  std::string str(const char* name) {
    int64_t id = key(name);
    if (id < 0 || gguf_get_kv_type(gguf_, id) != GGUF_TYPE_STRING) { missing_ = true; return {}; }
    return gguf_get_val_str(gguf_, id);
  }
  std::vector<std::string> strings(const char* name) {
    int64_t id = key(name);
    if (id < 0 || gguf_get_kv_type(gguf_, id) != GGUF_TYPE_ARRAY || gguf_get_arr_type(gguf_, id) != GGUF_TYPE_STRING) { missing_ = true; return {}; }
    std::vector<std::string> out;
    for (size_t i = 0; i < gguf_get_arr_n(gguf_, id); i++) out.push_back(gguf_get_arr_str(gguf_, id, i));
    return out;
  }
  std::vector<int> ints(const char* name) {
    int64_t id = key(name);
    if (id < 0 || gguf_get_kv_type(gguf_, id) != GGUF_TYPE_ARRAY) { missing_ = true; return {}; }
    gguf_type type = gguf_get_arr_type(gguf_, id);
    const void* data = gguf_get_arr_data(gguf_, id);
    std::vector<int> out;
    for (size_t i = 0; i < gguf_get_arr_n(gguf_, id); i++) {
      if (type == GGUF_TYPE_INT32) out.push_back(static_cast<const int32_t*>(data)[i]);
      else if (type == GGUF_TYPE_UINT32) out.push_back(static_cast<int>(static_cast<const uint32_t*>(data)[i]));
      else if (type == GGUF_TYPE_INT64) out.push_back(static_cast<int>(static_cast<const int64_t*>(data)[i]));
      else { missing_ = true; return {}; }
    }
    return out;
  }

 private:
  gguf_context* gguf_ = nullptr;
  ggml_context* ctx_ = nullptr;
  std::unique_ptr<Mapping> map_;
  ggml_backend_buffer_t buffer_ = nullptr;
  bool missing_ = false;
};

struct Linear {
  ggml_tensor* w = nullptr;
  ggml_tensor* b = nullptr;
};

struct Block {
  Linear norm[5], ff1a, ff1b, ff2a, ff2b, qkv, out, readQuery, gamma, beta, gate, pointIn, pointOut, depthwise;
  ggml_tensor* slope = nullptr;  // -softplus(relative_slope), one per head
};

struct Layer {
  bool mamba = false;
  ggml_tensor *attnNorm, *ffnNorm, *gate, *up, *down;
  ggml_tensor *q = nullptr, *k = nullptr, *v = nullptr, *o = nullptr, *qNorm = nullptr, *kNorm = nullptr;
  ggml_tensor *ssmIn = nullptr, *conv = nullptr, *convB = nullptr, *dtB = nullptr, *a = nullptr, *d = nullptr, *ssmNorm = nullptr, *ssmOut = nullptr;
};

// A graph built and run once.
class Graph {
 public:
  Graph() {
    ggml_init_params params{ggml_tensor_overhead() * kGraphNodes + ggml_graph_overhead_custom(kGraphNodes, false), nullptr, true};
    ctx = ggml_init(params);
    graph = ggml_new_graph_custom(ctx, kGraphNodes, false);
  }
  ~Graph() { ggml_free(ctx); }
  Graph(const Graph&) = delete;
  Graph& operator=(const Graph&) = delete;
  ggml_tensor* input(ggml_type type, int64_t ne0, int64_t ne1 = 1, int64_t ne2 = 1) {
    ggml_tensor* t = ggml_new_tensor_3d(ctx, type, ne0, ne1, ne2);
    ggml_set_input(t);
    return t;
  }
  ggml_context* ctx;
  ggml_cgraph* graph;
};

ggml_tensor* Apply(ggml_context* ctx, const Linear& l, ggml_tensor* x) {
  ggml_tensor* y = ggml_mul_mat(ctx, l.w, x);
  return l.b ? ggml_add(ctx, y, l.b) : y;
}

ggml_tensor* LayerNorm(ggml_context* ctx, const Linear& l, ggml_tensor* x) {
  return ggml_add(ctx, ggml_mul(ctx, ggml_norm(ctx, x, 1e-5f), l.w), l.b);
}

ggml_tensor* Silu(ggml_context* ctx, ggml_tensor* x) { return ggml_silu(ctx, x); }

// blocks.CausalConv: x [in, frames] -> [out, ceil(frames / stride)], kernel [K, in, out].
ggml_tensor* CausalConv(ggml_context* ctx, const Linear& l, ggml_tensor* x, int stride) {
  int64_t k = l.w->ne[0], in = l.w->ne[1], out = l.w->ne[2];
  ggml_tensor* t = ggml_pad_ext(ctx, ggml_cont(ctx, ggml_transpose(ctx, x)), static_cast<int>(k - 1), 0, 0, 0, 0, 0, 0, 0);
  t = ggml_reshape_3d(ctx, t, t->ne[0], in, 1);
  ggml_tensor* columns = ggml_im2col(ctx, l.w, t, stride, 0, 0, 0, 1, 0, false, GGML_TYPE_F32);
  ggml_tensor* y = ggml_mul_mat(ctx, ggml_reshape_2d(ctx, l.w, k * in, out), ggml_reshape_2d(ctx, columns, k * in, columns->ne[1]));
  return ggml_add(ctx, y, l.b);
}

// A depthwise causal convolution (kernel [K, channels]) of x [channels, frames]: ggml_ssm_conv over K - 1 zeros of history.
ggml_tensor* DepthwiseConv(ggml_context* ctx, const Linear& l, ggml_tensor* x) {
  int64_t k = l.w->ne[0];
  ggml_tensor* t = ggml_pad_ext(ctx, ggml_cont(ctx, ggml_transpose(ctx, x)), static_cast<int>(k - 1), 0, 0, 0, 0, 0, 0, 0);
  t = ggml_reshape_3d(ctx, t, t->ne[0], t->ne[1], 1);
  ggml_tensor* y = ggml_ssm_conv(ctx, t, l.w);
  return ggml_add(ctx, ggml_reshape_2d(ctx, y, y->ne[0], y->ne[1]), l.b);
}

// training.twtrain.loops: does ids end in one stretch repeated without a break far more often than speech
// does? Returns the stretch's length and repeats, or 0.
std::pair<int, int> Loops(const std::vector<int>& ids, int longest = 64) {
  int n = static_cast<int>(ids.size());
  for (int p = 1; p <= std::min(longest, n / 5); p++) {
    int k = p == 1 ? 16 : p <= 3 ? 8 : 5;
    if (n < k * p) continue;
    bool repeated = true;
    for (int j = 0; j < (k - 1) * p && repeated; j++) repeated = ids[n - 1 - j] == ids[n - 1 - j - p];
    if (repeated) return {p, k};
  }
  return {0, 0};
}

// api.split_at_pauses: windows of at most kWindowSeconds, each cut in the middle of the quietest 300 ms of its
// last part, covering the recording.
std::vector<std::pair<size_t, size_t>> SplitAtPauses(const std::vector<float>& wave, int rate) {
  size_t n = wave.size(), size = static_cast<size_t>(kWindowSeconds * rate), hop = rate / 100;
  if (n <= static_cast<size_t>(kSinglePassSeconds * rate)) return {{0, n}};
  std::vector<double> smooth = SmoothedEnergy(wave, rate);
  std::vector<std::pair<size_t, size_t>> out;
  size_t start = 0;
  while (n - start > size) {
    size_t lo = (start + static_cast<size_t>(kMinWindowSeconds * rate)) / hop, hi = std::min((start + size) / hop, smooth.size());
    size_t cut = hi > lo ? (lo + (std::min_element(smooth.begin() + lo, smooth.begin() + hi) - smooth.begin() - lo)) * hop : start + size;
    out.push_back({start, cut});
    start = cut;
  }
  out.push_back({start, n});
  return out;
}

bool HasDigit(const std::string& word) {
  for (size_t i = 0; i < word.size();) {
    char32_t c = NextCodePoint(word, i);
    if ((c >= U'0' && c <= U'9') || (c >= U'０' && c <= U'９')) return true;
  }
  return false;
}

}  // namespace

struct BlackBear::Impl {
  Weights enc, lm;
  ggml_backend_t cpu = nullptr;
  ggml_gallocr_t alloc = nullptr;
  std::filesystem::path folder;
  const llama_vocab* vocab = nullptr;  // borrowed while the tokenizer is alive
#if defined(__APPLE__) && TARGET_OS_OSX
  // Keep the exact decoded bytes, including partial UTF-8 tokens. Rebuilding
  // llama's vocabulary on each utterance leaves fragmented malloc regions.
  std::string pieces;
  std::vector<size_t> offsets;
  std::vector<llama_token> defaultIds, promptIds, suffixIds;
  std::string lastPrompt;
#endif
  // The real DFT of a frame (1.4 MB), made for each transcription (makeDft) and freed after it (release).
  ggml_context* constCtx = nullptr;
  ggml_backend_buffer_t constBuffer = nullptr;
  ggml_tensor *dftCos = nullptr, *dftSin = nullptr;

  // encoder
  int rate, mels, win, hop, chunkMs, dim, heads, conditionerDim, lmDim;
  float bridgeScale;
  std::vector<int> blocksPerStage, leftWindowsMs;
  ggml_tensor *window, *melFilters;
  Linear inputConv, down[2], bridgeNorm, fc1, fc2;
  std::vector<std::vector<Block>> stages;
  std::map<std::string, std::vector<std::vector<std::pair<ggml_tensor*, ggml_tensor*>>>> instruction;  // language -> [stage][block] (k, v^T)

  // language model
  int nLayer, nEmbd, nHead, nHeadKv, headDim, nVocab, eos, ssmInner, ssmHeads, ssmGroups, ssmState, ssmConv, hotwordsMax;
  float ropeTheta, rmsEps, ssmNormEps;
  ggml_tensor *tokEmbd, *outputNorm;
  std::vector<Layer> layers;
  std::string prefix, middle, suffix, hotwords, noSpeech;
  std::map<std::string, std::string> instructions;  // language -> instruction text
  std::string language = "zh";

  // per transcription: the attention cache and the Mamba states
  ggml_context* stateCtx = nullptr;
  ggml_backend_buffer_t stateBuffer = nullptr;
  std::vector<ggml_tensor*> kCache, vCache, convState, ssmStateT;
  int nCtx = 0;

  ~Impl() {
    freeState();
    if (alloc) ggml_gallocr_free(alloc);
    freeDft();
    if (cpu) ggml_backend_free(cpu);
  }

  // The tokenizer, through llama.cpp: speech.gguf names the llama architecture for that alone. It holds
  // 30 MB, so it is read for each transcription (50 ms) rather than kept.
  llama_model* loadVocab() const {
    llama_model_params params = llama_model_default_params();
    params.vocab_only = true;
    return llama_model_load_from_file(Utf8(folder / BlackBear::kFileName).c_str(), params);
  }

  // What a transcription allocated (the caches, the graphs' buffer), and on glibc what was freed.
  void release() {
    freeState();
    freeDft();
    ggml_gallocr_free(alloc);
    alloc = ggml_gallocr_new(ggml_backend_get_default_buffer_type(cpu));
#ifdef __GLIBC__
    malloc_trim(0);
#endif
  }

  bool load(const std::filesystem::path& dir, int threads) {
    folder = dir;
    if (!enc.open(folder / BlackBear::kEncoderFileName) || !lm.open(folder / BlackBear::kFileName)) return false;
    rate = static_cast<int>(enc.u32("blackbear.sample_rate"));
    mels = static_cast<int>(enc.u32("blackbear.n_mels"));
    win = static_cast<int>(enc.u32("blackbear.win_length"));
    hop = static_cast<int>(enc.u32("blackbear.hop_length"));
    chunkMs = static_cast<int>(enc.u32("blackbear.chunk_ms"));
    dim = static_cast<int>(enc.u32("blackbear.model_dim"));
    heads = static_cast<int>(enc.u32("blackbear.heads"));
    conditionerDim = static_cast<int>(enc.u32("blackbear.conditioner_dim"));
    lmDim = static_cast<int>(enc.u32("blackbear.lm_dim"));
    bridgeScale = enc.f32("blackbear.bridge_scale");
    blocksPerStage = enc.ints("blackbear.blocks_per_stage");
    leftWindowsMs = enc.ints("blackbear.left_windows_ms");
    if (enc.missing() || blocksPerStage.size() != 3 || leftWindowsMs.size() != 3 || rate <= 0 || win <= 0 || hop <= 0) return false;
    window = enc.get("frontend.window");
    melFilters = enc.get("frontend.mel");
    auto linear = [](Weights& w, const std::string& name) { return Linear{w.get(name + ".w"), w.get(name + ".b")}; };
    inputConv = linear(enc, "input_conv");
    for (int i = 0; i < 2; i++) down[i] = linear(enc, "down." + std::to_string(i));
    bridgeNorm = linear(enc, "bridge.norm");
    fc1 = linear(enc, "bridge.fc1");
    fc2 = linear(enc, "bridge.fc2");
    std::vector<std::string> languages = enc.strings("blackbear.tasks");
    stages.resize(3);
    for (int s = 0; s < 3; s++) {
      for (int j = 0; j < blocksPerStage[s]; j++) {
        std::string pre = "stage." + std::to_string(s) + "." + std::to_string(j) + ".";
        Block b;
        for (int n = 0; n < 5; n++) b.norm[n] = linear(enc, pre + "norm" + std::to_string(n));
        b.ff1a = linear(enc, pre + "ff1a"); b.ff1b = linear(enc, pre + "ff1b");
        b.ff2a = linear(enc, pre + "ff2a"); b.ff2b = linear(enc, pre + "ff2b");
        b.qkv = linear(enc, pre + "qkv"); b.out = linear(enc, pre + "out");
        b.readQuery = linear(enc, pre + "read_query");
        b.gamma = linear(enc, pre + "gamma"); b.beta = linear(enc, pre + "beta"); b.gate = linear(enc, pre + "gate");
        b.pointIn = linear(enc, pre + "point_in"); b.pointOut = linear(enc, pre + "point_out");
        b.depthwise = linear(enc, pre + "depthwise");
        b.slope = enc.get(pre + "slope");
        stages[s].push_back(b);
        for (const std::string& language : languages) {
          std::string ins = "ins." + language + "." + std::to_string(s) + "." + std::to_string(j) + ".";
          auto& per = instruction[language];
          per.resize(3);
          per[s].push_back({enc.get(ins + "k"), enc.get(ins + "v")});
        }
      }
    }
    if (enc.missing()) return false;

    nLayer = static_cast<int>(lm.u32("blackbear.lm.n_layer"));
    nEmbd = static_cast<int>(lm.u32("blackbear.lm.n_embd"));
    nHead = static_cast<int>(lm.u32("blackbear.lm.n_head"));
    nHeadKv = static_cast<int>(lm.u32("blackbear.lm.n_head_kv"));
    headDim = static_cast<int>(lm.u32("blackbear.lm.head_dim"));
    nVocab = static_cast<int>(lm.u32("blackbear.lm.n_vocab"));
    eos = static_cast<int>(lm.u32("blackbear.lm.eos"));
    ssmInner = static_cast<int>(lm.u32("blackbear.lm.ssm_inner"));
    ssmHeads = static_cast<int>(lm.u32("blackbear.lm.ssm_heads"));
    ssmGroups = static_cast<int>(lm.u32("blackbear.lm.ssm_groups"));
    ssmState = static_cast<int>(lm.u32("blackbear.lm.ssm_state"));
    ssmConv = static_cast<int>(lm.u32("blackbear.lm.ssm_conv"));
    hotwordsMax = static_cast<int>(lm.u32("blackbear.lm.hotwords_max"));
    ropeTheta = lm.f32("blackbear.lm.rope_theta");
    rmsEps = lm.f32("blackbear.lm.rms_eps");
    ssmNormEps = lm.f32("blackbear.lm.ssm_norm_eps");
    std::vector<int> mamba = lm.ints("blackbear.lm.mamba");
    std::vector<std::string> lmLanguages = lm.strings("blackbear.lm.tasks"), texts = lm.strings("blackbear.lm.instructions");
    prefix = lm.str("blackbear.lm.prefix");
    middle = lm.str("blackbear.lm.middle");
    suffix = lm.str("blackbear.lm.suffix");
    hotwords = lm.str("blackbear.lm.hotwords");
    noSpeech = lm.str("blackbear.lm.no_speech");
    if (lm.missing() || static_cast<int>(mamba.size()) != nLayer || lmLanguages.size() != texts.size() || nEmbd != lmDim) return false;
    for (size_t i = 0; i < texts.size(); i++) instructions[lmLanguages[i]] = texts[i];
    if (!instructions.count(language) || !instruction.count(language)) return false;
    tokEmbd = lm.get("token_embd");
    outputNorm = lm.get("output_norm");
    for (int i = 0; i < nLayer; i++) {
      std::string pre = "blk." + std::to_string(i) + ".";
      Layer l;
      l.mamba = mamba[i] != 0;
      l.attnNorm = lm.get(pre + "attn_norm"); l.ffnNorm = lm.get(pre + "ffn_norm");
      l.gate = lm.get(pre + "ffn_gate"); l.up = lm.get(pre + "ffn_up"); l.down = lm.get(pre + "ffn_down");
      if (l.mamba) {
        l.ssmIn = lm.get(pre + "ssm_in"); l.conv = lm.get(pre + "ssm_conv1d"); l.convB = lm.get(pre + "ssm_conv1d_b");
        l.dtB = lm.get(pre + "ssm_dt_b"); l.a = lm.get(pre + "ssm_a"); l.d = lm.get(pre + "ssm_d");
        l.ssmNorm = lm.get(pre + "ssm_norm"); l.ssmOut = lm.get(pre + "ssm_out");
      } else {
        l.q = lm.get(pre + "attn_q"); l.k = lm.get(pre + "attn_k"); l.v = lm.get(pre + "attn_v"); l.o = lm.get(pre + "attn_o");
        l.qNorm = lm.get(pre + "attn_q_norm"); l.kNorm = lm.get(pre + "attn_k_norm");
      }
      layers.push_back(l);
    }
    if (lm.missing()) return false;
    enc.dropMetadata();
    lm.dropMetadata();
    llama_model* tokenizer = loadVocab();  // read once so a damaged file fails the load, not a transcription
    if (!tokenizer) return false;
#if defined(__APPLE__) && TARGET_OS_OSX
    vocab = llama_model_get_vocab(tokenizer);
    const int count = llama_vocab_n_tokens(vocab);
    offsets.reserve(count + 1);
    offsets.push_back(0);
    for (int id = 0; id < count; ++id) {
      char piece[256];
      int n = llama_token_to_piece(vocab, id, piece, sizeof piece, 0, false);
      if (n > 0) pieces.append(piece, n);
      offsets.push_back(pieces.size());
    }
    defaultIds = tokenize(prefix + instructions.at(language) + middle);
    suffixIds = tokenize(suffix);
    vocab = nullptr;
#endif
    llama_model_free(tokenizer);

    cpu = ggml_backend_cpu_init();
    if (!cpu) return false;
    ggml_backend_cpu_set_n_threads(cpu, threads);
    alloc = ggml_gallocr_new(ggml_backend_get_default_buffer_type(cpu));
    return true;
  }

  bool makeDft() {
    if (constBuffer) return true;
    int bins = win / 2 + 1;
    ggml_init_params params{ggml_tensor_overhead() * 4, nullptr, true};
    constCtx = ggml_init(params);
    dftCos = ggml_new_tensor_2d(constCtx, GGML_TYPE_F32, win, bins);
    dftSin = ggml_new_tensor_2d(constCtx, GGML_TYPE_F32, win, bins);
    constBuffer = ggml_backend_alloc_ctx_tensors(constCtx, cpu);
    if (!constBuffer) return false;
    std::vector<float> c(static_cast<size_t>(win) * bins), s(c.size());
    for (int f = 0; f < bins; f++) {
      for (int t = 0; t < win; t++) {
        double angle = 2 * kPi * double((static_cast<int64_t>(f) * t) % win) / win;
        c[static_cast<size_t>(f) * win + t] = static_cast<float>(std::cos(angle));
        s[static_cast<size_t>(f) * win + t] = static_cast<float>(std::sin(angle));
      }
    }
    ggml_backend_tensor_set(dftCos, c.data(), 0, ggml_nbytes(dftCos));
    ggml_backend_tensor_set(dftSin, s.data(), 0, ggml_nbytes(dftSin));
    return true;
  }

  void freeDft() {
    if (constBuffer) ggml_backend_buffer_free(constBuffer);
    if (constCtx) ggml_free(constCtx);
    constBuffer = nullptr;
    constCtx = nullptr;
    dftCos = dftSin = nullptr;
  }

  void freeState() {
    if (stateBuffer) ggml_backend_buffer_free(stateBuffer);
    if (stateCtx) ggml_free(stateCtx);
    stateBuffer = nullptr;
    stateCtx = nullptr;
    kCache.clear(); vCache.clear(); convState.clear(); ssmStateT.clear();
    nCtx = 0;
  }

  // Zeroed caches for a sequence of up to n positions.
  bool resetState(int n) {
    if (n > nCtx) {
      freeState();
      ggml_init_params params{ggml_tensor_overhead() * (4 * static_cast<size_t>(nLayer) + 1), nullptr, true};
      stateCtx = ggml_init(params);
      for (const Layer& l : layers) {
        if (l.mamba) {
          convState.push_back(ggml_new_tensor_2d(stateCtx, GGML_TYPE_F32, ssmConv - 1, ssmInner + 2 * ssmGroups * ssmState));
          ssmStateT.push_back(ggml_new_tensor_4d(stateCtx, GGML_TYPE_F32, ssmState, ssmInner / ssmHeads, ssmHeads, 1));
          kCache.push_back(nullptr); vCache.push_back(nullptr);
        } else {
          kCache.push_back(ggml_new_tensor_2d(stateCtx, GGML_TYPE_F16, headDim * nHeadKv, n));
          vCache.push_back(ggml_new_tensor_2d(stateCtx, GGML_TYPE_F16, headDim * nHeadKv, n));
          convState.push_back(nullptr); ssmStateT.push_back(nullptr);
        }
      }
      stateBuffer = ggml_backend_alloc_ctx_tensors(stateCtx, cpu);
      if (!stateBuffer) { freeState(); return false; }
      nCtx = n;
    }
    ggml_backend_buffer_clear(stateBuffer, 0);
    return true;
  }

  bool compute(Graph& g, ggml_tensor* out) {
    ggml_build_forward_expand(g.graph, out);
    if (!ggml_gallocr_alloc_graph(alloc, g.graph)) return false;
    return true;
  }

  // ---------------------------------------------------------------- the acoustic encoder

  // 16 kHz samples -> the encoder's 24 kHz grid (blackbear_ice.frontend.StatefulResampler at EOF):
  // windowed-sinc interpolation, as training/batched.polyphase_kernel computes it.
  std::vector<float> resample(const std::vector<float>& x, int src) const {
    int64_t n = static_cast<int64_t>(x.size());
    int64_t total = (n * rate + src - 1) / src;
    std::vector<float> y(static_cast<size_t>(total));
    if (src == rate) { std::copy(x.begin(), x.end(), y.begin()); return y; }
    int64_t g = std::gcd(static_cast<int64_t>(src), static_cast<int64_t>(rate)), q = rate / g;
    double cutoff = 0.95 * std::min(1.0, double(rate) / src);
    std::vector<std::vector<double>> phases(static_cast<size_t>(q));  // the filter of output i depends on i % q only
    for (int64_t r = 0; r < q; r++) {
      double pos = double(r) * src / rate, frac = pos - std::floor(pos), sum = 0;
      for (int k = -kResampleRadius + 1; k <= kResampleRadius; k++) {
        double d = frac - k, w = 0;
        if (std::abs(d) < kResampleRadius) {
          double xd = d * cutoff;
          w = cutoff * (xd == 0 ? 1.0 : std::sin(kPi * xd) / (kPi * xd)) * (0.5 + 0.5 * std::cos(kPi * d / kResampleRadius));
        }
        phases[r].push_back(w);
        sum += w;
      }
      for (double& w : phases[r]) w /= sum;
    }
    for (int64_t i = 0; i < total; i++) {
      int64_t center = static_cast<int64_t>(std::floor(double(i) * src / rate));
      const std::vector<double>& w = phases[i % q];
      double value = 0;
      for (int k = -kResampleRadius + 1; k <= kResampleRadius; k++) {
        int64_t at = center + k;
        if (at >= 0 && at < n) value += x[at] * w[k + kResampleRadius - 1];
      }
      y[i] = static_cast<float>(value);
    }
    return y;
  }

  // The 12.5 Hz audio embeddings of 16 kHz samples, [frames][lmDim].
  std::vector<float> encode(const std::vector<float>& samples) {
    if (!makeDft()) return {};
    // api.load_audio and Core.encode: int16, then back to [-1, 1).
    std::vector<float> wave(samples.size());
    for (size_t i = 0; i < samples.size(); i++) {
      float s = std::clamp(samples[i], -1.0f, 1.0f);
      wave[i] = static_cast<float>(static_cast<int16_t>(s * 32767.0f)) / 32768.0f;
    }
    const int src = kSampleRate;
    int64_t nSrc = static_cast<int64_t>(wave.size());
    std::vector<float> y = resample(wave, src);
    int64_t nOut = static_cast<int64_t>(y.size());
    if (nOut == 0) return {};
    // training/batched.frame_plan: 100 Hz frames, the last one zero padded, each with the end of what it
    // represents and the 640 ms chunk that emits it.
    int64_t full = nOut >= win ? (nOut - win) / hop + 1 : 0;
    int64_t frames = full + 1;
    std::vector<float> framed(static_cast<size_t>(frames * win), 0.0f);
    std::vector<float> hann(static_cast<size_t>(win));
    ggml_backend_tensor_get(window, hann.data(), 0, ggml_nbytes(window));
    std::vector<int64_t> repEnd(frames), chunk(frames);
    int64_t step = static_cast<int64_t>(chunkMs) * 24;
    for (int64_t f = 0; f < frames; f++) {
      int64_t start = f * hop, end = std::min(start + win, nOut);
      for (int64_t t = start; t < end; t++) framed[f * win + (t - start)] = y[t] * hann[t - start];
      bool complete = end - start == win;
      int64_t center = (std::max<int64_t>(end - 1, 0) * src) / rate;
      int64_t avail = (std::min(center + kResampleRadius + 1, nSrc) * rate + src - 1) / src;
      bool eof = !complete || center + kResampleRadius + 1 > nSrc;
      bool regular = !eof && avail <= (nOut / step) * step;
      chunk[f] = regular ? (avail + step - 1) / step : nOut / step + 1;
      repEnd[f] = end;
    }

    Graph g;
    ggml_context* ctx = g.ctx;
    ggml_tensor* in = g.input(GGML_TYPE_F32, win, frames);
    ggml_tensor* re = ggml_mul_mat(ctx, dftCos, in);
    ggml_tensor* im = ggml_mul_mat(ctx, dftSin, in);
    ggml_tensor* power = ggml_add(ctx, ggml_sqr(ctx, re), ggml_sqr(ctx, im));
    ggml_tensor* mel = ggml_log(ctx, ggml_clamp(ctx, ggml_mul_mat(ctx, melFilters, power), 1e-10f, FLT_MAX));
    mel = ggml_norm(ctx, mel, 1e-10f);  // per frame across mel bins, never across time
    ggml_tensor* x = CausalConv(ctx, inputConv, mel, 2);
    const std::vector<std::vector<std::pair<ggml_tensor*, ggml_tensor*>>>& ins = instruction.at(language);
    std::vector<std::pair<ggml_tensor*, std::vector<float>>> masks;  // inputs filled after allocation
    for (int s = 0; s < 3; s++) {
      if (s) x = CausalConv(ctx, down[s - 1], x, 2);
      int64_t length = x->ne[1], stride = int64_t(2) << s, left = static_cast<int64_t>(leftWindowsMs[s]) * rate / 1000;
      // training/batched.attention_geometry: a query sees the keys of its chunk and before, inside the left window;
      // delta is their distance in seconds (0 where not allowed), mask -inf where not allowed.
      std::vector<float> delta(static_cast<size_t>(length * length)), mask(delta.size());
      for (int64_t i = 0; i < length; i++) {
        int64_t qi = std::min(i * stride, frames - 1);
        for (int64_t j = 0; j < length; j++) {
          int64_t kj = std::min(j * stride, frames - 1);
          bool allowed = chunk[kj] <= chunk[qi] && repEnd[kj] >= repEnd[qi] - left;
          delta[i * length + j] = allowed ? static_cast<float>(std::abs(repEnd[qi] - repEnd[kj])) / 24000.0f : 0.0f;
          mask[i * length + j] = allowed ? 0.0f : -INFINITY;
        }
      }
      ggml_tensor* deltaT = g.input(GGML_TYPE_F32, length, length);
      ggml_tensor* maskT = g.input(GGML_TYPE_F32, length, length);
      masks.push_back({deltaT, std::move(delta)});
      masks.push_back({maskT, std::move(mask)});
      ggml_tensor* deltaH = ggml_repeat_4d(ctx, deltaT, length, length, heads, 1);
      for (size_t j = 0; j < stages[s].size(); j++) x = block(ctx, stages[s][j], ins[s][j], x, deltaH, maskT);
    }
    ggml_tensor* h = LayerNorm(ctx, bridgeNorm, x);
    h = ggml_gelu_erf(ctx, Apply(ctx, fc1, h));
    h = ggml_scale(ctx, Apply(ctx, fc2, h), bridgeScale);
    ggml_set_output(h);
    if (!compute(g, h)) return {};
    ggml_backend_tensor_set(in, framed.data(), 0, ggml_nbytes(in));
    for (auto& [tensor, data] : masks) ggml_backend_tensor_set(tensor, data.data(), 0, ggml_nbytes(tensor));
    if (ggml_backend_graph_compute(cpu, g.graph) != GGML_STATUS_SUCCESS) return {};
    std::vector<float> out(static_cast<size_t>(ggml_nelements(h)));
    ggml_backend_tensor_get(h, out.data(), 0, ggml_nbytes(h));
    return out;
  }

  // blocks.ICEBlock in query_gated mode (training/batched.block_forward); x [dim, frames].
  ggml_tensor* block(ggml_context* ctx, const Block& b, std::pair<ggml_tensor*, ggml_tensor*> ins, ggml_tensor* x, ggml_tensor* deltaH, ggml_tensor* mask) const {
    auto ff = [&](const Linear& first, const Linear& second, ggml_tensor* t) { return Apply(ctx, second, Silu(ctx, Apply(ctx, first, t))); };
    int64_t length = x->ne[1], hd = dim / heads;
    x = ggml_add(ctx, x, ggml_scale(ctx, ff(b.ff1a, b.ff1b, LayerNorm(ctx, b.norm[0], x)), 0.5f));
    ggml_tensor* n = LayerNorm(ctx, b.norm[1], x);
    ggml_tensor* qkv = Apply(ctx, b.qkv, n);
    auto part = [&](int i) { return ggml_view_2d(ctx, qkv, dim, length, qkv->nb[1], static_cast<size_t>(i) * dim * ggml_element_size(qkv)); };
    ggml_tensor *q = part(0), *k = part(1), *v = part(2);
    // What the instruction asks for, read by every frame.
    ggml_tensor* tq = Apply(ctx, b.readQuery, n);
    ggml_tensor* weights = ggml_soft_max_ext(ctx, ggml_mul_mat(ctx, ins.first, tq), nullptr, 1.0f / std::sqrt(float(conditionerDim)), 0.0f);
    ggml_tensor* condition = ggml_mul_mat(ctx, ins.second, weights);  // [conditionerDim, frames]
    q = ggml_add(ctx, ggml_mul(ctx, q, ggml_scale_bias(ctx, ggml_tanh(ctx, Apply(ctx, b.gamma, condition)), 0.1f, 1.0f)),
                 ggml_scale(ctx, ggml_tanh(ctx, Apply(ctx, b.beta, condition)), 0.1f));
    // Attention with a learned distance penalty per head.
    auto heads3 = [&](ggml_tensor* t) { return ggml_permute(ctx, ggml_reshape_3d(ctx, ggml_cont(ctx, t), hd, heads, length), 0, 2, 1, 3); };
    ggml_tensor* kq = ggml_mul_mat(ctx, heads3(k), heads3(q));  // [keys, queries, heads]
    ggml_tensor* bias = ggml_add(ctx, ggml_mul(ctx, deltaH, ggml_reshape_3d(ctx, b.slope, 1, 1, heads)), mask);
    kq = ggml_soft_max_ext(ctx, kq, bias, 1.0f / std::sqrt(float(hd)), 0.0f);
    ggml_tensor* vt = ggml_cont(ctx, ggml_permute(ctx, ggml_reshape_3d(ctx, ggml_cont(ctx, v), hd, heads, length), 1, 2, 0, 3));  // [keys, hd, heads]
    ggml_tensor* attended = ggml_mul_mat(ctx, vt, kq);  // [hd, queries, heads]
    attended = ggml_reshape_2d(ctx, ggml_cont(ctx, ggml_permute(ctx, attended, 0, 2, 1, 3)), dim, length);
    ggml_tensor* branch = ggml_mul(ctx, Apply(ctx, b.out, attended), ggml_scale_bias(ctx, ggml_tanh(ctx, Apply(ctx, b.gate, condition)), 0.1f, 1.0f));
    x = ggml_add(ctx, x, branch);
    // Convolution module: GLU, causal depthwise convolution, SiLU.
    ggml_tensor* in = Apply(ctx, b.pointIn, LayerNorm(ctx, b.norm[2], x));
    ggml_tensor* glu = ggml_mul(ctx, ggml_cont(ctx, ggml_view_2d(ctx, in, dim, length, in->nb[1], 0)),
                                ggml_sigmoid(ctx, ggml_cont(ctx, ggml_view_2d(ctx, in, dim, length, in->nb[1], static_cast<size_t>(dim) * ggml_element_size(in)))));
    x = ggml_add(ctx, x, Apply(ctx, b.pointOut, Silu(ctx, DepthwiseConv(ctx, b.depthwise, glu))));
    x = ggml_add(ctx, x, ggml_scale(ctx, ff(b.ff2a, b.ff2b, LayerNorm(ctx, b.norm[3], x)), 0.5f));
    return LayerNorm(ctx, b.norm[4], x);
  }

  // ---------------------------------------------------------------- Barbet

  std::vector<llama_token> tokenize(const std::string& text) const {
    std::vector<llama_token> ids(text.size() + 16);
    int n = llama_tokenize(vocab, text.data(), static_cast<int32_t>(text.size()), ids.data(), static_cast<int32_t>(ids.size()), false, true);
    if (n < 0) {
      ids.resize(-n);
      n = llama_tokenize(vocab, text.data(), static_cast<int32_t>(text.size()), ids.data(), static_cast<int32_t>(ids.size()), false, true);
    }
    ids.resize(std::max(n, 0));
    return ids;
  }

  // Runs embd [nEmbd, n] at positions past..past + n - 1 through Barbet; the logits of the last one.
  bool forward(Graph& g, ggml_tensor* embd, int past, std::vector<float>& logits, const std::function<void()>& fill) {
    ggml_context* ctx = g.ctx;
    int n = static_cast<int>(embd->ne[1]), kv = past + n;
    ggml_tensor* pos = g.input(GGML_TYPE_I32, n);
    ggml_tensor* mask = n > 1 ? g.input(GGML_TYPE_F32, kv, n) : nullptr;
    ggml_tensor* ids = g.input(GGML_TYPE_I32, 1);
    ggml_tensor* h = embd;
    for (int il = 0; il < nLayer; il++) {
      const Layer& l = layers[il];
      ggml_tensor* x = ggml_mul(ctx, ggml_rms_norm(ctx, h, rmsEps), l.attnNorm);
      ggml_tensor* mixed;
      if (l.mamba) {
        int64_t channels = ssmInner + 2 * ssmGroups * ssmState, headSize = ssmInner / ssmHeads;
        ggml_tensor* zxbcdt = ggml_mul_mat(ctx, l.ssmIn, x);  // [z, x, B, C, dt]
        size_t es = ggml_element_size(zxbcdt);
        ggml_tensor* z = ggml_view_3d(ctx, zxbcdt, headSize, ssmHeads, n, headSize * es, zxbcdt->nb[1], 0);
        ggml_tensor* xbc = ggml_view_2d(ctx, zxbcdt, channels, n, zxbcdt->nb[1], ssmInner * es);
        ggml_tensor* dt = ggml_view_2d(ctx, zxbcdt, ssmHeads, n, zxbcdt->nb[1], (ssmInner + channels) * es);
        ggml_tensor* convX = ggml_concat(ctx, convState[il], ggml_transpose(ctx, xbc), 0);  // [conv - 1 + n, channels]
        ggml_build_forward_expand(g.graph, ggml_cpy(ctx, ggml_view_2d(ctx, convX, ssmConv - 1, channels, convX->nb[1], n * ggml_element_size(convX)), convState[il]));
        xbc = ggml_ssm_conv(ctx, ggml_reshape_3d(ctx, convX, convX->ne[0], channels, 1), l.conv);
        xbc = Silu(ctx, ggml_add(ctx, xbc, l.convB));
        ggml_tensor* xs = ggml_view_4d(ctx, xbc, headSize, ssmHeads, n, 1, headSize * xbc->nb[0], xbc->nb[1], xbc->nb[2], 0);
        ggml_tensor* bs = ggml_view_4d(ctx, xbc, ssmState, ssmGroups, n, 1, ssmState * xbc->nb[0], xbc->nb[1], xbc->nb[2], ssmInner * ggml_element_size(xbc));
        ggml_tensor* cs = ggml_view_4d(ctx, xbc, ssmState, ssmGroups, n, 1, ssmState * xbc->nb[0], xbc->nb[1], xbc->nb[2],
                                       (ssmInner + ssmGroups * ssmState) * ggml_element_size(xbc));
        dt = ggml_reshape_3d(ctx, ggml_add(ctx, ggml_cont(ctx, dt), l.dtB), ssmHeads, n, 1);
        ggml_tensor* scanned = ggml_ssm_scan(ctx, ssmStateT[il], xs, dt, l.a, bs, cs, ids, 1);
        ggml_build_forward_expand(g.graph, ggml_cpy(ctx, ggml_view_1d(ctx, scanned, ggml_nelements(ssmStateT[il]), ggml_nelements(xs) * ggml_element_size(scanned)),
                                                    ggml_reshape_1d(ctx, ssmStateT[il], ggml_nelements(ssmStateT[il]))));
        ggml_tensor* y = ggml_view_3d(ctx, scanned, headSize, ssmHeads, n, headSize * sizeof(float), ssmInner * sizeof(float), 0);
        y = ggml_add(ctx, y, ggml_mul(ctx, xs, l.d));
        y = ggml_swiglu_split(ctx, ggml_cont(ctx, z), ggml_reshape_3d(ctx, y, headSize, ssmHeads, n));
        y = ggml_reshape_3d(ctx, y, ssmInner / ssmGroups, ssmGroups, n);
        y = ggml_mul(ctx, ggml_rms_norm(ctx, y, ssmNormEps), l.ssmNorm);
        mixed = ggml_mul_mat(ctx, l.ssmOut, ggml_reshape_2d(ctx, y, ssmInner, n));
      } else {
        ggml_tensor* q = ggml_reshape_3d(ctx, ggml_mul_mat(ctx, l.q, x), headDim, nHead, n);
        ggml_tensor* k = ggml_reshape_3d(ctx, ggml_mul_mat(ctx, l.k, x), headDim, nHeadKv, n);
        ggml_tensor* v = ggml_mul_mat(ctx, l.v, x);
        q = ggml_mul(ctx, ggml_rms_norm(ctx, q, rmsEps), l.qNorm);
        k = ggml_mul(ctx, ggml_rms_norm(ctx, k, rmsEps), l.kNorm);
        q = ggml_rope_ext(ctx, q, pos, nullptr, headDim, GGML_ROPE_TYPE_NEOX, 0, ropeTheta, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f);
        k = ggml_rope_ext(ctx, k, pos, nullptr, headDim, GGML_ROPE_TYPE_NEOX, 0, ropeTheta, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f);
        int64_t row = static_cast<int64_t>(headDim) * nHeadKv;
        ggml_build_forward_expand(g.graph, ggml_cpy(ctx, ggml_reshape_2d(ctx, k, row, n), ggml_view_2d(ctx, kCache[il], row, n, kCache[il]->nb[1], past * kCache[il]->nb[1])));
        ggml_build_forward_expand(g.graph, ggml_cpy(ctx, v, ggml_view_2d(ctx, vCache[il], row, n, vCache[il]->nb[1], past * vCache[il]->nb[1])));
        size_t es = ggml_element_size(kCache[il]);
        ggml_tensor* keys = ggml_permute(ctx, ggml_view_3d(ctx, kCache[il], headDim, nHeadKv, kv, headDim * es, kCache[il]->nb[1], 0), 0, 2, 1, 3);
        ggml_tensor* values = ggml_cont(ctx, ggml_permute(ctx, ggml_view_3d(ctx, vCache[il], headDim, nHeadKv, kv, headDim * es, vCache[il]->nb[1], 0), 1, 2, 0, 3));
        ggml_tensor* kq = ggml_mul_mat(ctx, keys, ggml_permute(ctx, q, 0, 2, 1, 3));  // [kv, n, heads]
        kq = ggml_soft_max_ext(ctx, kq, mask, 1.0f / std::sqrt(float(headDim)), 0.0f);
        ggml_tensor* out = ggml_mul_mat(ctx, values, kq);  // [headDim, n, heads]
        out = ggml_reshape_2d(ctx, ggml_cont(ctx, ggml_permute(ctx, out, 0, 2, 1, 3)), static_cast<int64_t>(headDim) * nHead, n);
        mixed = ggml_mul_mat(ctx, l.o, out);
      }
      h = ggml_add(ctx, h, mixed);
      x = ggml_mul(ctx, ggml_rms_norm(ctx, h, rmsEps), l.ffnNorm);
      h = ggml_add(ctx, h, ggml_mul_mat(ctx, l.down, ggml_swiglu_split(ctx, ggml_mul_mat(ctx, l.gate, x), ggml_mul_mat(ctx, l.up, x))));
    }
    h = ggml_mul(ctx, ggml_rms_norm(ctx, h, rmsEps), outputNorm);
    ggml_tensor* last = ggml_view_2d(ctx, h, nEmbd, 1, h->nb[1], static_cast<size_t>(n - 1) * h->nb[1]);
    ggml_tensor* out = ggml_mul_mat(ctx, tokEmbd, last);
    ggml_set_output(out);
    if (!compute(g, out)) return false;
    fill();
    std::vector<int32_t> positions(n);
    std::iota(positions.begin(), positions.end(), past);
    ggml_backend_tensor_set(pos, positions.data(), 0, ggml_nbytes(pos));
    int32_t zero = 0;
    ggml_backend_tensor_set(ids, &zero, 0, sizeof zero);
    if (mask) {
      std::vector<float> m(static_cast<size_t>(kv) * n);
      for (int i = 0; i < n; i++)
        for (int j = 0; j < kv; j++) m[static_cast<size_t>(i) * kv + j] = j <= past + i ? 0.0f : -INFINITY;
      ggml_backend_tensor_set(mask, m.data(), 0, ggml_nbytes(mask));
    }
    if (ggml_backend_graph_compute(cpu, g.graph) != GGML_STATUS_SUCCESS) return false;
    logits.resize(static_cast<size_t>(ggml_nelements(out)));
    ggml_backend_tensor_get(out, logits.data(), 0, ggml_nbytes(out));
    return true;
  }

  int argmax(const std::vector<float>& logits) const {
    int limit = std::min(nVocab, static_cast<int>(logits.size()));
    return static_cast<int>(std::max_element(logits.begin(), logits.begin() + limit) - logits.begin());
  }

  // Greedy decoding of one window (api.BlackBearASR._decode, with its repetition guard).
  std::string decode(const std::vector<float>& audio, const std::vector<std::string>& words) {
    int frames = static_cast<int>(audio.size() / nEmbd);
    std::string ask = instructions.at(language);
    std::string list;
    int listed = 0;
    for (const std::string& w : words) {
      if (w.empty() || HasDigit(w)) continue;  // the model writes the listed number instead of the spoken one
      if (listed++ == hotwordsMax) break;
      list += (list.empty() ? "" : "、") + w;
    }
    if (!list.empty()) {
      std::string text = hotwords;
      size_t at = text.find("{}");
      if (at != std::string::npos) ask += text.replace(at, 2, list);
    }
#if defined(__APPLE__) && TARGET_OS_OSX
    // Only a change in the effective hotword list needs a tokenizer.
    std::string current = prefix + ask + middle;
    if (list.empty()) {
      lastPrompt.clear();
      promptIds.clear();
    } else if (current != lastPrompt) {
      std::unique_ptr<llama_model, decltype(&llama_model_free)> tokenizer(loadVocab(), llama_model_free);
      if (!tokenizer) return {};
      vocab = llama_model_get_vocab(tokenizer.get());
      promptIds = tokenize(current);
      vocab = nullptr;
      lastPrompt = std::move(current);
    }
    const auto& pre = list.empty() ? defaultIds : promptIds;
    const auto& suf = suffixIds;
#else
    std::vector<llama_token> pre = tokenize(prefix + ask + middle), suf = tokenize(suffix);
#endif
    int prompt = static_cast<int>(pre.size()) + frames + static_cast<int>(suf.size());
    if (!resetState(prompt + kMaxOutputTokens + 1)) return {};
    std::vector<float> logits;
    {
      Graph g;
      ggml_tensor* preIds = g.input(GGML_TYPE_I32, static_cast<int64_t>(pre.size()));
      ggml_tensor* sufIds = g.input(GGML_TYPE_I32, static_cast<int64_t>(suf.size()));
      ggml_tensor* audioT = g.input(GGML_TYPE_F32, nEmbd, frames);
      ggml_tensor* embd = ggml_concat(g.ctx, ggml_concat(g.ctx, ggml_get_rows(g.ctx, tokEmbd, preIds), audioT, 1), ggml_get_rows(g.ctx, tokEmbd, sufIds), 1);
      bool ok = forward(g, embd, 0, logits, [&] {
        ggml_backend_tensor_set(preIds, pre.data(), 0, ggml_nbytes(preIds));
        ggml_backend_tensor_set(sufIds, suf.data(), 0, ggml_nbytes(sufIds));
        ggml_backend_tensor_set(audioT, audio.data(), 0, ggml_nbytes(audioT));
      });
      if (!ok) return {};
    }
    std::vector<int> ids;
    int past = prompt;
    for (int i = 0; i < kMaxOutputTokens; i++) {
      int token = argmax(logits);
      if (token == eos) break;
      ids.push_back(token);
      auto [length, repeats] = Loops(ids);
      if (length) {
        ids.resize(ids.size() - static_cast<size_t>(length) * (repeats - 1));
        break;
      }
      if (i + 1 == kMaxOutputTokens) break;
      Graph g;
      ggml_tensor* id = g.input(GGML_TYPE_I32, 1);
      int32_t value = token;
      if (!forward(g, ggml_get_rows(g.ctx, tokEmbd, id), past, logits, [&] { ggml_backend_tensor_set(id, &value, 0, sizeof value); })) return {};
      past++;
    }
    std::string said;
    for (int id : ids) {
#if defined(__APPLE__) && TARGET_OS_OSX
      if (id >= 0 && static_cast<size_t>(id) + 1 < offsets.size())
        said.append(pieces, offsets[id], offsets[id + 1] - offsets[id]);
#else
      char piece[256];
      int n = llama_token_to_piece(vocab, id, piece, sizeof piece, 0, false);
      if (n > 0) said.append(piece, n);
#endif
    }
    size_t first = said.find_first_not_of(" \t\r\n"), last = said.find_last_not_of(" \t\r\n");
    said = first == std::string::npos ? std::string() : said.substr(first, last - first + 1);
    return said == noSpeech ? std::string() : said;
  }
};

BlackBear::BlackBear() : impl_(std::make_unique<Impl>()) {}
BlackBear::~BlackBear() = default;

bool BlackBear::Recognizes(const std::string& encoderPath) {
  gguf_init_params params{true, nullptr};
  gguf_context* gguf = gguf_init_from_file(encoderPath.c_str(), params);
  if (!gguf) return false;
  int64_t id = gguf_find_key(gguf, "general.architecture");
  bool ours = id >= 0 && gguf_get_kv_type(gguf, id) == GGUF_TYPE_STRING && std::strcmp(gguf_get_val_str(gguf, id), "blackbear-encoder") == 0;
  gguf_free(gguf);
  return ours;
}

std::unique_ptr<BlackBear> BlackBear::Load(const std::string& dir, int threads, bool (*abandoned)(void*), void* data) {
  static std::once_flag quiet;
  std::call_once(quiet, [] { llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr); });
#ifdef __GLIBC__
  // Freeing a transcription's buffers (17 MB) would raise glibc's mmap threshold to their size, and the next
  // ones would come from this thread's arena, whose free top malloc_trim never gives back. A fixed threshold
  // keeps them mapped and unmapped on their own; 1 MB rather than the default 128 KB, which slows typing.
  mallopt(M_MMAP_THRESHOLD, 1024 * 1024);
#endif
  std::unique_ptr<BlackBear> model(new BlackBear());
  if (!model->impl_->load(Path(dir), threads)) return nullptr;
  ggml_backend_cpu_set_abort_callback(model->impl_->cpu, abandoned, data);
#ifdef __GLIBC__
  malloc_trim(0);
#endif
  return model;
}

std::vector<float> BlackBear::audioEmbeddings(const std::vector<float>& samples) { return impl_->encode(samples); }

std::string BlackBear::transcribe(const std::vector<float>& samples, const std::vector<std::string>& words) {
  if (samples.empty()) return {};
  std::vector<std::pair<size_t, size_t>> spans = SplitAtPauses(samples, kSampleRate);
  size_t pad = static_cast<size_t>(kWindowPad * kSampleRate);
  std::string text;
#if !defined(__APPLE__) || !TARGET_OS_OSX
  // The tokenizer is read while the encoder runs, so it costs no time.
  std::future<llama_model*> reading = std::async(std::launch::async, [this] { return impl_->loadVocab(); });
  std::unique_ptr<llama_model, void (*)(llama_model*)> tokenizer(nullptr, llama_model_free);
#endif
  for (auto [a, b] : spans) {
    std::vector<float> piece = spans.size() > 1 ? std::vector<float>(samples.begin() + (a > pad ? a - pad : 0), samples.begin() + std::min(samples.size(), b + pad)) : samples;
    std::vector<float> audio = impl_->encode(piece);
    if (audio.empty()) continue;
#if !defined(__APPLE__) || !TARGET_OS_OSX
    if (reading.valid()) tokenizer.reset(reading.get());
    if (!tokenizer) continue;
    impl_->vocab = llama_model_get_vocab(tokenizer.get());
#endif
    text += impl_->decode(audio, words);
  }
#if !defined(__APPLE__) || !TARGET_OS_OSX
  if (reading.valid()) tokenizer.reset(reading.get());
  impl_->vocab = nullptr;
  tokenizer.reset();
#endif
  impl_->release();
  return text;
}

}  // namespace ProjectKey
