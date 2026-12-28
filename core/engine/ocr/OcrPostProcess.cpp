#include "ocr/OcrPostProcess.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

#include "common/Utf8.h"

namespace ProjectKey::Ocr {

namespace {

bool IsCjkOrFullWidth(char32_t cp) {
  return (cp >= 0x3000 && cp <= 0x303F) ||   // CJK Symbols and Punctuation
         (cp >= 0x3040 && cp <= 0x309F) ||   // Hiragana
         (cp >= 0x30A0 && cp <= 0x30FF) ||   // Katakana
         (cp >= 0x3100 && cp <= 0x312F) ||   // Bopomofo
         (cp >= 0x31A0 && cp <= 0x31BF) ||   // Bopomofo Extended
         (cp >= 0x31F0 && cp <= 0x31FF) ||   // Katakana Phonetic Extensions
         (cp >= 0x3400 && cp <= 0x4DBF) ||   // CJK Extension A
         (cp >= 0x4E00 && cp <= 0x9FFF) ||   // CJK Unified Ideographs
         (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK Compatibility Ideographs
         (cp >= 0xFE30 && cp <= 0xFE4F) ||   // CJK Compatibility Forms
         (cp >= 0xFF01 && cp <= 0xFF60) ||   // Fullwidth ASCII & Punctuation
         (cp >= 0xFFE0 && cp <= 0xFFE6) ||   // Fullwidth Symbols
         (cp >= 0x20000 && cp <= 0x2FA1F);   // CJK Extensions B..F & Compat
}

bool IsAsciiAlpha(char32_t cp) {
  return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}

bool IsAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string TrimWhitespace(std::string_view s) {
  size_t start = 0;
  while (start < s.size() && IsAsciiSpace(s[start])) start++;
  size_t end = s.size();
  while (end > start && IsAsciiSpace(s[end - 1])) end--;
  return std::string(s.substr(start, end - start));
}

std::vector<char32_t> DecodeAll(std::string_view s) {
  std::vector<char32_t> cps;
  cps.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    cps.push_back(NextCodePoint(s, i));
  }
  return cps;
}

char32_t FirstCodePoint(std::string_view s) {
  if (s.empty()) return 0;
  size_t i = 0;
  return NextCodePoint(s, i);
}

char32_t LastCodePoint(std::string_view s) {
  if (s.empty()) return 0;
  char32_t last = 0;
  for (size_t i = 0; i < s.size();) {
    last = NextCodePoint(s, i);
  }
  return last;
}

char32_t SecondToLastCodePoint(std::string_view s) {
  char32_t prev = 0, last = 0;
  for (size_t i = 0; i < s.size();) {
    prev = last;
    last = NextCodePoint(s, i);
  }
  return prev;
}

std::string NormalizeLineEndings(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\r') {
      if (i + 1 < s.size() && s[i + 1] == '\n') continue;
      out.push_back('\n');
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

}  // namespace

std::string CleanCjkSpaces(std::string_view text) {
  std::vector<char32_t> cps = DecodeAll(text);
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < cps.size(); i++) {
    if (cps[i] == ' ' && i > 0 && i + 1 < cps.size() && IsCjkOrFullWidth(cps[i - 1]) && IsCjkOrFullWidth(cps[i + 1])) {
      continue;
    }
    AppendUtf8(out, static_cast<uint32_t>(cps[i]));
  }
  return out;
}

std::vector<std::string> GroupLines(std::vector<OcrBlock> blocks, bool cleanCjkSpaces, bool trimLines) {
  std::vector<OcrBlock> filtered;
  filtered.reserve(blocks.size());
  for (auto& b : blocks) {
    std::string t = NormalizeLineEndings(b.text);
    if (trimLines) t = TrimWhitespace(t);
    if (t.empty()) continue;
    b.text = std::move(t);
    filtered.push_back(std::move(b));
  }
  if (filtered.empty()) return {};

  // Sort primarily top-to-bottom by vertical center, then left-to-right.
  std::stable_sort(filtered.begin(), filtered.end(), [](const OcrBlock& a, const OcrBlock& b) {
    float ay = a.box.y + a.box.height * 0.5f;
    float by = b.box.y + b.box.height * 0.5f;
    if (std::fabs(ay - by) > 1e-5f) return ay < by;
    return a.box.x < b.box.x;
  });

  struct LineGroup {
    float centerY = 0.0f;
    float height = 0.0f;
    std::vector<OcrBlock> items;
  };
  std::vector<LineGroup> groups;

  for (auto& block : filtered) {
    float cy = block.box.y + block.box.height * 0.5f;
    float bh = block.box.height > 0.0f ? block.box.height : 0.02f;
    LineGroup* match = nullptr;
    float bestDist = 1e9f;
    for (auto& g : groups) {
      float refH = std::min(g.height, bh);
      float tol = std::max(refH * 0.55f, 0.005f);
      float dist = std::fabs(cy - g.centerY);
      if (dist <= tol && dist < bestDist) {
        bestDist = dist;
        match = &g;
      }
    }
    if (match) {
      size_t n = match->items.size();
      match->centerY = (match->centerY * static_cast<float>(n) + cy) / static_cast<float>(n + 1);
      match->height = (match->height * static_cast<float>(n) + bh) / static_cast<float>(n + 1);
      match->items.push_back(std::move(block));
    } else {
      LineGroup g;
      g.centerY = cy;
      g.height = bh;
      g.items.push_back(std::move(block));
      groups.push_back(std::move(g));
    }
  }

  std::stable_sort(groups.begin(), groups.end(), [](const LineGroup& a, const LineGroup& b) {
    return a.centerY < b.centerY;
  });

  std::vector<std::string> lines;
  lines.reserve(groups.size());
  for (auto& g : groups) {
    std::stable_sort(g.items.begin(), g.items.end(), [](const OcrBlock& a, const OcrBlock& b) {
      return a.box.x < b.box.x;
    });
    std::string joined;
    for (size_t i = 0; i < g.items.size(); i++) {
      const std::string& part = g.items[i].text;
      if (joined.empty()) {
        joined = part;
        continue;
      }
      char32_t prevCp = LastCodePoint(joined);
      char32_t nextCp = FirstCodePoint(part);
      // Only skip space between adjacent CJK tokens when they sit close together horizontally.
      float prevRight = g.items[i - 1].box.x + g.items[i - 1].box.width;
      float gap = g.items[i].box.x - prevRight;
      bool tightCjk = IsCjkOrFullWidth(prevCp) && IsCjkOrFullWidth(nextCp) && gap < g.height * 0.6f;
      if (!tightCjk) joined.push_back(' ');
      joined += part;
    }
    if (cleanCjkSpaces) joined = CleanCjkSpaces(joined);
    if (trimLines) joined = TrimWhitespace(joined);
    if (!joined.empty()) lines.push_back(std::move(joined));
  }
  return lines;
}

std::string JoinLinesSmart(const std::vector<std::string>& lines) {
  std::string out;
  for (const std::string& raw : lines) {
    std::string line = TrimWhitespace(raw);
    if (line.empty()) continue;
    if (out.empty()) {
      out = std::move(line);
      continue;
    }
    char32_t prevLast = LastCodePoint(out);
    char32_t prevBefore = SecondToLastCodePoint(out);
    char32_t nextFirst = FirstCodePoint(line);

    // Rejoin hyphenated ASCII word split across lines (e.g. "recog-\nnition" -> "recognition").
    if (prevLast == '-' && IsAsciiAlpha(prevBefore) && IsAsciiAlpha(nextFirst)) {
      out.pop_back();
      out += line;
      continue;
    }
    // Join adjacent CJK/full-width characters without inserting an artificial space.
    if (IsCjkOrFullWidth(prevLast) && IsCjkOrFullWidth(nextFirst)) {
      out += line;
      continue;
    }
    out.push_back(' ');
    out += line;
  }
  return out;
}

bool ParseSafeUrl(std::string_view payload, std::string& url, std::string& host) {
  url.clear();
  host.clear();
  std::string trimmed = TrimWhitespace(payload);
  if (trimmed.empty() || trimmed.size() > 2048) return false;
  for (unsigned char c : trimmed) {
    if (c <= 0x20 || c == 0x7F) return false;
  }

  size_t schemeEnd = trimmed.find("://");
  if (schemeEnd == std::string::npos || schemeEnd == 0) return false;

  std::string scheme;
  scheme.reserve(schemeEnd);
  for (size_t i = 0; i < schemeEnd; i++) {
    scheme.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(trimmed[i]))));
  }
  if (scheme != "http" && scheme != "https") return false;

  size_t authorityStart = schemeEnd + 3;
  size_t authorityEnd = trimmed.find_first_of("/?#", authorityStart);
  std::string_view authority = authorityEnd == std::string::npos
                                   ? std::string_view(trimmed).substr(authorityStart)
                                   : std::string_view(trimmed).substr(authorityStart, authorityEnd - authorityStart);
  if (authority.empty()) return false;

  // Strip optional userinfo (user@host) so display host never misleads.
  size_t at = authority.rfind('@');
  std::string_view hostPort = at == std::string_view::npos ? authority : authority.substr(at + 1);
  if (hostPort.empty()) return false;

  std::string_view parsedHost;
  if (hostPort.front() == '[') {
    size_t close = hostPort.find(']');
    if (close == std::string_view::npos || close <= 1) return false;
    parsedHost = hostPort.substr(0, close + 1);
  } else {
    size_t colon = hostPort.find(':');
    parsedHost = colon == std::string_view::npos ? hostPort : hostPort.substr(0, colon);
  }
  if (parsedHost.empty()) return false;
  for (unsigned char c : parsedHost) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-' || c == '[' || c == ']' || c == ':' || c >= 0x80;
    if (!ok) return false;
  }

  // Canonicalize scheme to lowercase.
  url = scheme + trimmed.substr(schemeEnd);
  host = std::string(parsedHost);
  return true;
}

