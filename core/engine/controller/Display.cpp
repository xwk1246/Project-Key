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
  associated_ = false;
  rowSegment_.reset();
  pinnedRow_.reset();
  toast_.clear();
  toastHintShown_ = false;
  client_.hideHint();
  if (!panel_) return;
  panel_.reset();
  client_.hidePanel();
}

void Controller::spell(Composition& composition) const {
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
      bool selected = choosing_ && activeStart_ == segment.start && static_cast<size_t>(selection_) < candidates_.size();
      if (selected && !keys) {
        const auto& word = candidates_[selection_];
        auto candSpell = pinyinComposer() ? pinyinComposer()->candidateSpelling(segment, word, choosesFromEnd())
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

void Controller::refresh() {
  rowSegment_.reset();
  if (composer_->isEmpty()) {
    roman_ = {};
    choosing_ = false;
    client_.setComposition(Composition{});
    hidePanel();
    return;
  }

  PanelContent content;
  content.columns = columns();
  std::u16string marked;
  bool hasActive = false;
  uint32_t activeStart = 0, activeLength = 0;
  size_t cursor = composer_->cursor();
  uint32_t caret = 0;
  // The syllable still open without a tone shows as its Zhuyin, so what is being typed
  // stays visible (and Enter sends it so); its word shows once the syllable closes, and
  // in the candidates. Not while choosing, where the text is what is chosen, unless the
  // candidates are always open, nor where Enter sends its word (spec_.openWord).
  bool showsWord = (choosing_ && !env_.candidatesAlwaysOpen) || (spec_.openWord && !japanese_);
  std::u16string open = showsWord ? u"" : ToUtf16(composer_->shownReading());
  uint32_t openGrowth = 0, openUnits = 0;
  // That word is a guess, so the proof row shows it marked in the sentence. With no syllable
  // open, the word just typed takes its place, so the panel stays up from one syllable to the
  // next instead of fading out at each tone.
  std::optional<size_t> typing = choosing_ ? std::nullopt : openSegment();
  if (!typing && !choosing_ && typed_ && !choosingPrefix()) typing = segmentBeforeCursor();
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
      caret += length;
    } else if (cursor > segment.start) {
      // Inside a phrase: one character per syllable, except for odd phrases.
      caret += length == segment.length ? static_cast<uint32_t>(cursor - segment.start) : length;
    }
    if (choosing_ && activeStart_ >= segment.start && activeStart_ < segment.start + segment.length) {
      content.activeSegment = static_cast<int>(content.segments.size());
      hasActive = true;
      activeStart = static_cast<uint32_t>(marked.size());
      activeLength = length;
      // Only the part before the cursor, when that is what is chosen (one character per syllable).
      if (activeEnd_ < segment.start + segment.length && length == segment.length) {
        activeLength = static_cast<uint32_t>(activeEnd_ - segment.start);
      }
    }
    if (japanese_ && choosing_ && activeEnd_ != SIZE_MAX && segment.start > activeStart_ && segment.start < activeEnd_) {
      activeLength += length;
    }
    if (typing && segment.start == *typing) content.activeSegment = static_cast<int>(content.segments.size());
    content.segments.push_back(std::move(shownText));
    content.doubtful.push_back(segment.doubtful);
    if (spliced) {
      text.replace(at, 1, open);
      openUnits = static_cast<uint32_t>(open.size());
      openGrowth = openUnits - 1;
      caret += openGrowth;  // the open syllable is always before the cursor
      if (hasActive && activeStart == marked.size()) activeLength += openGrowth;  // chosen, it is chosen as its Zhuyin
    }
    marked += text;
  }
  std::u16string reading = ToUtf16(composer_->pendingReading());
  marked.insert(caret, reading);
  caret += static_cast<uint32_t>(reading.size());
  if (hasActive && activeStart >= caret - reading.size()) activeStart += static_cast<uint32_t>(reading.size());
  std::string markedText = ToUtf8(marked);
  shown_ = markedText;
  bool selecting = false;
  uint32_t selStart = 0, selLength = 0;
  bool canAddWord = false;
  if (selectAnchor_ && !choosing_) {  // the selected syllables, as a chosen word is marked
    size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
    uint32_t start = 0, end = 0;
    bool whole = true;  // every character one to a syllable, so a syllable is a character
    for (const Segment& segment : composer_->segments()) {
      uint32_t units = Utf16Length(segment.text);
      if (units != segment.length) whole = false;
      for (size_t i = 0; i < segment.length && units == segment.length; i++) {
        if (segment.start + i < from) start++;
        if (segment.start + i < to) end++;
      }
    }
    if (whole && from < to) {
      hasActive = true;
      activeStart = start;
      activeLength = end - start;
      selecting = true;
      selStart = start;
      selLength = end - start;
      canAddWord = to - from >= 2 && composer_->wordIn(from, to).has_value();
    }
  }
  Composition composition{markedText, caret, activeStart, hasActive ? activeLength : 0, replacing_};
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
  if (!roman_.preferred) sentence.insert(std::min<size_t>(caret - reading.size() - openGrowth, sentence.size()), reading);
  composition.sentence = ToUtf8(sentence);
  Composition shownInApp = composition;
  if (env_.settings->flag(Setting::kInputWindow)) {
    // As Rime's windows without inline preedit: a full-width space holds the place, so the app
    // has a caret to put the panel at, and the text shows only in the proof row.
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  } else if (!japanese_ && !romanized() && !roman_.preferred) {
    shownInApp.pendingZhuyin = openUnits + static_cast<uint32_t>(reading.size());
  }
  if (!sameComposition_) client_.setComposition(shownInApp);
  replacing_ = 0;

  // The words there in a row without digits (selectedRow -1): those keys still type
  // Zhuyin. selection marks the guess, which the renderers draw brighter than the rest.
  std::vector<std::string> guesses;
  int guessAt = -1;
  std::string guessPage;
  if (typing && !selecting && !boBan() && (env_.candidatesAlwaysOpen || env_.settings->flag(Setting::kTypingCandidates))) {
    std::optional<Segment> segment = composer_->segmentFrom(*typing);
    if (segment && (roman_.literal || segment->reading[0] != '_' || segment->reading.starts_with("_mixed_"))) {  // punctuation keeps the proof row alone
      bool keepPinned = keepPinnedRow(*segment);
      if (keepPinned) {
        guesses = pinnedRow_->words;
        guessPage = pinnedRow_->page;
      } else {
        pinnedRow_.reset();
        // The grid's first row, as choosing shows it, so a digit means the same word in both.
        int readingIndex;
        std::vector<std::string> all = choicesFor(*segment, &readingIndex);
        if (!env_.candidatesAlwaysOpen && roman_.offers.empty()) {
          // Keep emojis out of the passive typing row so typing never decodes emoji bitmaps;
          // they remain in `all` right after the first row when the user opens candidates.
          int limit = columns();
          int used = 0;
          std::vector<std::string> skipped;
          size_t i = 0;
          for (; i < all.size(); i++) {
            if (Metrics::IsSingleEmoji(all[i]) && all[i] != segment->text) {
              skipped.push_back(all[i]);
              continue;
            }
            int width = span(all[i], limit);
            if (used + width > limit) break;
            used += width;
            guesses.push_back(all[i]);
          }
          if (!skipped.empty()) {
            std::vector<std::string> ordered;
            ordered.reserve(all.size());
            ordered.insert(ordered.end(), guesses.begin(), guesses.end());
            ordered.insert(ordered.end(), skipped.begin(), skipped.end());
            ordered.insert(ordered.end(), all.begin() + static_cast<std::ptrdiff_t>(i), all.end());
            all = std::move(ordered);
          }
        } else {
          guesses.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(firstRowSize(all)));
        }
        std::vector<int> rowStarts, columns;
        pack(all, &rowStarts, &columns);
        // Folded as when choosing: with more rows, the page label, drawn with a down chevron.
        if (rowStarts.size() > 1) guessPage = "1/" + std::to_string(rowStarts.size());
      }
      auto at = std::find(guesses.begin(), guesses.end(), segment->text);
      if (roman_.preferred) guessAt = 0;
      else if (at != guesses.end()) guessAt = static_cast<int>(at - guesses.begin());
      else if (!guesses.empty() && segment->reading.starts_with("_mixed_")) guessAt = 0;
      if (!env_.candidatesAlwaysOpen && !keepPinned && !guesses.empty() && roman_.offers.empty()) {
        pinnedRow_ = PinnedRow{segment->start, segment->length, columns(), segment->reading, guesses, guessPage};
      }
    } else {
      pinnedRow_.reset();
    }
  } else if (!choosing_) {
    pinnedRow_.reset();
  }
  rowSegment_ = guesses.empty() ? std::nullopt : typing;
  auto showRow = [&](PanelContent& panel) {
    if (guesses.empty()) return;
    panel.rows = {guesses};
    panel.columns = columns();
    panel.selectedRow = digitsPick() ? 0 : -1;  // a selected row is numbered
    panel.selection = guessAt;
    panel.pageLabel = guessPage;
  };

  std::string toast = std::exchange(toast_, {});
  std::optional<PanelContent> hint;  // what Tab would turn the keys into; ja is English and ㄨㄇ alike
  std::string alreadyShown = (capital_ ? std::string(1, capital_) : "") + composition.text;
  if (std::optional<std::pair<InputMode, std::string>> offer = selecting ? std::nullopt : compositionOffer();
      offer && (offer->first != InputMode::kEnglish || offer->second != alreadyShown)) {
    hint.emplace();
    hint->segments = {offer->second};
    hint->doubtful = {false};
    hint->caret = Utf16Length(offer->second);
    hint->showsProof = true;
    hint->keyHint = env_.tabKeycap;
    hint->replacedText = composition.text;
  }
  // Beside the panel, which goes on as without it; otherwise in the panel's proof row.
  bool hintApart = hint && !guesses.empty() && env_.hintWindow;
  if (hint && !hintApart) {
    toastHintShown_ = false;
    client_.hideHint();
    showRow(*hint);
    showPanel(*hint);
    if (!toast.empty()) client_.showIndicator(toast);
    return;
  }
  // While typing, the row of guesses stands alone, as the grid does once chosen from; the
  // proof row joins it as the setting says (by default when something is doubtful), and always
  // while selecting syllables with Shift+Left/Right so apps that drop inline preedit highlights
  // (e.g. Ghostty) still show which characters are selected.
  bool showsProof = proofVisible() || selecting;
  if (!choosing_ && !showsProof && guesses.empty() && notice_.empty()) {
    hidePanel();
    if (!toast.empty()) client_.showIndicator(toast);
    return;
  }
  content.pendingReading = ToUtf8(reading);
  content.caret = caret - static_cast<uint32_t>(reading.size()) - openGrowth;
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
  if (showsProof && !choosing_) content.keyHint = hintApart ? env_.shiftTabKeycap : env_.tabKeycap;  // Tab sends it
  if (choosing_) {
    fillGrid(content);
    content.labels = SelectionKeys(*env_.settings);
    if (excludeConfirm_ || !notice_.empty()) {  // in the proof row, as the Tab hint is
      std::string text = excludeConfirm_ ? "按 " + env_.deleteKeycap + " 排除「" + candidates_[selection_] + "」，之後不再出現" : notice_;
      content.segments = {text};
      content.doubtful = {false};
      content.activeSegment = -1;
      content.caret = Utf16Length(text);
      content.showsProof = true;
      content.excluding = excludeConfirm_;
    } else if (!symbolReading_.empty()) {  // what the list is, in the proof row, not the word the composition holds meanwhile
      std::string title = symbolReading_.rfind("_emoji_groups", 0) == 0 ? "Emoji"
                          : symbolReading_.rfind("_emoji_list_", 0) == 0
                              ? env_.lm->emojiGroupName(std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_")))
                              : "符號";
      content.segments = {title};
      content.doubtful = {false};
      content.activeSegment = -1;
      content.caret = Utf16Length(title);
      content.showsProof = true;
    }
  } else {
    showRow(content);
    if (!notice_.empty()) {  // what was just done with the composition, in the proof row
      content.segments = {notice_};
      content.doubtful = {false};
      content.activeSegment = -1;
      content.caret = Utf16Length(notice_);
      content.showsProof = true;
      content.keyHint.clear();
    } else if (selecting) {
      // Split the proof sentence around [selStart, selStart + selLength) so every platform's
      // proof row highlights the exact Shift+Left/Right selection.
      std::string full;
      for (const std::string& seg : content.segments) full += seg;
      size_t bStart = Utf8Bytes(full, selStart);
      size_t bEnd = Utf8Bytes(full, selStart + selLength);
      content.segments.clear();
      content.doubtful.clear();
      if (bStart > 0) {
        content.segments.push_back(full.substr(0, bStart));
        content.doubtful.push_back(false);
      }
      content.activeSegment = static_cast<int>(content.segments.size());
      content.segments.push_back(full.substr(bStart, bEnd - bStart));
      content.doubtful.push_back(false);
      if (bEnd < full.size()) {
        content.segments.push_back(full.substr(bEnd));
        content.doubtful.push_back(false);
      }
      content.keyHint = canAddWord ? "Enter" : "";
    }
  }
  if (japanese_ && choosing_ && !excludeConfirm_ && notice_.empty() && symbolReading_.empty() &&
      static_cast<size_t>(selection_) < candidates_.size()) {
    if (auto segment = activeSegment()) {
      auto note = japaneseComposer()->candidateNote(*segment, candidates_[selection_]);
      if (!note.empty()) {
        content.spelling = std::move(note);
        content.showsProof = true;
      }
    }
  }
  if (hintApart) {
    toastHintShown_ = false;
    showPanel(content);
    client_.showHint(*hint);  // placed by the panel just shown
    if (!toast.empty()) client_.showIndicator(toast);
  } else if (!toast.empty() && env_.hintWindow) {
    PanelContent toastHint;
    toastHint.segments = {toast};
    toastHint.doubtful = {false};
    toastHint.caret = Utf16Length(toast);
    toastHint.showsProof = true;
    toastHint.transient = true;
    showPanel(content);
    client_.showHint(toastHint);
    toastHintShown_ = true;
  } else {
    if (!toastHintShown_) client_.hideHint();
    showPanel(content);
    if (!toast.empty()) client_.showIndicator(toast);
  }
}

}  // namespace ProjectKey
