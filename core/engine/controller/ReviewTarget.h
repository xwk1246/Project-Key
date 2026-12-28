#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "model/Reading.h"
#include "model/LatticeDecoder.h"

namespace ProjectKey {

// UTF-8 byte offsets differ when CJK spacing inserts spaces in the sent text.
struct ReviewTarget {
  size_t rawStart, sentStart;
  size_t length;  // Same byte count in both texts: no inserted spaces inside the span.
  std::string reading;
  size_t segmentIndex = 0;
};

// Collect each unambiguous segment that can be replaced as a single span in
// both texts. Validate the entire commit, including everything after that span.
inline std::vector<ReviewTarget> FindReviewTargets(std::string_view original, std::string_view sent,
                                                    const std::vector<Segment>& segments) {
  std::vector<ReviewTarget> targets;
  size_t raw = 0, cursor = 0;
  for (size_t idx = 0; idx < segments.size(); ++idx) {
    const auto& segment = segments[idx];
    const auto& text = segment.text;
    if (original.substr(raw, text.size()) != text) return {};
    size_t start = cursor;
    for (size_t i = 0; i < text.size(); ++i) {
      // Allow one inserted ASCII space, including at the left boundary.
      if (text[i] != ' ' && cursor < sent.size() && sent[cursor] == ' ') ++cursor;
      if (i == 0) start = cursor;
      if (cursor == sent.size() || sent[cursor] != text[i]) return {};
      ++cursor;
    }
    const auto& reading = segment.reading;
    if (!text.empty() && static_cast<unsigned char>(text.front()) >= 0x80 && cursor - start == text.size() &&
        !reading.empty() && reading.front() != '_' && reading.find(LatticeDecoder::kAnyTone) == std::string::npos &&
        reading.find(Reading::kOr) == std::string::npos) {
      targets.push_back({raw, start, text.size(), reading, idx});
    }
    raw += text.size();
  }
  if (raw != original.size() || cursor != sent.size()) return {};
  return targets;
}

}  // namespace ProjectKey
