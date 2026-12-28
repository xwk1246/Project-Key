// Domain names typed among Zhuyin: which endings make one, as the period and the hyphen are Zhuyin keys too.
#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string_view>

namespace ProjectKey {

// A domain typed in mixed input (#68): its period and hyphen are Zhuyin keys, so only these endings make
// one. In Zhuyin typed with tones ㄡ ends a syllable and a tone follows it, never a letter.
inline constexpr std::string_view kTopLevelDomains[] = {"ai", "app", "biz", "ca", "cc", "cn", "co", "com", "de", "dev",
                                                        "edu", "eu", "fr", "gov", "hk", "info", "io", "jp", "kr", "me",
                                                        "mo", "net", "org", "sg", "tv", "tw", "uk", "us", "xyz"};
// IANA's, these included. A domain ending with one of the others is only offered, as the Zhuyin its keys
// spell stays first.
inline constexpr std::string_view kAllTopLevelDomains[] = {
#include "engines/zhuyin/TopLevelDomains.inc"
};
// Only explicit public suffixes can follow a leading dot without a registrant label.
inline constexpr std::string_view kCompoundSuffixes[] = {
    ".com.tw", ".net.tw", ".org.tw", ".edu.tw", ".gov.tw", ".co.jp", ".co.uk",
    ".com.au", ".net.au", ".org.au", ".com.hk", ".com.cn", ".com.sg",
};

// Domain names' own limits, longer than an English word's 32 keys.
inline constexpr size_t kMaxDomainLength = 253;
inline constexpr size_t kMaxDomainLabel = 63;

enum class DomainEnding { kNone, kCommon, kOther };

inline DomainEnding TopLevelDomainOf(std::string_view label) {
  if (std::find(std::begin(kTopLevelDomains), std::end(kTopLevelDomains), label) != std::end(kTopLevelDomains)) {
    return DomainEnding::kCommon;
  }
  bool listed = std::binary_search(std::begin(kAllTopLevelDomains), std::end(kAllTopLevelDomains), label);
  return listed ? DomainEnding::kOther : DomainEnding::kNone;
}

// Labels of letters, digits and inner hyphens, two or more, the last a top-level domain: example.com.tw.
inline DomainEnding DomainOf(std::string_view text) {
  if (text.size() > kMaxDomainLength) return DomainEnding::kNone;
  size_t labels = 0;
  for (size_t start = 0;; labels++) {
    size_t end = std::min(text.find('.', start), text.size());
    std::string_view label = text.substr(start, end - start);
    if (label.empty() || label.size() > kMaxDomainLabel || label.front() == '-' || label.back() == '-') {
      return DomainEnding::kNone;
    }
    for (char c : label) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return DomainEnding::kNone;
    }
    if (end == text.size()) return labels >= 1 ? TopLevelDomainOf(label) : DomainEnding::kNone;
    start = end + 1;
  }
}

}  // namespace ProjectKey
