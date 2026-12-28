// Controller: the keys while typing, before the candidates are open: what each does to the composition, and
// the characters it takes.
#include "controller/Controller.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string_view>

#include "controller/Typing.h"
#include "engines/japanese/JapaneseComposer.h"
#include "engines/zhuyin/ZhuyinComposer.h"
#include "model/Punctuation.h"

namespace ProjectKey {

// Lexicon::IsLiteral accepts '-' only as a standalone atom (grid separator); split around '-' so
// hyphenated emails (a@b-c.com) stay intact in Pinyin literal mode.
static bool InsertRomanLiteral(IComposer& composer, const std::string& text) {
  composer.clear();
  size_t pos = 0;
  while (pos < text.size()) {
    if (text[pos] == '-') {
      if (!composer.insertLiteral("-")) {
        composer.clear();
        return false;
      }
      pos++;
      continue;
    }
    size_t dash = text.find('-', pos);
    size_t end = dash == std::string::npos ? text.size() : dash;
    if (!composer.insertLiteral(text.substr(pos, end - pos))) {
      composer.clear();
      return false;
    }
    pos = end;
  }
  return true;
}

bool Controller::handleComposing(const KeyEvent& event) {
  const bool empty = composer_->isEmpty();
  if (acceptRoman(event)) return true;
  bool extending = event.shift && (event.key == Key::kLeft || event.key == Key::kRight);
  if (!extending && event.key != Key::kReturn) selectAnchor_.reset();
  // Any key that is not typing ends the open romaji first, so it acts on kana.
  if (event.key != Key::kCharacter && event.key != Key::kBackspace && event.key != Key::kEscape) {
    flushKana();
  }
  switch (event.key) {
    case Key::kSpace: return composingSpace(empty);
    case Key::kDown: return !empty && composingDown();
    case Key::kTab:
      // The sentence as the proof row has it: guesses for syllables still shown as Zhuyin. Shift+Tab
      // when Tab offers English instead.
      if (empty) return false;
      commitSentence();
      return true;
    case Key::kReturn: return !empty && composingReturn();
    case Key::kBackspace: return !empty && composingBackspace();
    case Key::kEscape:
      if (empty) return false;
      if (!romanized() && composer_->hasPendingReading()) composer_->clearPendingReading();
      else composer_->clear();
      refresh();
      return true;
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd: return !empty && moveCursor(event, extending);
    case Key::kForwardDelete:
      if (empty) return false;
      if (composer_->pendingReading().empty() && composer_->deleteForward()) refresh();
      return true;
    case Key::kUp:
    case Key::kPageUp:
    case Key::kPageDown:
      return !empty;  // keep the app's caret still while composing
    default:
      return typeCharacter(event, empty);
  }
}

bool Controller::acceptRoman(const KeyEvent& event) {
  // Space stays in Chinese. Only an explicit Tab may switch languages.
  const bool plainTab = event.key == Key::kTab && !event.shift;
  const bool acceptPreferred = roman_.preferred &&
      (event.key == Key::kSpace || plainTab || (event.key == Key::kTab && roman_.literal) ||
       (event.key == Key::kReturn && env_.settings->get(Setting::kReturnAction) == 1));
  if (!selectAnchor_ && (acceptPreferred || (roman_.tabOnly && plainTab))) {
    bool english = plainTab && roman_.known &&
                   (spec_.mixedInput || env_.settings->flag(Setting::kZhuyinToEnglish)) && env_.settings->flag(Setting::kEnglishMode) &&
                   env_.settings->flag(Setting::kTabSwitchesMode) &&
                   roman_.offers.front().find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") == std::string::npos;
    sendRoman(roman_.offers.front());
    if (english) setMode(InputMode::kEnglish);
    return true;
  }
  return false;
}

bool Controller::composingSpace(bool empty) {
  // Space accepts the sentence. The first tone is 1, and Down opens the candidates. With numbered
  // words, it first goes through them one at a time.
  if (romanized() && !empty) {
    if (!pickHighlighted()) commitSentence();
    return true;
  }
  if (composer_->hasPendingReading()) {
    typed_ = true;
    if (progressiveTouch() && !candidates_.empty()) {
      const std::string open = typingReading();
      bool hasRealFirstTone = false;
      if (!open.empty() && env_.lm) {
        for (const auto& u : env_.lm->getUnigrams(open)) {
          if (u.value() != open) {
            hasRealFirstTone = true;
            break;
          }
        }
      }
      if (!hasRealFirstTone || composer_->completeWithFirstTone() == Composer::KeyResult::kInvalid) {
        chooseAndCommit(0);
        return true;
      }
      refresh();
      return true;
    }
    if (composer_->completeWithFirstTone() == Composer::KeyResult::kInvalid) client_.beep();
    else if (boBan()) startChoosingAt(0, /*render=*/false);
    refresh();
    return true;
  }
  // Symbols an English word took, which the first tone makes a syllable of out of order.
  if (zhuyinComposer() && zhuyinComposer()->completeWithFirstTone() == Composer::KeyResult::kHandled) {
    typed_ = true;
    refresh();
    return true;
  }
  if (!japanese_ && !romanized() && !boBan() && env_.settings->get(Setting::kSpaceAction) == 0 &&
      zhuyinComposer() && zhuyinComposer()->trailingPureEnglish() && zhuyinComposer()->insertEnglishSpace()) {
    typed_ = true;
    refresh();
    return true;
  }
  if (!composer_->hasPendingReading()) {
    composer_->clearPendingReading();
    if (composer_->isEmpty()) {
      if (!empty) refresh();
      return typeFullWidth(' ');
    }
  }
  if (empty) return typeFullWidth(' ');
  if (auto* kana = japaneseComposer()) {
    kana->beginConversion();
    if (!cursorMoved_ && kana->cursor() == kana->readingCount()) {
      auto initial = kana->initialConversion();
      openListAt(initial.start, true, "", initial.start + initial.length);
    } else {
      startChoosingAt(defaultSegment());
    }
    return true;
  }
  if (!empty && progressiveTouch() && !candidates_.empty()) {
    chooseAndCommit(0);
    return true;
  }
  switch (env_.settings->get(Setting::kSpaceAction)) {
    case 1:  // 輸入空白
      commit(env_.fullWidth ? FullWidth(' ') : std::string(" "));
      if (env_.fullWidth && !isComposing()) recentText_.clear();
      break;
    case 2:  // 送出整句
      commitText(composer_->text(), learningText(composer_->segments()));
      break;
    case 3:  // 無動作
      break;
    default:
      startChoosingAt(defaultSegment());
  }
  return true;
}

bool Controller::composingDown() {
  if (auto* zhuyin = zhuyinComposer()) {
    size_t start = segmentBeforeCursor().value_or(0);
    auto domain = zhuyin->domainOffer(start);
    bool numberedColumn = digitsPick() && rowSegment_ && env_.settings->flag(Setting::kVertical);
    if (!domain.empty() && !(numberedColumn && composer_->pendingReading().empty())) {
      // Preserve the highlighted word and its digit when the grid can
      // expand. A vertical list can only show the selected row.
      startChoosingAt(start, false);
      if (choosing_) {
        auto it = std::find(candidates_.begin(), candidates_.end(), domain);
        if (it != candidates_.end()) {
          int index = static_cast<int>(it - candidates_.begin());
          if (rowOf(index) != rowOf(selection_)) {
            if (!env_.settings->flag(Setting::kVertical) && rowOf(index) < kExpandedRows) expanded_ = true;
            else selection_ = index;
          }
          refresh();
          return true;
        }
        choosing_ = false;
      }
    }
  }
  if (!composer_->pendingReading().empty() || composer_->readingCount() == 0) return true;
  if (!composer_->hasPendingReading()) composer_->clearPendingReading();
  settleRefine();  // before the word to list is looked up: the rerank may start it elsewhere
  // A numbered column highlights its first word already, so Down moves on from it.
  if (digitsPick() && rowSegment_ && env_.settings->flag(Setting::kVertical)) startChoosingAtNext();
  else startChoosingAt(openSegment().value_or(defaultSegment()));
  return true;
}

bool Controller::composingReturn() {
  if (selectAnchor_) return addSelectedWord();
  if ((!boBan() && env_.settings->get(Setting::kReturnAction) == 1) ||
      (progressiveTouch() && !romanized())) {
    commitSentence();
    return true;
  }
  // A romanization's Return sends the letters as they were typed, as English; once a candidate was
  // picked or the composition edited otherwise, it sends what the composition shows.
  if (!roman_.keys.empty()) {
    sendRoman(roman_.keys);
    return true;
  }
  if (romanized()) {  // as shown: the words picked, the other syllables' letters, run together
    Composition shown;
    std::string learning;
    spell(shown, &learning);
    std::string text;
    std::copy_if(shown.text.begin(), shown.text.end(), std::back_inserter(text), [](char c) { return c != ' '; });
    commitText(text, std::move(learning));
    return true;
  }
  // The text as shown, a syllable still open without a tone as its Zhuyin: taken before showSymbols(), whose
  // walk without that syllable may change the words before it.
  std::string learning;
  std::string shown = shownText(&learning);
  composer_->showSymbols();
  if (!composer_->hasPendingReading()) {  // nothing was open, or the keys made an acronym, which goes instead
    settleRefine();
    shown = shownText(&learning);
  }
  commitText(shown, std::move(learning));
  return true;
}

bool Controller::composingBackspace() {
  if (undoChoice()) return true;
  if (!roman_.keys.empty()) {
    roman_.keys.pop_back();
    if (roman_.literal) {
      composer_->clear();
      roman_.literal = false;
      for (char c : roman_.keys) {
        if (composer_->typeReadingKey(c) == Composer::KeyResult::kInvalid) {
          InsertRomanLiteral(*composer_, roman_.keys);
          roman_.literal = true;
          break;
        }
      }
    } else composer_->backspace();
    updateRomanOffers();
  } else {
    composer_->backspace();
  }
  typed_ = !cursorMoved_;
  refresh();
  return true;
}

bool Controller::moveCursor(const KeyEvent& event, bool extending) {
  // An open 20 is a number, not a word to choose for.
  if (event.key == Key::kRight && zhuyinComposer() && composer_->hasPendingReading()) {
    zhuyinComposer()->finishNumber();
    if (!composer_->hasPendingReading()) {
      refresh();
      return true;
    }
  }
  // At the end, where the cursor has nowhere to go, Right opens the candidates and moves on to the
  // next one, as the highlighted guess in the row shown while typing is the one it moves on from.
  if (event.key == Key::kRight && !extending && composer_->pendingReading().empty() &&
      composer_->cursor() == composer_->readingCount()) {
    settleRefine();  // as for Down
    startChoosingAtNext();
    return true;
  }
  // The cursor moves between whole syllables, so finish typing one first.
  if (zhuyinComposer()) zhuyinComposer()->finishNumber();
  if (composer_->pendingReading().empty()) {
    size_t cursor = composer_->cursor();
    if (extending && !selectAnchor_) selectAnchor_ = cursor;
    switch (event.key) {
      case Key::kLeft: cursor = cursor > 0 ? cursor - 1 : 0; break;
      case Key::kRight: cursor++; break;
      case Key::kHome: cursor = 0; break;
      default: cursor = composer_->readingCount(); break;
    }
    roman_ = {};
    composer_->setCursor(cursor);
    cursorMoved_ = true;
    refresh();
  }
  return true;
}

void Controller::beginComposition() {
  std::string before = client_.textBeforeCaret();
  if (before.empty() && !client_.knowsTextBeforeCaret()) before = recentText_;
  // 中英間加空格 spaces the composition from what the app says is before it, as English typed in
  // English mode, which the app types itself (#74).
  if (recentText_.empty()) recentText_ = before;
  composer_->setTextBefore(before);
  if (capital_ && zhuyinComposer()) zhuyinComposer()->setLeadingCapital(capital_);
  if (capital_) {
    recentText_ = std::string(1, capital_);  // what the app typed right before the composition
    boundaryOnly_ = false;
  }
}

void Controller::typeReading(char key, char altKey, float altPenalty) {
  bool single = boBan();
  Composer::KeyResult result = !single && zhuyinComposer()
                                   ? zhuyinComposer()->typeReadingKeyWithAlt(key, altKey, altPenalty)
                                   : composer_->typeReadingKey(key, single);
  if (result == Composer::KeyResult::kInvalid) client_.beep();
  else if (single && !composer_->hasPendingReading()) startChoosingAt(0, /*render=*/false);
}

void Controller::typeRoman(char key) {
  roman_.keys += key;
  if (roman_.literal || composer_->typeReadingKey(key) == Composer::KeyResult::kInvalid) {
    if (!InsertRomanLiteral(*composer_, roman_.keys)) {
      roman_.keys.pop_back();
      InsertRomanLiteral(*composer_, roman_.keys);
    }
    roman_.literal = true;
  }
  updateRomanOffers();
}

bool Controller::typePunctuation(char& key, bool control, bool empty, bool hadEmptyComposition) {
  if (!composer_->hasPendingReading() &&
      (key == '`' || (key == '~' && env_.settings->flag(Setting::kEmojiList)))) {
    if (hasPendingRomanPunctuation() && composer_->cursor() == composer_->readingCount()) {
      commit();
      empty = true;
    }
    if (key == '`' && symbolKeyboardSupported_ && env_.settings->flag(Setting::kSymbolKeyboard)) {
      openSymbolKeyboard();
      return true;
    }
    if (openSymbolList(key == '`' ? "_punctuation_list" : "_emoji_groups")) return true;
  }
  const bool chinese = CurrentMode(env_) == InputMode::kChinese;
  // With Ctrl's punctuation in Zhuyin (where , . ; / are phonetic keys), Shift's marks are the keycaps', as
  // Microsoft 注音's, and as wide as 標點寬度 has them: one that is half-width types itself. Romanizations/Shuangpin
  // type these marks directly by keycap. With \ 鍵輸入反斜線, \ types itself.
  const bool keycapMark = chinese && !control && !romanized() && env_.settings->flag(Setting::kControlPunctuation) &&
                          std::string_view("<>\"?:!").find(key) != std::string_view::npos;
  const bool typesItself = keycapMark ? TypesHalfWidth(*env_.settings, std::string_view(&key, 1))
                                      : chinese && !control && key == '\\' && env_.settings->flag(Setting::kBackslashKey);
  // Apple's Zhuyin keyboard prints 、 on the \ key; McBopomofo's table has it on Ctrl+' whatever the layout, and
  // on ' in some.
  if (key == '\\' && !typesItself && (chinese || !composer_->isReadingKey('\''))) {
    key = '\'';
    control = chinese;
  }
  if (japaneseComposer()) key = japaneseComposer()->mapPunctuationKey(key);
  // What goes into the composition in place of the reading's marks: the half-width form of the first, where it has
  // one and 標點寬度 wants it, or the keycap's own mark, full-width, where the reading is of another (， for <).
  std::string reading = !typesItself ? composer_->punctuationReading(key, control) : std::string();
  std::string literal;
  if (!reading.empty() && chinese) {
    const std::string mark = env_.lm->getUnigrams(reading).front().value();
    if (keycapMark) {
      if (mark != FullWidth(key)) literal = FullWidth(key);
    } else if (std::string half = HalfWidthPunctuation(mark); !half.empty() && TypesHalfWidth(*env_.settings, half)) {
      literal = half;
    }
  }
  // In Zhuyin mixed input, keep email/identifier joiners (@, _, +) unlocked inside the active run
  // so local@domain.tld and snake_case parse as one unit while Chinese punctuation stays unchanged.
  if (chinese && !control && !typesItself && !boBan() && !env_.fullWidth && (!empty || capital_ != 0) &&
      ZhuyinComposer::isMixedPunctuation(key) && zhuyinComposer() && zhuyinComposer()->mixedActive()) {
    if (!reading.empty()) {
      if (empty) beginComposition();
      if (zhuyinComposer()->insertMixedPunctuation(key, literal)) {
        refresh();
        return true;
      }
    }
  }
  // Stateless quote pairing on " in romanized mode, by recentText_, which handleKey keeps to the app's quotes.
  if (reading == "_punctuation_HanyuPinyin_\"" && literal.empty()) {
    std::string before = recentText_;
    if (!empty) {
      for (const Segment& seg : composer_->segments()) {
        if (seg.start + seg.length <= composer_->cursor()) before += seg.text;
      }
    }
    if (Punctuation::LeavesQuoteOpen(before)) reading = "_punctuation_HanyuPinyin_\"_close";
  }
  // In romanized mode, multi-candidate punctuation (e.g. / -> 、 / ／ ÷, < -> 《 〈 「 『) typed at the end
  // commits any preceding clause first and waits alone so Down can pick an alternative, while continuing to
  // type commits it automatically. Mid-sentence edits keep the mark at the cursor, and single-candidate marks
  // commit immediately.
  const bool atEnd = empty || composer_->cursor() == composer_->readingCount();
  const bool keepRomanCandidates = romanized() && atEnd && !env_.candidatesAlwaysOpen && !reading.empty() &&
                                   literal.empty() && env_.lm->getUnigrams(reading).size() > 1;
  // A leading mark starts a composition without a reading key. Save the app's prefix (even if
  // empty) while it is visible. A mark following an in-key commit already has that commit's context.
  if (keepRomanCandidates && hadEmptyComposition && client_.knowsTextBeforeCaret()) {
    recentText_ = client_.textBeforeCaret();
    boundaryOnly_ = false;
  }
  if (!reading.empty() && romanized() && !empty && (keepRomanCandidates || (hasPendingRomanPunctuation() && atEnd))) {
    commit();
    empty = true;
  }
  if (!typesItself && !reading.empty() &&
      (literal.empty() ? composer_->insertSymbols(reading) : composer_->insertLiteral(literal))) {
    if (key == '.' && !control && spec_.mixedInput && zhuyinComposer() && composer_->text() == "。") {
      std::string before = client_.knowsTextBeforeCaret() ? client_.textBeforeCaret() : std::string();
      if (lastKey_ == NumberKey::kDigit || (!before.empty() && std::isdigit(static_cast<unsigned char>(before.back())))) {
        thisKey_ = NumberKey::kPoint;
      }
    }
    if (keepRomanCandidates) {
      refresh();
    } else {
      finishMark(empty && composer_->segments().size() == 1 &&
                 composer_->candidates(composer_->segments().front()).size() <= 1);
    }
    return true;
  }
  return false;
}

void Controller::finishMark(bool alone) {
  // A romanization's punctuation sends the sentence with it, as pinyin input methods do.
  // A standalone Chinese mark needs no selection if there is no alternative.
  if (romanized() || boBan() || (!japanese_ && (alone || env_.candidatesAlwaysOpen))) commit();
  else refresh();
}

bool Controller::typeIntoComposition(const KeyEvent& event, char& key, bool empty) {
  // 日 keeps a tone digit that ends Zhuyin syllables of the keys, for Tab to make them 中 (compositionOffer);
  // IBM's tone keys are letters and marks, which romaji has its own uses for.
  if (keepsTones() && !event.shift && !zhuyinEdited_ && key >= '0' && key <= '9' && mandarin().isToneKey(key) &&
      ZhuyinAtEnd(mandarin(), zhuyinKeys_, nullptr) == zhuyinKeys_) {
    flushKana();
    composer_->insertLiteral(env_.fullWidth ? FullWidth(key) : std::string(1, key));
    refresh();
    return true;
  }
  if (japaneseComposer() && japaneseComposer()->typeModeKey(event, key)) {
    refresh();
    return true;
  }
  flushKana();
  const bool hadEmptyComposition = empty;
  bool committedPendingPunct = false;
  bool letter = (key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z');
  if (hasPendingRomanPunctuation() && composer_->cursor() == composer_->readingCount() && !event.control &&
      (letter || composer_->isReadingKey(key))) {
    commit();
    empty = true;
    committedPendingPunct = true;
  }
  bool romanEmail = romanized() && spec_.mixedInput && !event.control && !env_.fullWidth && !roman_.keys.empty() &&
                    roman_.keys.find('@') != std::string::npos &&
                    ((key >= '0' && key <= '9') || key == '.' || key == '-');
  bool romanMixed = romanized() && spec_.mixedInput && !event.control && !env_.fullWidth && !roman_.keys.empty() &&
                    (key == '@' ||
                     ((roman_.literal || roman_.preferred) &&
                      (ZhuyinComposer::isMixedPunctuation(key) ||
                       ((key >= '0' && key <= '9') && (roman_.literal || !composer_->isReadingKey(key))))));
  bool run = romanized() && !event.control && (empty || !roman_.keys.empty()) &&
             (letter || romanEmail || romanMixed || (!roman_.literal && !empty && composer_->isReadingKey(key)));
  if (run || startsNumber(event, key) || (!japanese_ && !event.shift && !event.control && composer_->isReadingKey(key))) {
    if (empty) {
      beginComposition();
      if (committedPendingPunct && !recentText_.empty()) composer_->setTextBefore(recentText_);
    }
    if (run) typeRoman(key);
    else typeReading(key, event.altKey, event.altPenalty);
    commitOverflow();
    refresh();
    return true;
  }
  if (!japanese_ && !empty && event.shift && !event.control && !env_.fullWidth && !boBan() &&
      key >= 'A' && key <= 'Z' && zhuyinComposer() && zhuyinComposer()->typeMixedCapital(key)) {
    refresh();
    return true;
  }
  if (zhuyinComposer() && !event.shift && !event.control && zhuyinComposer()->continueNumber(key)) {
    refresh();
    return true;
  }
  if (roman_.preferred) {
    sendRoman(roman_.offers.front());
    empty = true;
  }
  roman_ = {};
  return typePunctuation(key, event.control, empty, hadEmptyComposition);
}

bool Controller::startsNumber(const KeyEvent& event, char key) const {
  return !event.numpad && !event.shift && !event.control && !env_.fullWidth && zhuyinComposer() && zhuyinComposer()->startsNumber(key);
}

bool Controller::typeItself(const KeyEvent& event, char key, bool empty) {
  if (!empty) {
    if (zhuyinComposer()) zhuyinComposer()->finishNumber(std::string(1, key));
    composer_->endOpenSyllable();  // a syllable typed last without a tone goes with it, as before punctuation
    if (env_.fullWidth) {
      if (key >= '0' && key <= '9') thisKey_ = NumberKey::kDigit;
      commit(FullWidth(key));
      if (!isComposing()) recentText_.clear();
      return true;
    }
    commit();
    if (startsNumber(event, key)) return handleComposing(event);
  }
  if (!env_.fullWidth && !japanese_ && env_.settings->flag(Setting::kCjkSpacing) &&
      CjkSpaced(std::string(1, key), recentText_).starts_with(' ')) {
    insertText(" ");
  }
  if (key >= '0' && key <= '9') thisKey_ = NumberKey::kDigit;
  if (empty) return typeFullWidth(key);
  recentText_.clear();
  if (typeFullWidth(key)) return true;
  if (env_.appTypesUnhandledKeys) return false;
  rememberTypedKey(event);
  insertText(event.characters);
  return true;
}

bool Controller::typeCharacter(const KeyEvent& event, bool empty) {
  char key = SingleCharacter(event);
  if (key < 0x20 || key > 0x7e) {
    if (hasPendingRomanPunctuation() && composer_->cursor() == composer_->readingCount() &&
        IsTypedCharacter(event.characters)) {
      commit();
      return false;
    }
    if (empty || !IsTypedCharacter(event.characters)) return !empty;
    // A character outside ASCII, as German's ü, goes into the composition as itself, for Backspace to take back.
    cursorMoved_ = false;
    typed_ = true;
    roman_ = {};
    composer_->insertLiteral(event.characters);
    refresh();
    return true;
  }
  cursorMoved_ = false;
  typed_ = true;
  const bool digit = key >= '0' && key <= '9';
  // The keypad's digits pick from the row shown while typing, as they say, and with a romanization the
  // digit row's too when set to; typing goes on.
  bool picks = event.numpad ? env_.settings->flag(Setting::kKeypadPicks) : !event.shift && digitsPick();
  if (picks && key >= '1' && key < '1' + columns() && rowSegment_ && !composer_->isEmpty()) {
    pickFromTypingRow(key - '1');
    return true;
  }
  // Where the point key is 「。」 (許氏, 倚天 26 鍵), the one between two digits is their number's point.
  if (digit && !event.control && lastKey_ == NumberKey::kPoint && composer_->text() == "。") {
    composer_->clear();
    composer_->insertLiteral(env_.fullWidth ? FullWidth('.') : ".");
  }
  // Any other key on the numeric keypad types itself rather than Zhuyin or punctuation; while composing Zhuyin
  // it does so in the composition, where the text before it can still be corrected (#130).
  if (event.numpad && !empty && zhuyinComposer() && !boBan() && !roman_.preferred &&
      std::string_view("0123456789.+-*/").find(key) != std::string_view::npos) {
    roman_ = {};
    zhuyinComposer()->finishNumber("#");  // the keypad's point goes on with a number, and ends no clause
    composer_->insertLiteral(env_.fullWidth ? FullWidth(key) : std::string(1, key));
    refresh();
    return true;
  }
  if (!event.numpad && typeIntoComposition(event, key, empty)) return true;
  return typeItself(event, key, empty);
}

}  // namespace ProjectKey
