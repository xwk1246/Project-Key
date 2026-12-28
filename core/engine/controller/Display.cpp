// Controller: what the app is shown: the composition, spelled out for a romanization, the proof row and
// the candidate panel.
#include "controller/Controller.h"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "common/PanelMetrics.h"
#include "engines/pinyin/PinyinComposer.h"
#include "engines/japanese/JapaneseComposer.h"

namespace ProjectKey {

// Slice only the target word. A mixed slot can display many characters.
static bool PreviewCorrection(PanelContent& panel, const std::vector<Segment>& segments,
                              const ZhuyinComposer::Correction& item) {
  std::string before, after;
  bool found = false;
  for (const auto& segment : segments) {
    if (item.at < segment.start || item.at >= segment.start + segment.length) {
      (found ? after : before) += segment.text;
      continue;
    }
    size_t pos = 0, begin = 0, end = 0;
    for (size_t i = 0; i < segment.length; ++i) {
      if (pos == segment.text.size()) return false;
      size_t start = pos;
      NextCodePoint(segment.text, pos);
      if (segment.start + i == item.at) {
        begin = start;
        end = pos;
      }
    }
    if (pos != segment.text.size()) return false;
    before.append(segment.text, 0, begin);
    after.append(segment.text, end);
    found = true;
  }
  if (!found) return false;

  // Bound long proof rows around the selected character, including long URL slots.
  constexpr size_t context = 16;
  size_t left = before.size(), right = 0;
  for (size_t i = 0; i < context; ++i) {
    if (left) {
      --left;
      while (left && (static_cast<unsigned char>(before[left]) & 0xc0) == 0x80) --left;
    }
    if (right < after.size()) NextCodePoint(after, right);
  }
  if (left) before = "…" + before.substr(left);
  if (right < after.size()) after.replace(right, std::string::npos, "…");
  panel.segments.clear();
  if (!before.empty()) panel.segments.push_back(before);
  panel.activeSegment = static_cast<int>(panel.segments.size());
  panel.segments.push_back(item.word);
  if (!after.empty()) panel.segments.push_back(after);
  panel.doubtful.assign(panel.segments.size(), false);
  panel.caret = Utf16Length(before) + Utf16Length(item.word);
  panel.showsProof = true;
  return true;
}

// Puts a message in the proof row in place of the sentence.
static void SayInProof(PanelContent& panel, const std::string& text) {
  panel.segments = {text};
  panel.doubtful = {false};
  panel.activeSegment = -1;
  panel.caret = Utf16Length(text);
  panel.showsProof = true;
}

// Splits the proof sentence around `length` UTF-16 units at `start`, so every platform's
// proof row highlights exactly those.
static void SplitProof(PanelContent& panel, uint32_t start, uint32_t length) {
  std::string full;
  for (const std::string& segment : panel.segments) full += segment;
  const size_t from = Utf8Bytes(full, start), to = Utf8Bytes(full, start + length);
  panel.segments.clear();
  if (from > 0) panel.segments.push_back(full.substr(0, from));
  panel.activeSegment = static_cast<int>(panel.segments.size());
  panel.segments.push_back(full.substr(from, to - from));
  if (to < full.size()) panel.segments.push_back(full.substr(to));
  panel.doubtful.assign(panel.segments.size(), false);
}

Setting Controller::proofKey() const {
  return choosing_ ? Setting::kChoosingProof : Setting::kProofPreview;
}

Controller::ProofMode Controller::proofMode() const {
  return static_cast<ProofMode>(env_.settings->get(proofKey()));
}

void Controller::toggleProof() {
  Setting lastOnKey = choosing_ ? Setting::kChoosingProofLastOn : Setting::kProofPreviewLastOn;
  ProofMode mode = proofMode();
  if (mode != kProofOff) env_.settings->set(lastOnKey, mode);
  // Never toggled before: back on means 永遠, since 有可疑字時 may still show nothing.
  std::optional<int> lastOn = env_.settings->stored(lastOnKey);
  int on = lastOn ? *lastOn : kProofAlways;
  env_.settings->set(proofKey(), mode == kProofOff ? on : kProofOff);
}

bool Controller::proofVisible() const {
  if (composer_->isEmpty()) return false;
  if (env_.settings->flag(Setting::kInputWindow)) return true;  // the composition is a placeholder
  if (romanized()) return !choosing_;  // the composition shows letters, so the sentence shows here
  switch (proofMode()) {
    case kProofAlways:
      return true;
    case kProofWhenDoubtful:
      for (const Segment& segment : composer_->segments()) {
        if (segment.doubtful) return true;
      }
      return false;
    case kProofOff:
      return false;
  }
  return false;
}

// MARK: Keys

void Controller::showPanel(PanelContent content) {
  content.gridAligned = content.expanded || env_.settings->flag(Setting::kRowWidth);
  content.vertical = env_.settings->flag(Setting::kVertical);
  if (sameComposition_ && panel_ == content) return;
  panel_ = content;
  client_.showPanel(content);
}

void Controller::fillGrid(PanelContent& content) {
  int row = rowOf(selection_), rows = static_cast<int>(rowStarts_.size());
  // Collapsed: the selection's row. Expanded: up to kExpandedRows rows, scrolled to the selection.
  int first = row, shown = 1;
  if (env_.settings->flag(Setting::kVertical)) expanded_ = false;  // a column has no grid to unfold
  if (expanded_) {
    firstRow_ = std::max(std::min(firstRow_, row), row - kExpandedRows + 1);
    first = firstRow_;
    shown = std::min(kExpandedRows, rows - first);
  }
  for (int r = first; r < first + shown; r++) {
    std::vector<std::string> cells;
    for (int i = rowStarts_[r]; i < rowEnd(r); i++) cells.push_back(candidates_[i]);
    content.rows.push_back(std::move(cells));
  }
  content.selectedRow = row - first;
  content.selection = selection_ - rowStarts_[row];
  if (rows > 1) content.pageLabel = std::to_string(row + 1) + "/" + std::to_string(rows);
  content.expanded = expanded_;
}

void Controller::hidePanel() {
  rowSegment_.reset();
  pinnedRow_.reset();
  if (env_.candidatesAlwaysOpen) candidates_.clear();
  toast_.clear();
  toastHintShown_ = false;
  client_.hideHint();
  if (!panel_) return;
  panel_.reset();
  client_.hidePanel();
}

void Controller::spell(Composition& composition, std::string* learning) const {
  if (learning) learning->clear();
  size_t learnCaret = 0;
  Romanization romanization = RomanizationOf(spec_.keyboardLayout);
  size_t count = composer_->readingCount(), cursor = composer_->cursor();
  std::u16string text;
  std::vector<uint32_t> starts(count), ends(count);  // each syllable's place in the text
  std::vector<bool> spelled(count);
  // 雙拼 as its keys (Setting::kShuangpinKeys): run together, as typed, whatever the syllables' cut.
  PinyinComposer* keys = romanization >= Romanization::kMicrosoft && env_.settings->flag(Setting::kShuangpinKeys)
                             ? pinyinComposer() : nullptr;
  std::string open = composer_->shownReading().empty() ? "" : keys ? composer_->shownReading() : composer_->openSpelling();
  for (const Segment& segment : composer_->segments()) {
    std::vector<std::string> letters;
    if (!segment.chosen && segment.reading[0] != '_') {
      // As typed (r, not the ri it went in as), or as spelled when not typed so.
      std::istringstream syllables(segment.reading);
      size_t at = segment.start;
      for (std::string syllable; std::getline(syllables, syllable, '-'); at++) {
        std::string typed = keys ? keys->typedKeys(at) : composer_->typedLetters(at);
        letters.push_back(typed.empty() && !keys ? Reading::Spell(romanization, syllable) : typed);
      }
    }
    if (letters.size() == segment.length && !open.empty() && cursor > segment.start && cursor <= segment.start + segment.length) {
      letters[cursor - 1 - segment.start] = open;  // as typed, the syllable still being spelled
    }
    bool asLetters = letters.size() == segment.length &&
                     std::none_of(letters.begin(), letters.end(), [](const std::string& l) { return l.empty(); });
    if (asLetters) {
      if (learning) {
        *learning += ' ';
        if (cursor > segment.start) learnCaret = learning->size();
      }
      bool selected = choosing_ && activeStart_ == segment.start && static_cast<size_t>(selection_) < candidates_.size();
      if (selected && !keys) {
        const auto& word = candidates_[selection_];
        auto candSpell = pinyinComposer() ? pinyinComposer()->candidateSpelling(segment, word, choosesFromEnd(segment.start))
                                          : std::vector<std::string>{};
        if (!candSpell.empty()) {
          // Display the highlighted candidate's own syllable cut (e.g. `bang s` for 幫手 vs `ban g s` for 辦公室).
          if (segment.start > 0 && spelled[segment.start - 1]) text += u' ';
          uint32_t spanStart = static_cast<uint32_t>(text.size());
          for (size_t k = 0; k < candSpell.size(); k++) {
            if (k > 0) text += u' ';
            text += ToUtf16(candSpell[k]);
          }
          uint32_t spanEnd = static_cast<uint32_t>(text.size());
          for (size_t i = 0; i < segment.length; i++) {
            size_t at = segment.start + i;
            starts[at] = spanStart;
            ends[at] = spanEnd;
            spelled[at] = true;
          }
          continue;
        }
      }
      if (segment.length > 1 && !keys) {
        const auto& word = selected ? candidates_[selection_] : segment.text;
        if (Utf16Length(word) > segment.length) composer_->ownReading(segment.reading, word, &letters);
      }
      for (size_t i = 0; i < segment.length; i++) {
        size_t at = segment.start + i;
        if (at > 0 && spelled[at - 1] && !keys) text += u' ';
        starts[at] = static_cast<uint32_t>(text.size());
        text += ToUtf16(letters[i]);
        ends[at] = static_cast<uint32_t>(text.size());
        spelled[at] = true;
      }
    } else {
      // Inside a word: one character per syllable, except for odd words, which go as one.
      uint32_t start = static_cast<uint32_t>(text.size());
      std::u16string word = ToUtf16(segment.text);
      bool perSyllable = word.size() == segment.length;
      text += word;
      for (size_t i = 0; i < segment.length; i++) {
        starts[segment.start + i] = perSyllable ? start + static_cast<uint32_t>(i) : start;
        ends[segment.start + i] = perSyllable ? start + static_cast<uint32_t>(i) + 1 : static_cast<uint32_t>(text.size());
      }
      if (learning) {
        *learning += segment.macro ? " " : segment.text;
        if (cursor >= segment.start + segment.length || (segment.macro && cursor > segment.start)) {
          learnCaret = learning->size();
        } else if (cursor > segment.start) {
          size_t pos = 0;
          for (size_t i = segment.start; i < cursor && pos < segment.text.size(); ++i) {
            NextCodePoint(segment.text, pos);
          }
          learnCaret = learning->size() - segment.text.size() + pos;
        }
      }
    }
  }
  uint32_t caret = cursor > 0 ? ends[cursor - 1] : 0;
  std::string pendingKeys = composer_->pendingReading();
  if (std::u16string pending = ToUtf16(pendingKeys.empty() || keys ? pendingKeys : composer_->openSpelling()); !pending.empty()) {
    // Spaced from the letters either side, as a syllable of its own.
    bool before = !keys && cursor > 0 && spelled[cursor - 1], after = !keys && !before && cursor < count && spelled[cursor];
    std::u16string inserted = (before ? u" " : u"") + pending + (after ? u" " : u"");
    text.insert(caret, inserted);
    caret += static_cast<uint32_t>(inserted.size()) - (after ? 1 : 0);
    if (learning) learning->insert(learnCaret, 1, ' ');
  }
  composition.text = ToUtf8(text);
  composition.caret = caret;
  if (composition.activeLength == 0) return;
  // The syllables being chosen from, or those selected.
  size_t from = activeStart_, to = SIZE_MAX;
  if (choosing_) {
    for (const Segment& segment : composer_->segments()) {
      if (activeStart_ >= segment.start && activeStart_ < segment.start + segment.length) to = segment.start + segment.length;
    }
    to = japanese_ && activeEnd_ != SIZE_MAX ? activeEnd_ : std::min(to, activeEnd_);
  } else if (selectAnchor_) {
    from = std::min(*selectAnchor_, cursor);
    to = std::max(*selectAnchor_, cursor);
  }
  if (from < to && to <= count) {
    composition.activeStart = starts[from];
    composition.activeLength = ends[to - 1] - starts[from];
  }
}

// The syllable still open without a tone shows as its Zhuyin, so what is being typed
// stays visible (and Enter sends it so); its word shows once the syllable closes, and
// in the candidates. Not while choosing, where the text is what is chosen, unless the
// candidates are always open, nor where Enter sends its word (spec_.openWord).
Controller::MarkedText Controller::markText(std::optional<size_t> typing, PanelContent& proof,
                                              std::u16string* learning) const {
  MarkedText marked;
  if (learning) learning->clear();
  if (env_.candidatesAlwaysOpen && !japanese_ && !romanized() && !roman_.preferred) {
    std::string joined;
    auto appendPiece = [&](std::string_view piece) {
      if (piece.empty()) return;
      if (!joined.empty()) joined.push_back(' ');
      joined.append(piece);
    };
    for (const Segment& segment : composer_->segments()) {
      if (typing && segment.start == *typing) proof.activeSegment = static_cast<int>(proof.segments.size());
      proof.segments.push_back(segment.text);
      proof.doubtful.push_back(segment.doubtful);
      if (learning) *learning += segment.macro ? u" " : ToUtf16(segment.text);
      if (segment.reading == "_emoji_groups_alone") continue;
      if (segment.reading.empty() || segment.reading[0] == '_') {
        appendPiece(segment.text);
      } else {
        for (size_t pos = 0;;) {
          size_t dash = segment.reading.find('-', pos);
          std::string_view syl = dash == std::string::npos
                                     ? std::string_view(segment.reading).substr(pos)
                                     : std::string_view(segment.reading).substr(pos, dash - pos);
          if (!syl.empty() && syl.back() == Composer::kAnyTone) syl.remove_suffix(1);
          appendPiece(syl);
          if (dash == std::string::npos) break;
          pos = dash + 1;
        }
      }
    }
    marked.pending = ToUtf16(composer_->pendingReading());
    if (!marked.pending.empty()) {
      appendPiece(composer_->pendingReading());
      if (learning) *learning += marked.pending;
    }
    marked.text = ToUtf16(joined);
    marked.caret = static_cast<uint32_t>(marked.text.size());
    marked.openUnits = static_cast<uint32_t>(marked.text.size());
    return marked;
  }
  uint32_t learnCaret = 0;
  const size_t cursor = composer_->cursor();
  const bool showsWord = (choosing_ && !env_.candidatesAlwaysOpen) || (spec_.openWord && !japanese_);
  const std::u16string open = showsWord ? u"" : ToUtf16(composer_->shownReading());
  for (const Segment& segment : composer_->segments()) {
    // The groups a key of their own opened are no text: the composition shows what is picked from them.
    std::u16string text = segment.reading == "_emoji_groups_alone" ? u"" : ToUtf16(segment.text);
    std::string shownText = segment.text;
    // 日: the word the cursor was moved into shows as its kana, a character per reading, so the caret has a place in it.
    if (japanese_ && !choosing_ && open.empty() && cursor > segment.start && cursor < segment.start + segment.length &&
        text.size() != segment.length) {
      std::string kana = segment.reading;
      std::erase(kana, '-');
      if (std::u16string shown = ToUtf16(kana); shown.size() == segment.length) {
        text = std::move(shown);
        shownText = std::move(kana);
      }
    }
    uint32_t length = static_cast<uint32_t>(text.size());
    size_t at = cursor - 1 - segment.start;  // the open syllable's place in this segment
    bool spliced = !open.empty() && cursor > segment.start && at < segment.length && length == segment.length;
    if (cursor >= segment.start + segment.length) {
      marked.caret += length;
    } else if (cursor > segment.start) {
      // Inside a phrase: one character per syllable, except for odd phrases.
      marked.caret += length == segment.length ? static_cast<uint32_t>(cursor - segment.start) : length;
    }
    if (choosing_ && activeStart_ >= segment.start && activeStart_ < segment.start + segment.length) {
      proof.activeSegment = static_cast<int>(proof.segments.size());
      marked.hasActive = true;
      marked.activeStart = static_cast<uint32_t>(marked.text.size());
      marked.activeLength = length;
      // Only the part before the cursor, when that is what is chosen (one character per syllable).
      if (activeEnd_ < segment.start + segment.length && length == segment.length) {
        marked.activeLength = static_cast<uint32_t>(activeEnd_ - segment.start);
      }
    }
    if (japanese_ && choosing_ && activeEnd_ != SIZE_MAX && segment.start > activeStart_ && segment.start < activeEnd_) {
      marked.activeLength += length;
    }
    if (typing && segment.start == *typing) proof.activeSegment = static_cast<int>(proof.segments.size());
    proof.segments.push_back(std::move(shownText));
    proof.doubtful.push_back(segment.doubtful);
    if (spliced) {
      text.replace(at, 1, open);
      marked.openUnits = static_cast<uint32_t>(open.size());
      marked.openGrowth = marked.openUnits - 1;
      marked.caret += marked.openGrowth;  // the open syllable is always before the cursor
      if (marked.hasActive && marked.activeStart == marked.text.size()) marked.activeLength += marked.openGrowth;  // chosen, it is chosen as its Zhuyin
    }
    marked.text += text;
    if (learning) {
      const std::u16string part = segment.macro ? u" " : text;
      const uint32_t partLen = static_cast<uint32_t>(part.size());
      if (cursor >= segment.start + segment.length) {
        learnCaret += partLen;
      } else if (cursor > segment.start) {
        learnCaret += (!segment.macro && length == segment.length)
                          ? static_cast<uint32_t>(cursor - segment.start) + (spliced ? marked.openGrowth : 0)
                          : partLen;
      }
      *learning += part;
    }
  }
  marked.pending = ToUtf16(composer_->pendingReading());
  const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
  marked.text.insert(marked.caret, marked.pending);
  if (learning) learning->insert(learnCaret, marked.pending);
  if (marked.hasActive && marked.activeStart >= marked.caret) marked.activeStart += pendingUnits;
  marked.caret += pendingUnits;
  return marked;
}

std::string Controller::shownText(std::string* learning) const {
  if (composer_->isEmpty()) {
    if (learning) learning->clear();
    return {};
  }
  PanelContent proof;
  std::u16string learn;
  MarkedText marked = markText(std::nullopt, proof, learning ? &learn : nullptr);
  if (learning) *learning = ToUtf8(learn);
  return ToUtf8(marked.text);
}

std::optional<Controller::SyllableSelection> Controller::selectedSyllables() const {
  if (!selectAnchor_ || choosing_) return std::nullopt;
  size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
  if (from >= to) return std::nullopt;
  uint32_t start = 0, end = 0;
  for (const Segment& segment : composer_->segments()) {
    // Every character one to a syllable, so a syllable is a character.
    if (Utf16Length(segment.text) != segment.length) return std::nullopt;
    for (size_t i = 0; i < segment.length; i++) {
      if (segment.start + i < from) start++;
      if (segment.start + i < to) end++;
    }
  }
  return SyllableSelection{start, end - start, to - from >= 2 && composer_->wordIn(from, to).has_value()};
}

std::vector<std::string> Controller::passiveRow(const Segment& segment, std::vector<std::string>& all) const {
  std::vector<std::string> row, skipped;
  const int limit = columns();
  int used = 0;
  size_t i = 0;
  for (; i < all.size(); i++) {
    if (Metrics::IsSingleEmoji(all[i]) && all[i] != segment.text) {
      skipped.push_back(all[i]);
      continue;
    }
    int width = span(all[i], limit);
    if (used + width > limit) break;
    used += width;
    row.push_back(all[i]);
  }
  if (!skipped.empty()) {
    std::vector<std::string> ordered;
    ordered.reserve(all.size());
    ordered.insert(ordered.end(), row.begin(), row.end());
    ordered.insert(ordered.end(), skipped.begin(), skipped.end());
    ordered.insert(ordered.end(), all.begin() + static_cast<std::ptrdiff_t>(i), all.end());
    all = std::move(ordered);
  }
  return row;
}

Controller::TypingRow Controller::typingRow(size_t start) {
  TypingRow row;
  if (progressiveTouch() && start == 0) {
    pinnedRow_.reset();
    std::vector<std::string> all;
    if (!buildProgressiveCandidates(all, &readingIndex_)) return row;
    row.words.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(firstRowSize(all)));
    candidates_ = std::move(all);
    row.guess = 0;
    std::vector<int> rowStarts, columns;
    pack(candidates_, &rowStarts, &columns);
    if (rowStarts.size() > 1) row.page = "1/" + std::to_string(rowStarts.size());
    return row;
  }
  std::optional<Segment> segment = composer_->segmentFrom(start);
  // Punctuation keeps the proof row alone.
  if (!segment || (!roman_.literal && segment->reading[0] == '_' && !segment->reading.starts_with("_mixed_"))) {
    pinnedRow_.reset();
    return row;
  }
  const bool pinned = keepPinnedRow(*segment);
  if (pinned) {
    row.words = pinnedRow_->words;
    row.page = pinnedRow_->page;
  } else {
    pinnedRow_.reset();
    // The grid's first row, as choosing shows it, so a digit means the same word in both.
    int readingIndex;
    std::vector<std::string> all = choicesFor(*segment, &readingIndex);
    if (!env_.candidatesAlwaysOpen && roman_.offers.empty()) {
      row.words = passiveRow(*segment, all);
    } else {
      row.words.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(firstRowSize(all)));
      if (env_.candidatesAlwaysOpen) {
        candidates_ = std::move(all);
        row.guess = 0;
      }
    }
    std::vector<int> rowStarts, columns;
    pack(env_.candidatesAlwaysOpen ? candidates_ : all, &rowStarts, &columns);
    // Folded as when choosing: with more rows, the page label, drawn with a down chevron.
    if (rowStarts.size() > 1) row.page = "1/" + std::to_string(rowStarts.size());
  }
  if (!env_.candidatesAlwaysOpen) {
    auto at = std::find(row.words.begin(), row.words.end(), segment->text);
    if (roman_.preferred) row.guess = 0;
    else if (at != row.words.end()) row.guess = static_cast<int>(at - row.words.begin());
    else if (!row.words.empty() && segment->reading.starts_with("_mixed_")) row.guess = 0;
  }
  if (!env_.candidatesAlwaysOpen && !pinned && !row.words.empty() && roman_.offers.empty()) {
    pinnedRow_ = PinnedRow{segment->start, segment->length, columns(), segment->reading, row.words, row.page};
  }
  return row;
}

