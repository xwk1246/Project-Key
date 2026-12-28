// Zero-dependency on-device QR code decoder backed by quirc (ISC license).
// Used natively by Windows and Linux OCR helpers so QR codes decode offline without extra tools.
#pragma once

#include <cstdint>
#include <vector>

#include "ocr/OcrTypes.h"

namespace ProjectKey::Ocr {

// Decodes QR codes from a top-down 32-bit BGRA8 buffer (Windows DIB / SoftwareBitmap).
// Automatically retries inverted luminance for light-on-dark QR codes.
std::vector<OcrBarcode> DecodeQrBgra(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride);

// Decodes QR codes from a top-down 32-bit RGBA8 buffer (Linux QImage / macOS CGBitmapContext).
std::vector<OcrBarcode> DecodeQrRgba(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride);

}  // namespace ProjectKey::Ocr
