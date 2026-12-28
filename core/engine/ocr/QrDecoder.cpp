#include "ocr/QrDecoder.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <iconv.h>
#endif

extern "C" {
#include "ocr/third_party/quirc/quirc.h"
}

namespace ProjectKey::Ocr {

namespace {

constexpr uint32_t kMaxQrDim = 4096u;

bool IsValidUtf8(const uint8_t* bytes, size_t len) {
  size_t i = 0;
  while (i < len) {
    uint8_t c = bytes[i];
    if (c < 0x80) {
      i++;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= len || (bytes[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= len || (bytes[i + 1] & 0xC0) != 0x80 || (bytes[i + 2] & 0xC0) != 0x80) return false;
      if (c == 0xE0 && bytes[i + 1] < 0xA0) return false;
      if (c == 0xED && bytes[i + 1] >= 0xA0) return false;
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= len || (bytes[i + 1] & 0xC0) != 0x80 || (bytes[i + 2] & 0xC0) != 0x80 ||
          (bytes[i + 3] & 0xC0) != 0x80)
        return false;
      if (c == 0xF0 && bytes[i + 1] < 0x90) return false;
      if (c > 0xF4 || (c == 0xF4 && bytes[i + 1] >= 0x90)) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

std::string Latin1ToUtf8(const uint8_t* bytes, size_t len) {
  std::string out;
  out.reserve(len);
  for (size_t i = 0; i < len; i++) {
    uint8_t c = bytes[i];
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back(static_cast<char>(0xC0 | (c >> 6)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

std::string ShiftJisToUtf8(const uint8_t* bytes, size_t len) {
  if (len == 0) return {};
#ifdef _WIN32
  int wideLen = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(bytes),
                                    static_cast<int>(len), nullptr, 0);
  if (wideLen > 0) {
    std::wstring wide(static_cast<size_t>(wideLen), L'\0');
    if (MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(bytes), static_cast<int>(len),
                            wide.data(), wideLen) == wideLen) {
      int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
      if (utf8Len > 0) {
        std::string utf8(static_cast<size_t>(utf8Len), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, utf8.data(), utf8Len, nullptr, nullptr) == utf8Len) {
          return utf8;
        }
      }
    }
  }
#elif defined(__linux__)
  iconv_t cd = iconv_open("UTF-8", "CP932");
  if (cd == reinterpret_cast<iconv_t>(-1)) cd = iconv_open("UTF-8", "SHIFT_JIS");
  if (cd != reinterpret_cast<iconv_t>(-1)) {
    std::string input(reinterpret_cast<const char*>(bytes), len);
    char* inPtr = input.data();
    size_t inLeft = input.size();
    std::string out(len * 4u + 16u, '\0');
    char* outPtr = out.data();
    size_t outLeft = out.size();
    size_t res = iconv(cd, &inPtr, &inLeft, &outPtr, &outLeft);
    iconv_close(cd);
    if (res != static_cast<size_t>(-1) && inLeft == 0) {
      out.resize(out.size() - outLeft);
      return out;
    }
  }
#endif
  if (IsValidUtf8(bytes, len)) return std::string(reinterpret_cast<const char*>(bytes), len);
  return Latin1ToUtf8(bytes, len);
}

std::string DecodePayloadUtf8(const quirc_data& data) {
  const auto* bytes = data.payload;
  const size_t len = static_cast<size_t>(data.payload_len);
  if (data.data_type == QUIRC_DATA_TYPE_KANJI || data.eci == QUIRC_ECI_SHIFT_JIS) {
    return ShiftJisToUtf8(bytes, len);
  }
  if (data.eci == QUIRC_ECI_ISO_8859_1) {
    return Latin1ToUtf8(bytes, len);
  }
  if (IsValidUtf8(bytes, len)) {
    return std::string(reinterpret_cast<const char*>(bytes), len);
  }
  // Byte-mode QR without ECI: try Shift-JIS if valid, otherwise fall back to ISO-8859-1.
  if (data.eci == 0) {
    std::string sjis = ShiftJisToUtf8(bytes, len);
    if (!sjis.empty()) return sjis;
  }
  return Latin1ToUtf8(bytes, len);
}

struct QuircDeleter {
  void operator()(quirc* q) const {
    if (q) quirc_destroy(q);
  }
};

std::vector<OcrBarcode> DecodeGrayscale(quirc* q, uint32_t width, uint32_t height, const std::vector<uint8_t>& gray,
                                        bool invert) {
  int rw = 0, rh = 0;
  uint8_t* buf = quirc_begin(q, &rw, &rh);
  if (!buf || rw != static_cast<int>(width) || rh != static_cast<int>(height)) return {};

  const size_t total = static_cast<size_t>(width) * static_cast<size_t>(height);
  if (invert) {
    for (size_t i = 0; i < total; i++) buf[i] = static_cast<uint8_t>(255u - gray[i]);
  } else {
    std::copy_n(gray.data(), total, buf);
  }
  quirc_end(q);

  std::vector<OcrBarcode> out;
  int count = quirc_count(q);
  for (int i = 0; i < count; i++) {
    quirc_code code{};
    quirc_data data{};
    quirc_extract(q, i, &code);
    quirc_decode_error_t err = quirc_decode(&code, &data);
    if (err == QUIRC_ERROR_DATA_ECC) {
      quirc_flip(&code);
      err = quirc_decode(&code, &data);
    }
    if (err != QUIRC_SUCCESS || data.payload_len <= 0) continue;
    std::string payload = DecodePayloadUtf8(data);
    if (payload.empty()) continue;
    bool dup = std::any_of(out.begin(), out.end(), [&](const OcrBarcode& b) { return b.payload == payload; });
    if (!dup) out.push_back({"QR", std::move(payload)});
  }
  return out;
}

std::vector<OcrBarcode> DecodePixels(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride, bool bgra) {
  if (!pixels || width < 16 || height < 16 || stride < width * 4u) return {};

  // Downsample huge captures so quirc stays fast and within bounded memory.
  uint32_t scale = 1;
  while ((width / scale) > kMaxQrDim || (height / scale) > kMaxQrDim) scale *= 2;
  uint32_t outW = std::max(1u, width / scale);
  uint32_t outH = std::max(1u, height / scale);

  std::vector<uint8_t> gray(static_cast<size_t>(outW) * static_cast<size_t>(outH));
  const int rOff = bgra ? 2 : 0;
  const int gOff = 1;
  const int bOff = bgra ? 0 : 2;
  for (uint32_t y = 0; y < outH; y++) {
    const uint8_t* row = pixels + static_cast<size_t>(y * scale) * stride;
    uint8_t* dst = gray.data() + static_cast<size_t>(y) * outW;
    for (uint32_t x = 0; x < outW; x++) {
      const uint8_t* px = row + static_cast<size_t>(x * scale) * 4u;
      // BT.601 integer luminance: (77*R + 150*G + 29*B) >> 8
      dst[x] = static_cast<uint8_t>((77u * px[rOff] + 150u * px[gOff] + 29u * px[bOff]) >> 8);
    }
  }

  std::unique_ptr<quirc, QuircDeleter> q(quirc_new());
  if (!q || quirc_resize(q.get(), static_cast<int>(outW), static_cast<int>(outH)) < 0) return {};

  auto found = DecodeGrayscale(q.get(), outW, outH, gray, /*invert=*/false);
  if (found.empty()) {
    found = DecodeGrayscale(q.get(), outW, outH, gray, /*invert=*/true);
  }
  return found;
}

}  // namespace

std::vector<OcrBarcode> DecodeQrBgra(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride) {
  return DecodePixels(pixels, width, height, stride, /*bgra=*/true);
}

std::vector<OcrBarcode> DecodeQrRgba(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride) {
  return DecodePixels(pixels, width, height, stride, /*bgra=*/false);
}

}  // namespace ProjectKey::Ocr
