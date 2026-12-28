#include "engines/GlideDecoder.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_set>

#include "Mandarin/Mandarin.h"
#include "engines/IComposer.h"

namespace ProjectKey {

using Formosa::Mandarin::BopomofoKeyboardLayout;
using Formosa::Mandarin::BopomofoSyllable;

namespace {

constexpr size_t kSamples = 32;
constexpr float kPi = 3.14159265358979323846f;

struct Vec2 {
  float x = 0.0f;
  float y = 0.0f;
};

float Dist(Vec2 a, Vec2 b) { return std::hypot(a.x - b.x, a.y - b.y); }

// Key lookup table indexed by ASCII byte.
struct KeyGrid {
  std::array<Vec2, 128> pos{};
  std::array<bool, 128> present{};
  std::vector<std::pair<char, Vec2>> list;
  float pitch = 1.0f;

  static KeyGrid Build(const std::vector<GlideKey>& keys) {
    KeyGrid g;
    // Estimate horizontal pitch from median key width or horizontal neighbor spacing.
    std::vector<float> widths;
    widths.reserve(keys.size());
    for (const GlideKey& k : keys) {
      if (k.w > 0.0f) widths.push_back(k.w);
    }
    if (!widths.empty()) {
      std::sort(widths.begin(), widths.end());
      g.pitch = std::max(1.0f, widths[widths.size() / 2] * 1.12f);
    } else if (keys.size() >= 2) {
      float best = std::numeric_limits<float>::infinity();
      for (size_t i = 0; i < keys.size(); ++i) {
        for (size_t j = i + 1; j < keys.size(); ++j) {
          float d = std::hypot(keys[i].x - keys[j].x, keys[i].y - keys[j].y);
          if (d > 1.0f && d < best) best = d;
        }
      }
      if (std::isfinite(best)) g.pitch = best;
    }
    g.list.reserve(keys.size());
    for (const GlideKey& k : keys) {
      unsigned char uc = static_cast<unsigned char>(k.key);
      if (uc >= 128) continue;
      Vec2 norm{k.x / g.pitch, k.y / g.pitch};
      g.pos[uc] = norm;
      g.present[uc] = true;
      g.list.emplace_back(k.key, norm);
    }
    return g;
  }

  std::vector<char> nearestKeys(Vec2 p, size_t maxCount, float maxDist) const {
    std::vector<std::pair<float, char>> scored;
    scored.reserve(list.size());
    for (const auto& [ch, center] : list) {
      float d = Dist(p, center);
      if (d <= maxDist) scored.emplace_back(d, ch);
    }
    std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<char> out;
    for (size_t i = 0; i < std::min(maxCount, scored.size()); ++i) out.push_back(scored[i].second);
    return out;
  }
};

// Resamples a polyline into N arc-length-uniform points.
std::array<Vec2, kSamples> Resample(const std::vector<Vec2>& pts) {
  std::array<Vec2, kSamples> out{};
  if (pts.empty()) return out;
  if (pts.size() == 1) {
    out.fill(pts[0]);
    return out;
  }
  std::vector<float> cum(pts.size(), 0.0f);
  for (size_t i = 1; i < pts.size(); ++i) cum[i] = cum[i - 1] + Dist(pts[i - 1], pts[i]);
  const float total = cum.back();
  if (total <= 1e-5f) {
    out.fill(pts[0]);
    return out;
  }
  size_t seg = 0;
  for (size_t i = 0; i < kSamples; ++i) {
    const float target = total * static_cast<float>(i) / static_cast<float>(kSamples - 1);
    while (seg + 2 < pts.size() && cum[seg + 1] < target) ++seg;
    const float span = cum[seg + 1] - cum[seg];
    const float t = span > 1e-6f ? std::clamp((target - cum[seg]) / span, 0.0f, 1.0f) : 0.0f;
    out[i] = {pts[seg].x + t * (pts[seg + 1].x - pts[seg].x), pts[seg].y + t * (pts[seg + 1].y - pts[seg].y)};
  }
  return out;
}

// Normalizes a resampled curve to zero-mean and unit scale (SHARK2 shape channel).
std::array<Vec2, kSamples> NormalizeShape(const std::array<Vec2, kSamples>& pts) {
  float meanX = 0.0f, meanY = 0.0f;
  float minX = pts[0].x, maxX = pts[0].x, minY = pts[0].y, maxY = pts[0].y;
  for (const Vec2& p : pts) {
    meanX += p.x;
    meanY += p.y;
    minX = std::min(minX, p.x);
    maxX = std::max(maxX, p.x);
    minY = std::min(minY, p.y);
    maxY = std::max(maxY, p.y);
  }
  meanX /= static_cast<float>(kSamples);
  meanY /= static_cast<float>(kSamples);
  const float scale = std::max({maxX - minX, maxY - minY, 1.0f});
  std::array<Vec2, kSamples> out{};
  for (size_t i = 0; i < kSamples; ++i) {
    out[i] = {(pts[i].x - meanX) / scale, (pts[i].y - meanY) / scale};
  }
  return out;
}

struct PreparedPath {
  std::vector<Vec2> clean;
  std::array<Vec2, kSamples> resampled{};
  std::array<Vec2, kSamples> shape{};
  std::vector<Vec2> turns;  // sharp direction-change vertices along the trajectory
  float arcLength = 0.0f;
  float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;

