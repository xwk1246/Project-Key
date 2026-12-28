// Length-prefixed binary protocol for out-of-process OCR helpers (macOS/Windows/Linux).
// Pure memory encode/decode with strict bounds checking, plus optional POSIX fd helpers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "ocr/OcrTypes.h"

namespace ProjectKey::OcrIPC {

constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxImageWidth = 8192u;
constexpr uint32_t kMaxImageHeight = 8192u;
constexpr uint32_t kMaxImageBytes = 64u << 20;  // 64 MB cap
constexpr uint32_t kMaxLanguages = 16u;
constexpr uint32_t kMaxLangBytes = 32u;
constexpr uint32_t kMaxBlocks = 4096u;
constexpr uint32_t kMaxBarcodes = 64u;
constexpr uint32_t kMaxTextBytes = 1u << 20;    // 1 MB cap per string
constexpr uint32_t kMaxFrameBytes = (64u << 20) + (2u << 20);

enum class PixelFormat : uint8_t {
  kBgra8 = 0,
  kRgba8 = 1,
};

enum class Status : uint8_t {
  kOk = 0,
  kNoModel = 1,
  kPermissionDenied = 2,
  kError = 3,
};

struct Request {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  PixelFormat format = PixelFormat::kBgra8;
  bool detectQrCode = true;
  std::vector<std::string> languages;
  std::vector<uint8_t> pixels;
};

struct Response {
  Status status = Status::kOk;
  std::string errorMessage;
  std::vector<OcrBlock> blocks;
  std::vector<OcrBarcode> barcodes;
};

namespace detail {

class Writer {
 public:
  void u8(uint8_t v) { out_.push_back(v); }
  void u32(uint32_t v) {
    for (int i = 0; i < 4; i++) u8(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
  }
  void f32(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    u32(bits);
  }
  void bytes(const uint8_t* data, size_t n) {
    out_.insert(out_.end(), data, data + n);
  }
  void str(std::string_view s) {
    u32(static_cast<uint32_t>(s.size()));
    bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
  }
  std::vector<uint8_t> take() { return std::move(out_); }

 private:
  std::vector<uint8_t> out_;
};

class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  bool ok() const { return ok_; }
  bool atEnd() const { return ok_ && pos_ == size_; }

  uint8_t u8() {
    if (!ok_ || pos_ + 1 > size_) {
      ok_ = false;
      return 0;
    }
    return data_[pos_++];
  }

