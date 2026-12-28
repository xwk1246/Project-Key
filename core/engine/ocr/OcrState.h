// Shared selection rectangle math and OCR session state machine.
// Ensures stale background OCR completions are discarded and Toast line-break toggles
// work identically across macOS, Windows, and Linux.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "ocr/OcrTypes.h"

namespace ProjectKey::Ocr {

enum class OcrPhase : uint8_t {
  kIdle = 0,
  kCapturing = 1,
  kRecognizing = 2,
  kToast = 3,
};

// Logical or physical screen rectangle for region selection.
struct SelectionRect {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 0;
  int32_t height = 0;

  static constexpr int32_t kMinSide = 8;

  static SelectionRect FromPoints(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    int32_t left = std::min(x1, x2);
    int32_t top = std::min(y1, y2);
    int32_t right = std::max(x1, x2);
    int32_t bottom = std::max(y1, y2);
    return {left, top, right - left, bottom - top};
  }

  bool isValid(int32_t minSide = kMinSide) const {
    return width >= minSide && height >= minSide;
  }

  SelectionRect movedBy(int32_t dx, int32_t dy) const {
    return {x + dx, y + dy, width, height};
  }

  // Clamps rectangle into [boundsX, boundsX + boundsW) x [boundsY, boundsY + boundsH),
  // preserving width/height when possible (for Space+drag panning).
  SelectionRect clampedTo(int32_t boundsX, int32_t boundsY, int32_t boundsW, int32_t boundsH) const {
    if (boundsW <= 0 || boundsH <= 0) return {};
    int32_t w = std::clamp(width, 0, boundsW);
    int32_t h = std::clamp(height, 0, boundsH);
    int32_t cx = std::clamp(x, boundsX, boundsX + boundsW - w);
    int32_t cy = std::clamp(y, boundsY, boundsY + boundsH - h);
    return {cx, cy, w, h};
  }

  // Intersects with a bounds rectangle (cropping, used when mapping a selection to a display).
  SelectionRect clippedTo(int32_t boundsX, int32_t boundsY, int32_t boundsW, int32_t boundsH) const {
    int32_t left = std::max(x, boundsX);
    int32_t top = std::max(y, boundsY);
    int32_t right = std::min(x + width, boundsX + boundsW);
    int32_t bottom = std::min(y + height, boundsY + boundsH);
    if (right <= left || bottom <= top) return {};
    return {left, top, right - left, bottom - top};
  }
};

class OcrSessionState {
 public:
  OcrPhase phase() const { return phase_; }
  uint64_t generation() const { return generation_; }
  bool keepLineBreaks() const { return keepLineBreaks_; }
  const OcrResult& lastResult() const { return lastResult_; }

  // Starts a new screen capture, invalidating any in-flight recognition.
  uint64_t beginCapture(bool defaultKeepLineBreaks) {
    generation_++;
    phase_ = OcrPhase::kCapturing;
    keepLineBreaks_ = defaultKeepLineBreaks;
    lastResult_ = {};
    return generation_;
  }

  // Transitions capture -> recognition. Returns false if generation is stale or phase mismatches.
  // invertLineBreaks allows Shift+release to flip the default for this capture.
  bool beginRecognize(uint64_t gen, bool invertLineBreaks = false) {
    if (gen != generation_ || phase_ != OcrPhase::kCapturing) return false;
    phase_ = OcrPhase::kRecognizing;
    if (invertLineBreaks) keepLineBreaks_ = !keepLineBreaks_;
    return true;
  }

  // Delivers recognition output. Returns false if cancelled or superseded by a newer capture.
  bool complete(uint64_t gen, OcrResult result) {
    if (gen != generation_ || phase_ != OcrPhase::kRecognizing) return false;
    lastResult_ = std::move(result);
    phase_ = OcrPhase::kToast;
    return true;
  }

  // Toggles line breaks on the active Toast result and returns the newly selected text.
  std::optional<std::string> toggleLineBreaks() {
    if (phase_ != OcrPhase::kToast || !lastResult_.canToggleLineBreaks()) return std::nullopt;
    keepLineBreaks_ = !keepLineBreaks_;
    return lastResult_.text(keepLineBreaks_);
  }

  // Current output text for the active Toast result.
  std::string activeText() const {
    return lastResult_.text(keepLineBreaks_);
  }

  // Cancels capture/recognition or dismisses Toast.
  void cancel() {
    generation_++;
    phase_ = OcrPhase::kIdle;
    lastResult_ = {};
  }

  // Dismisses Toast without invalidating a newly started capture.
  void dismissToast(uint64_t gen) {
    if (gen == generation_ && phase_ == OcrPhase::kToast) {
      phase_ = OcrPhase::kIdle;
      lastResult_ = {};
    }
  }

 private:
  uint64_t generation_ = 0;
  OcrPhase phase_ = OcrPhase::kIdle;
  bool keepLineBreaks_ = true;
  OcrResult lastResult_;
};

}  // namespace ProjectKey::Ocr