  static PreparedPath Build(const std::vector<GlidePoint>& raw, float pitch) {
    PreparedPath pp;
    if (raw.empty() || pitch <= 0.0f) return pp;
    pp.clean.reserve(raw.size());
    for (const GlidePoint& gp : raw) {
      Vec2 p{gp.x / pitch, gp.y / pitch};
      if (pp.clean.empty() || Dist(pp.clean.back(), p) >= 0.08f) pp.clean.push_back(p);
    }
    Vec2 last{raw.back().x / pitch, raw.back().y / pitch};
    if (pp.clean.empty() || Dist(pp.clean.back(), last) > 1e-4f) pp.clean.push_back(last);
    if (pp.clean.size() < 2) return pp;

    pp.minX = pp.maxX = pp.clean[0].x;
    pp.minY = pp.maxY = pp.clean[0].y;
    for (size_t i = 0; i < pp.clean.size(); ++i) {
      pp.minX = std::min(pp.minX, pp.clean[i].x);
      pp.maxX = std::max(pp.maxX, pp.clean[i].x);
      pp.minY = std::min(pp.minY, pp.clean[i].y);
      pp.maxY = std::max(pp.maxY, pp.clean[i].y);
      if (i > 0) pp.arcLength += Dist(pp.clean[i - 1], pp.clean[i]);
    }
    pp.resampled = Resample(pp.clean);
    pp.shape = NormalizeShape(pp.resampled);

    // Extract sharp turning vertices (angle change >= 42 deg) spaced at least 0.55 key-widths apart.
    constexpr float kTurnThresholdRad = 42.0f * kPi / 180.0f;
    for (size_t i = 2; i + 2 < kSamples; ++i) {
      Vec2 v1{pp.resampled[i].x - pp.resampled[i - 2].x, pp.resampled[i].y - pp.resampled[i - 2].y};
      Vec2 v2{pp.resampled[i + 2].x - pp.resampled[i].x, pp.resampled[i + 2].y - pp.resampled[i].y};
      float l1 = std::hypot(v1.x, v1.y), l2 = std::hypot(v2.x, v2.y);
      if (l1 < 0.12f || l2 < 0.12f) continue;
      float cosA = std::clamp((v1.x * v2.x + v1.y * v2.y) / (l1 * l2), -1.0f, 1.0f);
      float angle = std::acos(cosA);
      if (angle < kTurnThresholdRad) continue;
      // Local peak check vs neighbors.
      auto angleAt = [&](size_t idx) {
        Vec2 a{pp.resampled[idx].x - pp.resampled[idx - 2].x, pp.resampled[idx].y - pp.resampled[idx - 2].y};
        Vec2 b{pp.resampled[idx + 2].x - pp.resampled[idx].x, pp.resampled[idx + 2].y - pp.resampled[idx].y};
        float la = std::hypot(a.x, a.y), lb = std::hypot(b.x, b.y);
        if (la < 0.12f || lb < 0.12f) return 0.0f;
        return std::acos(std::clamp((a.x * b.x + a.y * b.y) / (la * lb), -1.0f, 1.0f));
      };
      if (i > 2 && angleAt(i - 1) > angle) continue;
      if (i + 3 < kSamples && angleAt(i + 1) >= angle) continue;
      if (Dist(pp.resampled[i], pp.resampled.front()) < 0.55f ||
          Dist(pp.resampled[i], pp.resampled.back()) < 0.55f) {
        continue;
      }
      if (!pp.turns.empty() && Dist(pp.turns.back(), pp.resampled[i]) < 0.55f) continue;
      pp.turns.push_back(pp.resampled[i]);
    }
    return pp;
  }
};

std::string CollapseRepeats(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (out.empty() || out.back() != c) out.push_back(c);
  }
  return out;
}

// Scores how closely a candidate key sequence `collapsedKeys` matches `path` geometrically (lower is better).
double GeometricCost(std::string_view collapsedKeys, const PreparedPath& path, const KeyGrid& grid,
                     std::vector<Vec2>& scratchVerts) {
  scratchVerts.clear();
  for (char c : collapsedKeys) {
    unsigned char uc = static_cast<unsigned char>(c);
    if (uc >= 128 || !grid.present[uc]) return 1e9;
    scratchVerts.push_back(grid.pos[uc]);
  }
  const size_t K = scratchVerts.size();
  if (K < 2) return 1e9;

  const float startDist = Dist(path.resampled.front(), scratchVerts.front());
  const float endDist = Dist(path.resampled.back(), scratchVerts.back());

  // Monotonic ordered alignment DP: align vertex j in [0..K-1] to sample index u in [0..kSamples-1].
  float dpPrev[kSamples], dpCurr[kSamples];
  for (size_t u = 0; u < kSamples; ++u) dpPrev[u] = std::numeric_limits<float>::infinity();
  dpPrev[0] = Dist(scratchVerts[0], path.resampled[0]);
  for (size_t j = 1; j < K; ++j) {
    float runningMin = std::numeric_limits<float>::infinity();
    for (size_t u = 0; u < kSamples; ++u) {
      runningMin = std::min(runningMin, dpPrev[u]);
      dpCurr[u] = runningMin + Dist(scratchVerts[j], path.resampled[u]);
    }
    std::copy(dpCurr, dpCurr + kSamples, dpPrev);
  }
  const float alignErr = dpPrev[kSamples - 1] / static_cast<float>(K);

  // SHARK2 location + shape channels against resampled ideal polyline.
  const std::array<Vec2, kSamples> ideal = Resample(scratchVerts);
  const std::array<Vec2, kSamples> idealShape = NormalizeShape(ideal);
  float locSum = 0.0f, shapeSum = 0.0f;
  for (size_t i = 0; i < kSamples; ++i) {
    locSum += Dist(ideal[i], path.resampled[i]);
    shapeSum += Dist(idealShape[i], path.shape[i]);
  }
  const float locErr = locSum / static_cast<float>(kSamples);
  const float shapeErr = shapeSum / static_cast<float>(kSamples);

  // Penalize sharp turns in the user's trajectory that aren't explained by any vertex in the candidate.
  float turnMiss = 0.0f;
  for (const Vec2& tp : path.turns) {
    float best = std::numeric_limits<float>::infinity();
    for (const Vec2& v : scratchVerts) best = std::min(best, Dist(tp, v));
    if (best > 0.85f) turnMiss += (best - 0.85f);
  }

  return 1.65 * startDist + 1.65 * endDist + 1.15 * alignErr + 1.0 * locErr + 0.9 * shapeErr + 1.2 * turnMiss;
}

// Fast Stage-1 filter for English candidates before full SHARK2 scoring.
bool PassesFastEnglishFilter(std::string_view collapsed, const PreparedPath& path, const KeyGrid& grid) {
  if (collapsed.size() < 2) return false;
  float idealLen = 0.0f;
  Vec2 prev{};
  for (size_t i = 0; i < collapsed.size(); ++i) {
    unsigned char uc = static_cast<unsigned char>(collapsed[i]);
    if (uc >= 128 || !grid.present[uc]) return false;
    Vec2 p = grid.pos[uc];
    if (p.x < path.minX - 1.35f || p.x > path.maxX + 1.35f ||
        p.y < path.minY - 1.35f || p.y > path.maxY + 1.35f) {
      return false;
    }
    if (i > 0) idealLen += Dist(prev, p);
    prev = p;
  }
  if (idealLen < path.arcLength * 0.42f || idealLen > path.arcLength * 2.15f + 1.2f) return false;
  // Every vertex must pass reasonably close to at least one sampled point.
  for (char c : collapsed) {
    Vec2 p = grid.pos[static_cast<unsigned char>(c)];
    float best = std::numeric_limits<float>::infinity();
    for (const Vec2& r : path.resampled) best = std::min(best, Dist(p, r));
    if (best > 1.35f) return false;
  }
  return true;
}

// High-frequency everyday English words ranked in 3 frequency tiers so common words cleanly beat
// obscure SCOWL entries with similar swipe paths (e.g. "the" > "thee", "hello" > "helot", "world" > "wold").
const std::unordered_map<std::string_view, double>& CommonEnglishPriors() {
  static const std::unordered_map<std::string_view, double> priors = [] {
    std::unordered_map<std::string_view, double> m;
    // Tier 1: ultra-high-frequency function & everyday words (+1.35)
    static constexpr const char* kTier1[] = {
        "the", "be", "to", "of", "and", "in", "that", "have", "it", "for", "not", "on", "with", "he", "as",
        "you", "do", "at", "this", "but", "his", "by", "from", "they", "we", "say", "her", "she", "or", "an",
        "will", "my", "one", "all", "would", "there", "their", "what", "so", "up", "out", "if", "about", "who",
        "get", "which", "go", "me", "when", "make", "can", "like", "time", "no", "just", "him", "know", "take",
        "people", "into", "year", "your", "good", "some", "could", "them", "see", "other", "than", "then",
        "now", "look", "only", "come", "its", "over", "think", "also", "back", "after", "use", "two", "how",
        "our", "work", "first", "well", "way", "even", "new", "want", "because", "any", "these", "give", "day",
        "most", "us", "is", "are", "was", "were", "been", "has", "had", "did", "does", "am", "very", "here",
        "more", "much", "need", "ok", "okay", "yes", "hello", "hey", "hi", "thanks", "thank", "please", "sorry",
        "good", "great", "nice", "love", "today", "tomorrow", "tonight", "world", "right", "still", "should",
        "where", "why", "really", "sure", "maybe", "always", "never", "home", "best", "let", "got", "going",
    };
    // Tier 2: very common conversation / work / tech words (+0.85)
    static constexpr const char* kTier2[] = {
        "find", "tell", "ask", "seem", "feel", "try", "leave", "call", "keep", "begin", "help", "talk", "turn",
        "start", "show", "hear", "play", "run", "move", "live", "believe", "hold", "bring", "happen", "write",
        "provide", "sit", "stand", "lose", "pay", "meet", "include", "continue", "set", "learn", "change",
        "lead", "understand", "watch", "follow", "stop", "create", "speak", "read", "allow", "add", "spend",
        "grow", "open", "walk", "win", "offer", "remember", "consider", "appear", "buy", "wait", "serve",
        "send", "expect", "build", "stay", "fall", "cut", "reach", "remain", "suggest", "raise", "pass",
        "sell", "require", "report", "decide", "pull", "return", "explain", "hope", "develop", "carry",
        "break", "receive", "agree", "support", "hit", "produce", "eat", "cover", "catch", "draw", "choose",
        "morning", "afternoon", "evening", "night", "week", "month", "minute", "hour", "second", "yesterday",
        "friend", "family", "money", "water", "food", "coffee", "lunch", "dinner", "breakfast", "place",
        "room", "house", "office", "school", "company", "team", "project", "meeting", "email", "message",
        "phone", "mobile", "iphone", "ipad", "mac", "macos", "windows", "linux", "android", "apple", "google",
        "keyboard", "screen", "app", "code", "test", "bug", "fix", "build", "commit", "push", "pull", "merge",
        "branch", "file", "folder", "data", "model", "server", "client", "update", "version", "install",
        "setting", "settings", "feature", "issue", "check", "done", "ready", "soon", "later", "before",
        "during", "without", "between", "through", "around", "against", "under", "again", "already", "almost",
        "enough", "every", "everything", "everyone", "something", "someone", "nothing", "anything", "anyone",
        "actually", "probably", "definitely", "usually", "sometimes", "together", "different", "important",
        "possible", "available", "better", "pretty", "little", "long", "small", "large", "high", "low",
        "fast", "slow", "quick", "easy", "hard", "happy", "busy", "free", "late", "early", "next", "last",
        "same", "true", "false", "wrong", "fine", "cool", "awesome", "perfect", "welcome", "happy", "birthday",
        "taiwan", "taipei", "chinese", "english", "japanese", "input", "typing", "swipe", "glide", "search",
    };
    // Tier 3: common general vocabulary (+0.40)
    static constexpr const char* kTier3[] = {
        "number", "part", "child", "eye", "woman", "man", "world", "life", "hand", "case", "point", "group",
        "problem", "fact", "thing", "state", "system", "program", "question", "government", "area", "story",
        "study", "book", "word", "business", "side", "kind", "head", "service", "power", "game", "line", "end",
        "member", "law", "car", "city", "name", "president", "idea", "body", "information", "parent", "face",
        "level", "door", "health", "person", "art", "war", "history", "party", "result", "reason", "research",
        "girl", "boy", "moment", "air", "teacher", "force", "education", "foot", "music", "color", "sound",
        "paper", "table", "light", "voice", "class", "plan", "note", "list", "link", "page", "site", "post",
        "photo", "video", "image", "text", "chat", "share", "save", "delete", "copy", "paste", "click", "tap",
        "press", "close", "cancel", "confirm", "accept", "error", "warning", "success", "failed", "loading",
        "online", "offline", "network", "wifi", "battery", "memory", "speed", "latency", "smooth", "clean",
    };
    for (const char* w : kTier1) m[w] = 1.35;
    for (const char* w : kTier2) m.emplace(w, 0.85);
    for (const char* w : kTier3) m.emplace(w, 0.40);
    return m;
  }();
  return priors;
}

std::vector<uint32_t> TrailingHan(const std::string& text, size_t maxCount) {
  std::vector<uint32_t> cps = CharModel::CodePoints(text);
  std::vector<uint32_t> han;
  for (auto it = cps.rbegin(); it != cps.rend() && han.size() < maxCount; ++it) {
    if (CharModel::IsHan(*it)) han.push_back(*it);
  }
  std::reverse(han.begin(), han.end());
  return han;
}

}  // namespace

