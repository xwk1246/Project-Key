// Data structures and shared constants for on-device screen OCR and QR code recognition.
// Depends only on the C++ standard library and core/engine/common.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ProjectKey {

// Normalized bounding box in [0, 1] relative to the captured region.
struct OcrBox {
  float x = 0.0f;
  float y = 0.0f;
  float width = 0.0f;
  float height = 0.0f;
  float confidence = 1.0f;
};

struct OcrBlock {
  std::string text;  // UTF-8
  OcrBox box;
};

struct OcrBarcode {
  std::string format;   // e.g. "QR", "EAN13"
  std::string payload;  // UTF-8
};

enum class OcrKind : uint8_t {
  kEmpty = 0,
  kText = 1,
  kBarcode = 2,
};

// What to do with recognized OCR output (Setting::kOcrAction).
enum class OcrAction : int {
  kCopy = 0,           // Copy to clipboard (Shottr default)
  kCopyAndInsert = 1,  // Copy to clipboard and insert into focused field if available
  kInsert = 2,         // Insert into focused field (falls back to clipboard if none)
};

// Recognition engine selection (Setting::kOcrEngine).
enum class OcrEngineMode : int {
  kNative = 0,  // Platform-native OCR (macOS Vision, Windows.Media.Ocr)
  kModel = 1,   // Optional downloaded local OCR model (ONNX helper)
};

struct OcrOptions {
  bool keepLineBreaks = true;
  bool detectQrCode = true;
  bool cleanCjkSpaces = true;
  bool trimLines = true;
};

// Processed recognition output with both line-break variants ready for instant Toast toggling.
struct OcrResult {
  OcrKind kind = OcrKind::kEmpty;
  std::string textWithBreaks;
  std::string textWithoutBreaks;
  std::string barcodeFormat;
  std::string openableUrl;   // Non-empty only for validated http:// or https:// URLs
  std::string openableHost;  // Display host for UI confirmation
  uint32_t lineCount = 0;
  uint32_t charCount = 0;

  bool empty() const { return kind == OcrKind::kEmpty || textWithBreaks.empty(); }

  const std::string& text(bool keepLineBreaks) const {
    return (kind == OcrKind::kText && !keepLineBreaks) ? textWithoutBreaks : textWithBreaks;
  }

  bool canToggleLineBreaks() const {
    return kind == OcrKind::kText && lineCount > 1 && textWithBreaks != textWithoutBreaks;
  }
};

}  // namespace ProjectKey