void Controller::fillTypingRow(PanelContent& panel, const TypingRow& row) const {
  if (row.words.empty()) return;
  panel.rows = {row.words};
  panel.columns = columns();
  panel.selectedRow = digitsPick() ? 0 : -1;  // a selected row is numbered
  panel.selection = row.guess;
  panel.pageLabel = row.page;
}

std::optional<PanelContent> Controller::conversionHint(const std::string& shown) {
  std::optional<std::pair<InputMode, std::string>> offer = compositionOffer();
  std::string alreadyShown = (capital_ ? std::string(1, capital_) : "") + shown;
  if (!offer || (offer->first == InputMode::kEnglish && offer->second == alreadyShown)) return std::nullopt;
  PanelContent hint;
  SayInProof(hint, offer->second);
  hint.keyHint = env_.tabKeycap + " 轉換";
  hint.replacedText = shown;
  return hint;
}

void Controller::describeChoice(PanelContent& content) {
  fillGrid(content);
  if (!corrections_.empty()) content.keyHint = "Enter 確認　Esc 返回";
  if (auto* zh = zhuyinComposer(); zh && symbolReading_.empty() && notice_.empty() && !excludeConfirm_) {
    if (auto span = activeSegment(); span && span->length &&
        zh->canCorrect(span->start + (choosesFromEnd(span->start) ? span->length - 1 : 0)))
      content.keyHint = "Shift+Enter 修正讀音";
  }
  content.labels = SelectionKeys(*env_.settings);
  if (static_cast<size_t>(selection_) < corrections_.size() &&
      PreviewCorrection(content, composer_->segments(), corrections_[selection_])) {
    content.keyHint = "局部預覽　" + notice_ + "　Enter 確認　Esc 返回";
  } else if (excludeConfirm_ || !notice_.empty()) {  // in the proof row, as the Tab hint is
    SayInProof(content, excludeConfirm_ ? "按 " + env_.deleteKeycap + " 排除「" + candidates_[selection_] + "」，之後不再出現" : notice_);
    content.excluding = excludeConfirm_;
  } else if (!symbolReading_.empty()) {  // what the list is, in the proof row, not the word the composition holds meanwhile
    SayInProof(content, symbolReading_.rfind("_emoji_groups", 0) == 0 ? "Emoji"
                        : symbolReading_.rfind("_emoji_list_", 0) == 0
                            ? env_.lm->emojiGroupName(std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_")))
                            : "符號");
  }
  if (japanese_ && !excludeConfirm_ && notice_.empty() && symbolReading_.empty() &&
      static_cast<size_t>(selection_) < candidates_.size()) {
    if (auto segment = activeSegment()) {
      auto note = japaneseComposer()->candidateNote(*segment, candidates_[selection_]);
      if (!note.empty()) {
        content.spelling = std::move(note);
        content.showsProof = true;
      }
    }
  }
}

void Controller::showSymbolKeyboard() {
  if (!symbolKeyboard_) return;
  PanelContent content;
  content.columns = columns();
  content.symbolKeyboard = std::make_shared<SymbolKeyboardView>(symbolKeyboard_->view());
  if (!composer_->isEmpty() && proofVisible()) {
    MarkedText marked = markText(std::nullopt, content);
    const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
    content.pendingReading = ToUtf8(marked.pending);
    content.caret = marked.caret - pendingUnits - marked.openGrowth;
    content.showsProof = true;
    if (romanized() && env_.settings->flag(Setting::kInputWindow)) {
      Composition composition{ToUtf8(marked.text), marked.caret, marked.activeStart,
                              marked.hasActive ? marked.activeLength : 0, 0};
      spell(composition);
      std::u16string letters = ToUtf16(composition.text);
      if (composition.caret < letters.size()) letters.insert(composition.caret, u"‸");
      content.spelling = ToUtf8(letters);
    }
  }
  client_.hideHint();
  showPanel(content);
}

void Controller::refresh() {
  rowSegment_.reset();
  if (composer_->isEmpty()) {
    roman_ = {};
    choosing_ = false;
    progressiveFullSpan_ = 0;
    progressivePrefixIndex_ = -1;
    progressivePrefixSpan_ = 0;
    client_.setComposition(Composition{});
    hidePanel();
    return;
  }

  PanelContent content;
  content.columns = columns();
  // The open syllable's word is a guess, so the proof row shows it marked in the sentence. With no syllable
  // open, the word just typed takes its place, so the panel stays up from one syllable to the
  // next instead of fading out at each tone.
  std::optional<size_t> typing;
  if (progressiveTouch() && !choosing_ && composer_->readingCount() > 0) {
    typing = 0;
  } else {
    typing = choosing_ ? std::nullopt : openSegment();
    if (!typing && !choosing_ && typed_ && !choosingPrefix() &&
        (!env_.candidatesAlwaysOpen || composer_->pendingReading().empty())) {
      typing = segmentBeforeCursor();
    }
  }
  MarkedText marked = markText(typing, content);
  const std::optional<SyllableSelection> selected = selectedSyllables();
  if (selected) {  // marked as a chosen word is
    marked.hasActive = true;
    marked.activeStart = selected->start;
    marked.activeLength = selected->length;
  }
  Composition composition{ToUtf8(marked.text), marked.caret, marked.activeStart, marked.hasActive ? marked.activeLength : 0, replacing_};
  if (romanized()) spell(composition);
  if (roman_.preferred) {
    composition = Composition{roman_.keys, Utf16Length(roman_.keys), 0, 0, replacing_};
    content.segments = {roman_.offers.front()};
    content.doubtful = {false};
  }
  composition.typed = composition.text;
  composition.typedCaret = composition.caret;
  std::u16string sentence;
  for (const std::string& segment : content.segments) sentence += ToUtf16(segment);
  // The proof row draws the reading still being typed at the cursor; an offered word has none.
  const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
  const uint32_t proofCaret = marked.caret - pendingUnits - marked.openGrowth;
  if (!roman_.preferred) sentence.insert(std::min<size_t>(proofCaret, sentence.size()), marked.pending);
  composition.sentence = ToUtf8(sentence);
  Composition shownInApp = composition;
  if (env_.settings->flag(Setting::kInputWindow)) {
    // As Rime's windows without inline preedit: a full-width space holds the place, so the app
    // has a caret to put the panel at, and the text shows only in the proof row.
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  } else if (!japanese_ && !romanized() && !roman_.preferred) {
    shownInApp.pendingZhuyin = marked.openUnits + pendingUnits;
  }
  if (!sameComposition_) client_.setComposition(shownInApp);
  replacing_ = 0;

  if (symbolKeyboard_) {
    showSymbolKeyboard();
    return;
  }

  TypingRow row;
  if (typing && !selected && !boBan() && (env_.candidatesAlwaysOpen || env_.settings->flag(Setting::kTypingCandidates))) {
    row = typingRow(*typing);
  } else if (!choosing_) {
    pinnedRow_.reset();
    if (env_.candidatesAlwaysOpen) candidates_.clear();
  }
  if (!choosing_ && env_.candidatesAlwaysOpen && row.words.empty()) candidates_.clear();
  rowSegment_ = row.words.empty() ? std::nullopt : typing;

  std::string toast = std::exchange(toast_, {});
  auto indicateToast = [&] {
    if (!toast.empty()) client_.showIndicator(toast);
  };
  std::optional<PanelContent> hint = selected ? std::nullopt : conversionHint(composition.text);
  // Beside the panel, which goes on as without it; otherwise in the panel's proof row.
  bool hintApart = hint && !row.words.empty() && env_.hintWindow;
  if (hint && !hintApart) {
    toastHintShown_ = false;
    client_.hideHint();
    fillTypingRow(*hint, row);
    showPanel(*hint);
    indicateToast();
    return;
  }
  // While typing, the row of guesses stands alone, as the grid does once chosen from; the
  // proof row joins it as the setting says (by default when something is doubtful), and always
  // while selecting syllables with Shift+Left/Right so apps that drop inline preedit highlights
  // (e.g. Ghostty) still show which characters are selected.
  bool showsProof = proofVisible() || selected;
  if (!choosing_ && !showsProof && row.words.empty() && notice_.empty()) {
    hidePanel();
    indicateToast();
    return;
  }
  content.pendingReading = ToUtf8(marked.pending);
  content.caret = proofCaret;
  if (roman_.preferred) {
    content.pendingReading.clear();
    content.caret = Utf16Length(roman_.offers.front());
    content.activeSegment = 0;
  }
  content.showsProof = showsProof;
  // 獨立輸入視窗 hides the composition, so its letters go over the proof row, as Rime's preedit line does.
  if (showsProof && romanized() && env_.settings->flag(Setting::kInputWindow)) {
    std::u16string letters = ToUtf16(composition.text);
    if (composition.caret < letters.size()) letters.insert(composition.caret, u"‸");
    content.spelling = ToUtf8(letters);
  }
  if (showsProof && !choosing_) {
    // 日's Shift+Tab completes the word first, and sends only when nothing completes it (handleKanaForm).
    content.keyHint = !hintApart && !roman_.tabOnly ? env_.tabKeycap + " 送出"
                                                    : env_.shiftTabKeycap + (japaneseComposer() ? " 補全／送出" : " 送出");
    if (roman_.tabOnly) content.keyHint += "　" + env_.tabKeycap + " " + roman_.keys;
  }
  if (choosing_) {
    describeChoice(content);
  } else {
    fillTypingRow(content, row);
    if (!notice_.empty()) {  // what was just done with the composition, in the proof row
      SayInProof(content, notice_);
      content.keyHint.clear();
    } else if (selected) {
      SplitProof(content, selected->start, selected->length);
      content.keyHint = selected->canAddWord ? "Enter 加入自訂詞" : "";
    }
  }
  if (hintApart) {
    toastHintShown_ = false;
    showPanel(content);
    client_.showHint(*hint);  // placed by the panel just shown
    indicateToast();
  } else if (!toast.empty() && env_.hintWindow) {
    PanelContent toastHint;
    SayInProof(toastHint, toast);
    toastHint.transient = true;
    showPanel(content);
    client_.showHint(toastHint);
    toastHintShown_ = true;
  } else {
    if (!toastHintShown_) client_.hideHint();
    showPanel(content);
    indicateToast();
  }
}

}  // namespace ProjectKey