GlideDecoder::GlideDecoder(std::shared_ptr<Lexicon> lm, std::shared_ptr<const CharModel> chars,
                           std::shared_ptr<const EnglishWords> english,
                           std::shared_ptr<const MixedWords> mixed)
    : lm_(std::move(lm)), chars_(std::move(chars)), english_(std::move(english)), mixed_(std::move(mixed)) {}

void GlideDecoder::warmUp() {
  std::lock_guard<std::mutex> lock(mutex_);
  ensureZhuyinIndex();
  ensureEnglishIndex();
}

void GlideDecoder::ensureZhuyinIndex() {
  if (zhuyinBuilt_ || !lm_) return;
  zhuyinBuilt_ = true;
  static const std::vector<std::string> kPlaces[4] = {
      {"", "ㄅ", "ㄆ", "ㄇ", "ㄈ", "ㄉ", "ㄊ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ", "ㄐ", "ㄑ", "ㄒ", "ㄓ", "ㄔ", "ㄕ", "ㄖ", "ㄗ", "ㄘ", "ㄙ"},
      {"", "ㄧ", "ㄨ", "ㄩ"},
      {"", "ㄚ", "ㄛ", "ㄜ", "ㄝ", "ㄞ", "ㄟ", "ㄠ", "ㄡ", "ㄢ", "ㄣ", "ㄤ", "ㄥ", "ㄦ"},
      {"", "ˊ", "ˇ", "ˋ", "˙"},
  };
  const BopomofoKeyboardLayout* layout = BopomofoKeyboardLayout::StandardLayout();
  zhuyinEntries_.reserve(1800);
  for (const std::string& c : kPlaces[0]) {
    for (const std::string& m : kPlaces[1]) {
      for (const std::string& v : kPlaces[2]) {
        if (c.empty() && m.empty() && v.empty()) continue;
        const std::string bare = c + m + v;
        double bestUntonedScore = -100.0;
        std::vector<uint32_t> untonedTopChars;
        for (const std::string& t : kPlaces[3]) {
          const std::string reading = bare + t;
          auto unigrams = lm_->getUnigrams(reading);
          if (unigrams.empty()) continue;
          double topScore = -100.0;
          std::vector<uint32_t> topChars;
          for (const auto& u : unigrams) {
            topScore = std::max(topScore, u.score());
            if (topChars.size() < 4) {
              auto cps = CharModel::CodePoints(u.value());
              if (cps.size() == 1 && CharModel::IsHan(cps[0])) topChars.push_back(cps[0]);
            }
          }
          if (topScore > bestUntonedScore) {
            bestUntonedScore = topScore;
            untonedTopChars = topChars;
          }
          if (!t.empty()) {
            BopomofoSyllable syl = BopomofoSyllable::FromComposedString(reading);
            std::string keys = layout->keySequenceFromSyllable(syl);
            if (keys.size() >= 2) {
              zhuyinEntries_.push_back({std::move(keys), reading, topScore, std::move(topChars)});
            }
          }
        }
        if (bestUntonedScore > -90.0) {
          BopomofoSyllable syl = BopomofoSyllable::FromComposedString(bare);
          std::string keys = layout->keySequenceFromSyllable(syl);
          if (keys.size() >= 2) {
            zhuyinEntries_.push_back({std::move(keys), bare + IComposer::kAnyTone, bestUntonedScore,
                                      std::move(untonedTopChars)});
          }
        }
      }
    }
  }
}