  uint32_t u32() {
    if (!ok_ || pos_ + 4 > size_) {
      ok_ = false;
      return 0;
    }
    uint32_t v = static_cast<uint32_t>(data_[pos_]) |
                 (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
                 (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
                 (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
    pos_ += 4;
    return v;
  }

  float f32() {
    uint32_t bits = u32();
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }

  std::string str(uint32_t maxLen) {
    uint32_t len = u32();
    if (!ok_ || len > maxLen || pos_ + len > size_) {
      ok_ = false;
      return {};
    }
    std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
    pos_ += len;
    return s;
  }

  std::vector<uint8_t> bytes(uint32_t maxLen) {
    uint32_t len = u32();
    if (!ok_ || len > maxLen || pos_ + len > size_) {
      ok_ = false;
      return {};
    }
    std::vector<uint8_t> out(data_ + pos_, data_ + pos_ + len);
    pos_ += len;
    return out;
  }

 private:
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  size_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace detail

inline bool EncodeRequest(const Request& req, std::vector<uint8_t>& out) {
  if (req.width == 0 || req.height == 0 || req.width > kMaxImageWidth || req.height > kMaxImageHeight) return false;
  uint64_t minStride = static_cast<uint64_t>(req.width) * 4u;
  if (req.stride < minStride) return false;
  uint64_t neededBytes = static_cast<uint64_t>(req.stride) * static_cast<uint64_t>(req.height);
  if (neededBytes > kMaxImageBytes || req.pixels.size() < neededBytes || req.pixels.size() > kMaxImageBytes) return false;
  if (req.languages.size() > kMaxLanguages) return false;
  for (const auto& lang : req.languages) {
    if (lang.size() > kMaxLangBytes) return false;
  }

  detail::Writer w;
  w.u32(kVersion);
  w.u32(req.width);
  w.u32(req.height);
  w.u32(req.stride);
  w.u8(static_cast<uint8_t>(req.format));
  w.u8(req.detectQrCode ? 1u : 0u);
  w.u32(static_cast<uint32_t>(req.languages.size()));
  for (const auto& lang : req.languages) w.str(lang);
  w.u32(static_cast<uint32_t>(req.pixels.size()));
  w.bytes(req.pixels.data(), req.pixels.size());
  out = w.take();
  return true;
}

inline bool DecodeRequest(const uint8_t* data, size_t size, Request& req) {
  req = {};
  detail::Reader r(data, size);
  uint32_t version = r.u32();
  if (!r.ok() || version != kVersion) return false;
  req.width = r.u32();
  req.height = r.u32();
  req.stride = r.u32();
  uint8_t fmt = r.u8();
  uint8_t qr = r.u8();
  if (!r.ok() || fmt > static_cast<uint8_t>(PixelFormat::kRgba8)) return false;
  req.format = static_cast<PixelFormat>(fmt);
  req.detectQrCode = qr != 0;

  if (req.width == 0 || req.height == 0 || req.width > kMaxImageWidth || req.height > kMaxImageHeight) return false;
  uint64_t minStride = static_cast<uint64_t>(req.width) * 4u;
  if (req.stride < minStride) return false;
  uint64_t neededBytes = static_cast<uint64_t>(req.stride) * static_cast<uint64_t>(req.height);
  if (neededBytes > kMaxImageBytes) return false;

  uint32_t langCount = r.u32();
  if (!r.ok() || langCount > kMaxLanguages) return false;
  req.languages.reserve(langCount);
  for (uint32_t i = 0; i < langCount; i++) {
    req.languages.push_back(r.str(kMaxLangBytes));
    if (!r.ok()) return false;
  }

  req.pixels = r.bytes(kMaxImageBytes);
  if (!r.ok() || req.pixels.size() < neededBytes) return false;
  return r.atEnd();
}

inline bool EncodeResponse(const Response& resp, std::vector<uint8_t>& out) {
  if (resp.errorMessage.size() > kMaxTextBytes || resp.blocks.size() > kMaxBlocks || resp.barcodes.size() > kMaxBarcodes) {
    return false;
  }
  for (const auto& b : resp.blocks) {
    if (b.text.size() > kMaxTextBytes) return false;
  }
  for (const auto& c : resp.barcodes) {
    if (c.format.size() > kMaxLangBytes || c.payload.size() > kMaxTextBytes) return false;
  }

  detail::Writer w;
  w.u32(kVersion);
  w.u8(static_cast<uint8_t>(resp.status));
  w.str(resp.errorMessage);
  w.u32(static_cast<uint32_t>(resp.blocks.size()));
  for (const auto& b : resp.blocks) {
    w.str(b.text);
    w.f32(b.box.x);
    w.f32(b.box.y);
    w.f32(b.box.width);
    w.f32(b.box.height);
    w.f32(b.box.confidence);
  }
  w.u32(static_cast<uint32_t>(resp.barcodes.size()));
  for (const auto& c : resp.barcodes) {
    w.str(c.format);
    w.str(c.payload);
  }
  out = w.take();
  return true;
}

inline bool DecodeResponse(const uint8_t* data, size_t size, Response& resp) {
  resp = {};
  detail::Reader r(data, size);
  uint32_t version = r.u32();
  if (!r.ok() || version != kVersion) return false;
  uint8_t status = r.u8();
  if (!r.ok() || status > static_cast<uint8_t>(Status::kError)) return false;
  resp.status = static_cast<Status>(status);
  resp.errorMessage = r.str(kMaxTextBytes);
  uint32_t blockCount = r.u32();
  if (!r.ok() || blockCount > kMaxBlocks) return false;
  resp.blocks.reserve(blockCount);
  for (uint32_t i = 0; i < blockCount; i++) {
    OcrBlock b;
    b.text = r.str(kMaxTextBytes);
    b.box.x = r.f32();
    b.box.y = r.f32();
    b.box.width = r.f32();
    b.box.height = r.f32();
    b.box.confidence = r.f32();
    if (!r.ok()) return false;
    resp.blocks.push_back(std::move(b));
  }
  uint32_t codeCount = r.u32();
  if (!r.ok() || codeCount > kMaxBarcodes) return false;
  resp.barcodes.reserve(codeCount);
  for (uint32_t i = 0; i < codeCount; i++) {
    OcrBarcode c;
    c.format = r.str(kMaxLangBytes);
    c.payload = r.str(kMaxTextBytes);
    if (!r.ok()) return false;
    resp.barcodes.push_back(std::move(c));
  }
  return r.atEnd();
}

}  // namespace ProjectKey::OcrIPC