uint32_t CountChars(std::string_view text) {
  uint32_t count = 0;
  for (size_t i = 0; i < text.size();) {
    char32_t cp = NextCodePoint(text, i);
    if (cp != '\r') count++;
  }
  return count;
}

OcrResult BuildResultFromLines(const std::vector<std::string>& rawLines, const std::vector<OcrBarcode>& barcodes,
                               const OcrOptions& options) {
  OcrResult result;
  if (options.detectQrCode) {
    for (const auto& code : barcodes) {
      if (code.payload.empty()) continue;
      result.kind = OcrKind::kBarcode;
      result.barcodeFormat = code.format.empty() ? "QR" : code.format;
      result.textWithBreaks = code.payload;
      result.textWithoutBreaks = code.payload;
      result.lineCount = 1;
      for (char c : code.payload) {
        if (c == '\n') result.lineCount++;
      }
      result.charCount = CountChars(code.payload);
      ParseSafeUrl(code.payload, result.openableUrl, result.openableHost);
      return result;
    }
  }

  std::vector<std::string> lines;
  lines.reserve(rawLines.size());
  for (const auto& raw : rawLines) {
    std::string norm = NormalizeLineEndings(raw);
    size_t start = 0;
    while (start <= norm.size()) {
      size_t nl = norm.find('\n', start);
      std::string_view part = nl == std::string::npos ? std::string_view(norm).substr(start)
                                                      : std::string_view(norm).substr(start, nl - start);
      std::string line = options.cleanCjkSpaces ? CleanCjkSpaces(part) : std::string(part);
      if (options.trimLines) line = TrimWhitespace(line);
      if (!line.empty()) lines.push_back(std::move(line));
      if (nl == std::string::npos) break;
      start = nl + 1;
    }
  }

  if (lines.empty()) return result;

  result.kind = OcrKind::kText;
  result.lineCount = static_cast<uint32_t>(lines.size());
  for (size_t i = 0; i < lines.size(); i++) {
    if (i > 0) result.textWithBreaks.push_back('\n');
    result.textWithBreaks += lines[i];
  }
  result.textWithoutBreaks = JoinLinesSmart(lines);
  result.charCount = CountChars(result.textWithBreaks);
  return result;
}