const std::vector<GlideDecoder::PinyinEntry>& GlideDecoder::ensurePinyinIndex(Romanization r) {
  auto it = pinyinTables_.find(static_cast<int>(r));
  if (it != pinyinTables_.end()) return it->second;
  std::vector<PinyinEntry> entries;
  if (r != Romanization::kNone && lm_) {
    const std::vector<std::string> spellings = Reading::AllSpellings(r);
    entries.reserve(spellings.size());
    for (const std::string& sp : spellings) {
      if (sp.size() < 2) continue;
      double bestScore = -12.0;
      for (const std::string& syl : Reading::WholeSyllables(r, sp)) {
        for (const char* tone : {"", "ˊ", "ˇ", "ˋ", "˙"}) {
          auto unigrams = lm_->getUnigrams(syl + tone);
          if (!unigrams.empty()) bestScore = std::max(bestScore, unigrams.front().score());
        }
      }
      if (bestScore > -11.5) entries.push_back({sp, bestScore});
    }
  }
  return pinyinTables_.emplace(static_cast<int>(r), std::move(entries)).first->second;
}

void GlideDecoder::ensureEnglishIndex() {
  if (englishBuilt_) return;
  englishBuilt_ = true;
  const auto& common = CommonEnglishPriors();
  std::unordered_set<std::string> seen;

  auto addWord = [&](std::string_view raw, double extraBonus) {
    if (raw.size() < 2 || raw.size() > 18) return;
    std::string lower;
    lower.reserve(raw.size());
    for (char c : raw) {
      if (!std::isalpha(static_cast<unsigned char>(c))) return;
      lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (!seen.insert(lower).second) return;
    std::string collapsed = CollapseRepeats(lower);
    if (collapsed.size() < 2) return;
    double prior = extraBonus;
    if (auto it = common.find(lower); it != common.end()) prior = std::max(prior, it->second);
    // Gentle preference for everyday word lengths (3..8 chars) over 15-letter obscure derivatives.
    if (lower.size() > 9) prior -= 0.08 * static_cast<double>(lower.size() - 9);
    std::string display = lower;
    if (mixed_) {
      if (std::optional<std::string> official = mixed_->officialCase(lower)) display = *official;
    }
    const size_t bucket = static_cast<size_t>(lower.front() - 'a') * 26 + static_cast<size_t>(lower.back() - 'a');
    englishBuckets_[bucket].push_back({std::move(lower), std::move(collapsed), std::move(display), prior});
  };

  // Seed common words first so even without english-words.txt loaded, everyday English glides still work.
  for (const auto& [w, bonus] : common) addWord(w, bonus);
  if (english_) {
    english_->forEachWord([&](std::string_view w) { addWord(w, 0.0); });
  }
}

std::vector<GlideCandidate> GlideDecoder::decodeZhuyin(const std::vector<GlidePoint>& points,
                                                       const std::vector<GlideKey>& keys,
                                                       bool abbreviated,
                                                       const std::string& hanBefore,
                                                       size_t maxResults) {
  std::lock_guard<std::mutex> lock(mutex_);
  ensureZhuyinIndex();
  if (points.size() < 2 || keys.empty() || maxResults == 0) return {};

  const KeyGrid grid = KeyGrid::Build(keys);
  const PreparedPath path = PreparedPath::Build(points, grid.pitch);
  if (path.clean.size() < 2 || path.arcLength < 0.7f) return {};

  const std::vector<char> startNear = grid.nearestKeys(path.resampled.front(), 4, 1.15f);
  const std::vector<char> endNear = grid.nearestKeys(path.resampled.back(), 4, 1.15f);
  if (startNear.empty() || endNear.empty()) return {};

  auto inVec = [](const std::vector<char>& v, char c) { return std::find(v.begin(), v.end(), c) != v.end(); };

  const std::vector<uint32_t> ctxHan = TrailingHan(hanBefore, 2);
  const bool useCtx = chars_ && chars_->isLoaded() && !ctxHan.empty();
  const uint32_t ctxFirst = ctxHan.size() >= 2 ? ctxHan[0] : CharModel::kBoundary;
  const uint32_t ctxSecond = !ctxHan.empty() ? ctxHan.back() : CharModel::kBoundary;

  std::unordered_map<std::string, double> bestByKeys;
  std::vector<Vec2> scratchVerts;

  // Candidate Set A: valid single Daqian syllables (untoned and toned, 2..4 keys).
  for (const ZhuyinEntry& e : zhuyinEntries_) {
    if (!inVec(startNear, e.keys.front()) || !inVec(endNear, e.keys.back())) continue;
    const double geo = GeometricCost(e.keys, path, grid, scratchVerts);
    if (geo > 4.2) continue;
    double lmTerm = 0.22 * std::clamp(e.dictScore, -8.0, 0.0);
    if (useCtx && !e.topChars.empty()) {
      double pSum = 0.0;
      for (uint32_t cp : e.topChars) pSum += chars_->probability(ctxFirst, ctxSecond, cp);
      if (pSum > 1e-9) lmTerm += 0.12 * std::clamp(std::log10(pSum), -6.0, 0.0);
    }
    const double score = -geo + lmTerm;
    auto it = bestByKeys.find(e.keys);
    if (it == bestByKeys.end() || score > it->second) bestByKeys[e.keys] = score;
  }

  // Candidate Set B: multi-syllable abbreviated glides (e.g. ㄋ→ㄏ "你好", ㄨ→ㄇ "我們", ㄅ→ㄎ→ㄑ "不客氣").
  if (abbreviated && lm_) {
    const BopomofoKeyboardLayout* layout = BopomofoKeyboardLayout::StandardLayout();
    std::vector<Vec2> anchors;
    anchors.push_back(path.resampled.front());
    for (size_t i = 0; i < path.turns.size() && anchors.size() < 4; ++i) anchors.push_back(path.turns[i]);
    anchors.push_back(path.resampled.back());

    std::vector<std::vector<char>> options;
    options.reserve(anchors.size());
    for (const Vec2& a : anchors) {
      std::vector<char> near = grid.nearestKeys(a, 2, 0.95f);
      std::vector<char> valid;
      for (char k : near) {
        BopomofoSyllable s = layout->syllableFromKeySequence(std::string(1, k));
        if (!s.isEmpty() && !s.hasToneMarker()) valid.push_back(k);
      }
      if (!valid.empty()) options.push_back(std::move(valid));
    }

    auto scorePhraseSpan = [&](const std::vector<std::string>& syms, size_t from, size_t count) -> std::optional<double> {
      if (count < 2) return std::nullopt;
      double bestScore = -100.0;
      const auto readings = lm_->matchingReadings(syms[from], count);
      for (const std::string& r : readings) {
        size_t pos = 0;
        bool match = true;
        for (size_t idx = 0; idx < count; ++idx) {
          size_t sep = r.find('-', pos);
          const bool last = (idx + 1 == count);
          if ((sep == std::string::npos) != last) {
            match = false;
            break;
          }
          std::string_view part(r.data() + pos, (last ? r.size() : sep) - pos);
          if (!part.starts_with(syms[from + idx])) {
            match = false;
            break;
          }
          pos = sep + 1;
        }
        if (!match) continue;
        auto unigrams = lm_->getUnigrams(r);
        if (!unigrams.empty()) bestScore = std::max(bestScore, unigrams.front().score());
      }
      if (bestScore <= -90.0) return std::nullopt;
      return bestScore;
    };

    auto scoreAbbrevPhrase = [&](const std::string& seq) -> std::optional<double> {
      if (seq.size() < 2 || seq.size() > 4) return std::nullopt;
      std::vector<std::string> syms;
      syms.reserve(seq.size());
      for (char k : seq) {
        BopomofoSyllable s = layout->syllableFromKeySequence(std::string(1, k));
        if (s.isEmpty() || s.hasToneMarker()) return std::nullopt;
        syms.push_back(s.composedString());
      }
      if (auto whole = scorePhraseSpan(syms, 0, syms.size())) return whole;
      // Support two-word abbreviated glides like ㄨㄇㄧㄑ (我們 + 一起/要求).
      if (syms.size() == 4) {
        auto left = scorePhraseSpan(syms, 0, 2);
        auto right = scorePhraseSpan(syms, 2, 2);
        if (left && right) return 0.5 * (*left + *right) - 0.3;
      }
      return std::nullopt;
    };

    if (options.size() >= 2 && options.size() <= 4) {
      std::string seq;
      auto gen = [&](auto&& self, size_t idx) -> void {
        if (idx == options.size()) {
          if (seq.size() < 2) return;
          if (bestByKeys.count(seq)) return;  // already evaluated as single syllable (ZhuyinComposer handles split!)
          const double geo = GeometricCost(seq, path, grid, scratchVerts);
          if (geo > 3.8) return;
          if (auto phraseScore = scoreAbbrevPhrase(seq)) {
            const double score = -geo + 0.22 * std::clamp(*phraseScore, -8.0, 0.0) - 0.15;
            auto it = bestByKeys.find(seq);
            if (it == bestByKeys.end() || score > it->second) bestByKeys[seq] = score;
          }
          return;
        }
        for (char k : options[idx]) {
          if (!seq.empty() && seq.back() == k) continue;
          seq.push_back(k);
          self(self, idx + 1);
          seq.pop_back();
        }
      };
      gen(gen, 0);
    }
  }

  std::vector<GlideCandidate> out;
  out.reserve(bestByKeys.size());
  for (auto& [k, s] : bestByKeys) out.push_back({k, s});
  std::sort(out.begin(), out.end(), [](const GlideCandidate& a, const GlideCandidate& b) {
    return a.score != b.score ? a.score > b.score : a.text < b.text;
  });
  if (out.size() > maxResults) out.resize(maxResults);
  return out;
}

std::vector<GlideCandidate> GlideDecoder::decodePinyin(const std::vector<GlidePoint>& points,
                                                       const std::vector<GlideKey>& keys,
                                                       Romanization romanization,
                                                       bool abbreviated,
                                                       size_t maxResults) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (points.size() < 2 || keys.empty() || romanization == Romanization::kNone || maxResults == 0) return {};

  const auto& entries = ensurePinyinIndex(romanization);
  const KeyGrid grid = KeyGrid::Build(keys);
  const PreparedPath path = PreparedPath::Build(points, grid.pitch);
  if (path.clean.size() < 2 || path.arcLength < 0.7f) return {};

  const std::vector<char> startNear = grid.nearestKeys(path.resampled.front(), 4, 1.15f);
  const std::vector<char> endNear = grid.nearestKeys(path.resampled.back(), 4, 1.15f);
  if (startNear.empty() || endNear.empty()) return {};

  auto inVec = [](const std::vector<char>& v, char c) { return std::find(v.begin(), v.end(), c) != v.end(); };

  std::unordered_map<std::string, double> bestByKeys;
  std::vector<Vec2> scratchVerts;

  // Candidate Set A: valid single Pinyin/Shuangpin syllables.
  for (const PinyinEntry& e : entries) {
    if (!inVec(startNear, e.keys.front()) || !inVec(endNear, e.keys.back())) continue;
    std::string collapsed = CollapseRepeats(e.keys);
    if (collapsed.size() < 2) continue;
    const double geo = GeometricCost(collapsed, path, grid, scratchVerts);
    if (geo > 4.2) continue;
    const double score = -geo + 0.22 * std::clamp(e.dictScore, -8.0, 0.0);
    auto it = bestByKeys.find(e.keys);
    if (it == bestByKeys.end() || score > it->second) bestByKeys[e.keys] = score;
  }

  // Candidate Set B: abbreviated initial glides (e.g. "nh", "wsm", "tw") when abbreviated is enabled.
  if (abbreviated && !Reading::IsShuangpin(romanization)) {
    std::vector<Vec2> anchors;
    anchors.push_back(path.resampled.front());
    for (size_t i = 0; i < path.turns.size() && anchors.size() < 4; ++i) anchors.push_back(path.turns[i]);
    anchors.push_back(path.resampled.back());

    std::vector<std::vector<char>> options;
    for (const Vec2& a : anchors) {
      std::vector<char> near = grid.nearestKeys(a, 2, 0.95f);
      std::vector<char> valid;
      for (char k : near) {
        if (k >= 'a' && k <= 'z' && !Reading::InitialsFor(romanization, std::string(1, k)).empty()) valid.push_back(k);
      }
      if (!valid.empty()) options.push_back(std::move(valid));
    }
    if (options.size() >= 2 && options.size() <= 4) {
      std::string seq;
      auto gen = [&](auto&& self, size_t idx) -> void {
        if (idx == options.size()) {
          if (seq.size() < 2 || bestByKeys.count(seq)) return;
          const double geo = GeometricCost(seq, path, grid, scratchVerts);
          if (geo > 3.5) return;
          const double score = -geo - 0.85;  // prefer exact full Pinyin spellings when similarly aligned
          auto it = bestByKeys.find(seq);
          if (it == bestByKeys.end() || score > it->second) bestByKeys[seq] = score;
          return;
        }
        for (char k : options[idx]) {
          if (!seq.empty() && seq.back() == k) continue;
          seq.push_back(k);
          self(self, idx + 1);
          seq.pop_back();
        }
      };
      gen(gen, 0);
    }
  }

  std::vector<GlideCandidate> out;
  out.reserve(bestByKeys.size());
  for (auto& [k, s] : bestByKeys) out.push_back({k, s});
  std::sort(out.begin(), out.end(), [](const GlideCandidate& a, const GlideCandidate& b) {
    return a.score != b.score ? a.score > b.score : a.text < b.text;
  });
  if (out.size() > maxResults) out.resize(maxResults);
  return out;
}

