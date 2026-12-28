// Post-processing for screen OCR and QR code results: reading-order grouping,
// CJK stray-space cleanup, Shottr-style smart line-break removal, safe URL parsing,
// and UTF-8 Toast preview formatting.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "ocr/OcrTypes.h"

namespace ProjectKey::Ocr {

// Removes extraneous single ASCII spaces inserted by OCR engines (notably Windows.Media.Ocr)
// between adjacent CJK ideographs, Kana, Bopomofo, or full-width punctuation, while keeping
// spaces around ASCII letters/digits intact.
std::string CleanCjkSpaces(std::string_view text);

// Groups raw OCR blocks into reading-order lines (top-to-bottom, left-to-right within each line).
std::vector<std::string> GroupLines(std::vector<OcrBlock> blocks, bool cleanCjkSpaces = true, bool trimLines = true);

// Joins multiple lines into a single line without losing spacing between Latin words or adding
// unwanted spaces between CJK characters. Also rejoins ASCII words broken by a trailing hyphen.
std::string JoinLinesSmart(const std::vector<std::string>& lines);

// Validates that payload is a safe http:// or https:// URL (rejecting javascript:, file:, smb:,
// control characters, whitespace, and oversized strings). Writes normalized url and display host.
bool ParseSafeUrl(std::string_view payload, std::string& url, std::string& host);

// Builds a complete OcrResult with both line-preserved and line-joined text variants.
OcrResult BuildResult(const std::vector<OcrBlock>& blocks, const std::vector<OcrBarcode>& barcodes,
                      const OcrOptions& options = {});

// Builds an OcrResult directly from pre-split lines (convenience for engines that already yield lines).
OcrResult BuildResultFromLines(const std::vector<std::string>& lines, const std::vector<OcrBarcode>& barcodes,
                               const OcrOptions& options = {});

// Truncates UTF-8 text safely to at most maxLines and maxChars code points for Toast previews.
std::string FormatPreview(std::string_view text, size_t maxLines = 3, size_t maxChars = 140);

// Counts Unicode code points (excluding carriage returns).
uint32_t CountChars(std::string_view text);

}  // namespace ProjectKey::Ocr