OcrResult BuildResult(const std::vector<OcrBlock>& blocks, const std::vector<OcrBarcode>& barcodes,
                      const OcrOptions& options) {
  if (options.detectQrCode) {
    for (const auto& code : barcodes) {
      if (!code.payload.empty()) {
        return BuildResultFromLines({}, barcodes, options);
      }
    }
  }
  std::vector<std::string> lines = GroupLines(blocks, options.cleanCjkSpaces, options.trimLines);
  // GroupLines already ran cleanCjkSpaces and trimLines.
  OcrOptions lineOpts = options;
  lineOpts.cleanCjkSpaces = false;
  lineOpts.trimLines = false;
  return BuildResultFromLines(lines, {}, lineOpts);
}

std::string FormatPreview(std::string_view text, size_t maxLines, size_t maxChars) {
  if (text.empty() || maxLines == 0 || maxChars == 0) return {};
  std::string out;
  size_t lines = 1;
  size_t chars = 0;
  bool truncated = false;
  for (size_t i = 0; i < text.size();) {
    size_t pos = i;
    char32_t cp = NextCodePoint(text, i);
    if (cp == '\r') continue;
    if (cp == '\n') {
      if (lines >= maxLines) {
        truncated = true;
        break;
      }
      lines++;
      chars++;
      out.push_back('\n');
      continue;
    }
    if (chars >= maxChars) {
      truncated = true;
      break;
    }
    out.append(text.data() + pos, i - pos);
    chars++;
  }
  if (truncated) {
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n' || out.back() == '\t')) out.pop_back();
    out += "…";
  }
  return out;
}

}  // namespace ProjectKey::Ocr