std::vector<GlideCandidate> GlideDecoder::decodeEnglish(const std::vector<GlidePoint>& points,
                                                        const std::vector<GlideKey>& keys,
                                                        size_t maxResults) {
  std::lock_guard<std::mutex> lock(mutex_);
  ensureEnglishIndex();
  if (points.size() < 2 || keys.empty() || maxResults == 0) return {};

  const KeyGrid grid = KeyGrid::Build(keys);
  const PreparedPath path = PreparedPath::Build(points, grid.pitch);
  if (path.clean.size() < 2 || path.arcLength < 0.7f) return {};

  std::vector<char> startLetters;
  for (char c : grid.nearestKeys(path.resampled.front(), 3, 1.15f)) {
    char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lc >= 'a' && lc <= 'z') startLetters.push_back(lc);
  }
  std::vector<char> endLetters;
  for (char c : grid.nearestKeys(path.resampled.back(), 3, 1.15f)) {
    char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lc >= 'a' && lc <= 'z') endLetters.push_back(lc);
  }
  if (startLetters.empty() || endLetters.empty()) return {};

  std::vector<GlideCandidate> candidates;
  std::vector<Vec2> scratchVerts;
  for (char s : startLetters) {
    for (char e : endLetters) {
      const size_t bucket = static_cast<size_t>(s - 'a') * 26 + static_cast<size_t>(e - 'a');
      for (const EnglishEntry& entry : englishBuckets_[bucket]) {
        if (!PassesFastEnglishFilter(entry.collapsed, path, grid)) continue;
        const double geo = GeometricCost(entry.collapsed, path, grid, scratchVerts);
        if (geo > 4.2) continue;
        const double score = -geo + entry.prior;
        candidates.push_back({entry.display, score});
      }
    }
  }
  std::sort(candidates.begin(), candidates.end(), [](const GlideCandidate& a, const GlideCandidate& b) {
    return a.score != b.score ? a.score > b.score : a.text < b.text;
  });
  // Deduplicate display strings and keep top maxResults.
  std::vector<GlideCandidate> out;
  out.reserve(maxResults);
  std::unordered_set<std::string> seen;
  for (GlideCandidate& c : candidates) {
    if (seen.insert(c.text).second) {
      out.push_back(std::move(c));
      if (out.size() >= maxResults) break;
    }
  }
  return out;
}

}  // namespace ProjectKey
