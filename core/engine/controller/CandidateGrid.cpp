// Controller: the candidate window: candidates packed into grid rows, choosing and picking from them, the
// words added to or excluded from the user's own, and the row of associated phrases.
#include "controller/Controller.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

#include "common/PhraseFile.h"
#include "engines/japanese/JapaneseComposer.h"
#include "controller/LearningStore.h"
#include "controller/Typing.h"

namespace ProjectKey {

namespace {
// After a write of ours the files are read again even if their times did not move, as a clock
// that ticks coarsely (Windows') leaves them the same for a write that follows at once.
void ReloadAfterEdit(Environment& env) {
  env.userPhrasesStamp.reset();
  env.excludedPhrasesStamp.reset();
  env.japanesePhrasesStamp.reset();
  env.japaneseExcludedStamp.reset();
  ReloadUserPhrases(env);
}
}  // namespace
int Controller::rowOf(int index) const {
  return static_cast<int>(std::upper_bound(rowStarts_.begin(), rowStarts_.end(), index) - rowStarts_.begin()) - 1;
}

int Controller::rowEnd(int row) const {
  return row + 1 < static_cast<int>(rowStarts_.size()) ? rowStarts_[row + 1] : static_cast<int>(candidates_.size());
}

// The candidate of `row` under `column`, or the row's last one when it ends earlier.

int Controller::indexInRow(int row, int column) const {
  int index = rowStarts_[row];
  while (index + 1 < rowEnd(row) && columns_[index + 1] <= column) index++;
  return index;
}

bool Controller::addSelectedWord() {
  size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
  selectAnchor_.reset();
  std::optional<std::pair<std::string, std::string>> word = composer_->wordIn(from, to);
  std::string text = word ? ReadWholeFile(phrasesPath()) : "";
  std::string line = word ? word->first + ' ' + word->second + '\n' : "";
  bool already = HasLine(text, line);
  // At least two syllables: one is a word of the dictionary already.
  if (!word || to - from < 2 || env_.userPhrasesPath.empty() || already || !AppendLine(phrasesPath(), line)) {
    client_.beep();
    refresh();
    return true;
  }
  ReloadAfterEdit(env_);
  composer_->reloadWords();
  switch (env_.settings->get(Setting::kAddWordCursor)) {
    case 0:  // 移到選取尾端
      composer_->setCursor(to);
      cursorMoved_ = to < composer_->readingCount();
      break;
    case 1:  // 移到句尾
      composer_->setCursor(composer_->readingCount());
      cursorMoved_ = false;
      break;
    default:  // 2: 停在原地
      break;
  }
  toast_ = "已加入自訂詞「" + word->first + "」";
  refresh();
  return true;
}

bool Controller::handleJapaneseConversion(const KeyEvent& event) {
  auto* kana = japaneseComposer();
  if (!kana || !symbolReading_.empty() || event.control) return false;
  if (event.key == Key::kEscape && !expanded_ && kana->cancelConversion()) {
    choosing_ = false;
    refresh();
    return true;
  }
  // ↑ is the grid's, as in 中 (handleChoosing): a row up, from the first folding an opened grid, then
  // leaving the list. ↓ opens the grid on the next candidate, then goes by rows too.
  if (event.key == Key::kSpace || (!expanded_ && event.key == Key::kDown)) {
    int count = static_cast<int>(candidates_.size());
    bool previous = event.key == Key::kSpace && event.shift;
    selection_ = (selection_ + (previous ? count - 1 : 1)) % count;
    if (event.key == Key::kDown) expanded_ = true;
    refresh();
    return true;
  }
  if (event.key != Key::kLeft && event.key != Key::kRight) return false;
  bool right = event.key == Key::kRight;
  auto current = activeSegment();
  if (!current) return true;
  if (event.shift) {
    size_t end = current->start + current->length;
    while (right ? end < kana->readingCount() : end > current->start + 1) {
      if (right) ++end;
      else --end;
      if (kana->conversionSpan(current->start, end)) {
        openListAt(current->start, true, "", end);
        break;
      }
    }
  } else {
    std::optional<size_t> next;
    for (const auto& segment : kana->segments()) {
      if (right && segment.start > current->start) {
        next = segment.start;
        break;
      }
      if (!right && segment.start < current->start) next = segment.start;
    }
    if (next) {
      startChoosingAt(*next);
    } else if (!right) {  // nothing before: the list goes, and the cursor back into the text
      choosing_ = expanded_ = false;
      size_t at = std::min(composer_->cursor(), current->start + current->length);
      composer_->setCursor(at ? at - 1 : 0);
      cursorMoved_ = true;
      refresh();
    }
  }
  return true;
}

bool Controller::handleChoosing(const KeyEvent& event) {
  // Delete, or Shift+Backspace where there is no Delete key (a laptop's takes fn).
  bool excludes = event.key == Key::kForwardDelete || (event.key == Key::kBackspace && event.shift);
  bool confirming = excludeConfirm_ && excludes;
  if (!confirming) excludeConfirm_ = false;  // any other key takes the question back
  std::string undoable = event.key == Key::kBackspace && !event.shift ? undoLine_ : "";
  std::string undoPath = undoPath_;
  notice_.clear();
  undoLine_.clear();
  if (!undoable.empty()) {
    undoLastLine(undoPath, undoable);
    return true;
  }
  if (japanese_ && handleJapaneseConversion(event)) return true;
  int count = static_cast<int>(candidates_.size());
  int row = rowOf(selection_), rows = static_cast<int>(rowStarts_.size());
  int column = columns_[selection_];
  Key key = event.key;
  if (env_.settings->flag(Setting::kVertical)) {  // a column: ↑↓ go along it, ←→ turn its pages
    if (key == Key::kDown) key = Key::kRight;
    else if (key == Key::kUp && selection_ > 0) key = Key::kLeft;  // from the first, Up returns to the sentence
    else if (key == Key::kLeft) key = Key::kPageUp;
    else if (key == Key::kRight) key = Key::kPageDown;
  }
  switch (key) {
    case Key::kLeft:
      selection_ = std::max(0, selection_ - 1);
      break;
    case Key::kRight:
      selection_ = std::min(count - 1, selection_ + 1);
      break;
    case Key::kDown:
      // Down opens the grid and moves down in the same column.
      if (row + 1 < rows) {
        expanded_ = true;
        selection_ = indexInRow(row + 1, column);
      }
      break;
    case Key::kUp:
      if (expanded_ && row > 0) {
        selection_ = indexInRow(row - 1, column);
      } else if (expanded_) {
        expanded_ = false;  // Up from the grid's first row folds it back
      } else if (row > 0) {
        selection_ = rowStarts_[row - 1];
      } else {
        if (boBan() && symbolReading_.empty()) return true;
        dropSymbolList();
        choosing_ = false;  // past the first row, Up returns to the sentence
      }
      break;
    case Key::kSpace:
      if (romanized()) {  // picks, as Return does: a romanization's Space commits
        pick(selection_);
        return true;
      }
      [[fallthrough]];
    case Key::kPageDown:
      if (expanded_) {
        selection_ = indexInRow(std::min(rows - 1, row + kExpandedRows), column);
      } else {
        selection_ = rowStarts_[(row + 1) % rows];
      }
      break;
    case Key::kPageUp:
      if (expanded_) {
        selection_ = indexInRow(std::max(0, row - kExpandedRows), column);
      } else {
        selection_ = rowStarts_[std::max(row - 1, 0)];  // wrapping back lands on the rarest row
      }
      break;
    case Key::kReturn:
      pick(selection_);
      return true;
    case Key::kTab: {
      if (romanized() || !symbolReading_.empty()) return true;  // a list has no doubtful words to go on to
      std::optional<size_t> next = doubtfulAfter(activeStart_, event.shift);
      if (next) startChoosingAt(*next);
      return true;
    }
    case Key::kEscape:
      if (boBan() && !expanded_ && symbolReading_.empty()) {
        composer_->clear();
        choosing_ = false;
        break;
      }
      if (expanded_ && symbolReading_.empty()) {
        expanded_ = false;
      } else if (symbolReading_.rfind("_emoji_list_", 0) == 0) {  // back to the groups, on the one it was
        int group = std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_"));
        composer_->backspace();
        if (openSymbolList(emojiGroups_) && choosing_ && group < static_cast<int>(env_.lm->emojiGroupCount())) {
          selection_ = static_cast<int>(candidates_.size() - env_.lm->emojiGroupCount()) + group;  // after ～
          refresh();
        }
        return true;
      } else {
        choosing_ = false;
        if (!symbolReading_.empty()) composer_->backspace();
      }
      break;
    case Key::kBackspace:
      if (event.alt) {
        forgetSelectedLearned();
        return true;
      }
      if (event.shift) {
        excludeSelected();
        return true;
      }
      if (symbolReading_.empty() && undoChoice()) return true;
      choosing_ = false;
      if (boBan() || !symbolReading_.empty()) composer_->backspace();
      break;
    case Key::kForwardDelete:
      excludeSelected();
      return true;
    default: {
      char c = SingleCharacter(event);
      if (!event.numpad && c == '+' && symbolReading_.empty()) {
        promoteSelected();
        return true;
      }
      if (int column = selectionKey(event); column >= 0) {
        int index = rowStarts_[row] + column;  // the selection's row carries the labels
        if (index < rowEnd(row)) pick(index);
        return true;
      }
      if (!symbolReading_.empty()) {  // the list of the key, or none: it is taken out and the key goes on
        bool symbols = symbolReading_.rfind("_punctuation_list", 0) == 0;
        composer_->backspace();
        symbolReading_.clear();
        if (!event.numpad && symbols && c && openSymbolList("_punctuation_list_" + std::string(1, c))) return true;
      } else if (boBan()) {
        if (event.numpad && c) {
          pick(selection_);
          return handleComposing(event);
        }
        client_.beep();
        return true;
      }
      // Any other typing leaves the choice as it is and keeps composing.
      choosing_ = false;
      return handleComposing(event);
    }
  }
  refresh();
  return true;
}

// MARK: Choosing

// Before the cursor (macOS): the word ending at or holding the syllable before the cursor, the
// first word at the start. After it (Windows): the segment (or the rest of the phrase) right
// after the cursor, or, with the cursor at the end, the first doubtful segment so Space goes
// straight to the likely mistake; moved to the end by the user, the last character.

size_t Controller::defaultSegment() const {
  size_t cursor = composer_->cursor();
  if (env_.settings->get(Setting::kCandidatePosition) == 1) {
    for (const Segment& segment : composer_->segments()) {
      if (cursor <= segment.start + segment.length) return segment.start;
    }
    return composer_->segments().back().start;
  }
  if (cursor < composer_->readingCount()) {
    for (const Segment& segment : composer_->segments()) {
      if (cursor < segment.start + segment.length) return std::max(cursor, segment.start);
    }
  }
  if (cursorMoved_) return japanese_ ? composer_->segments().back().start : composer_->readingCount() - 1;
  for (const Segment& segment : composer_->segments()) {
    if (!romanized() && roman_.offers.empty() && segment.doubtful) return segment.start;
  }
  return composer_->segments().back().start;
}

bool Controller::choosingPrefix() const {
  return romanized() && !cursorMoved_ && composer_->cursor() == composer_->readingCount();
}

std::optional<size_t> Controller::openSegment() const {
  if (roman_.literal) return 0;
  if (choosingPrefix()) {
    for (const auto& segment : composer_->segments()) {
      if (!segment.chosen && !segment.reading.starts_with('_')) return segment.start;
    }
    return std::nullopt;
  }
  if (composer_->shownReading().empty()) return std::nullopt;
  return segmentBeforeCursor();
}

std::optional<size_t> Controller::segmentBeforeCursor() const {
  if (composer_->cursor() == 0) return std::nullopt;
  size_t before = composer_->cursor() - 1;
  for (const Segment& segment : composer_->segments()) {
    if (before >= segment.start && before < segment.start + segment.length) return segment.start;
  }
  return std::nullopt;
}

int Controller::columns() const {
  return kGridColumns + std::clamp(env_.settings->get(Setting::kGridColumns), 0, kMaxGridColumns - kGridColumns);
}

int Controller::selectionKey(const KeyEvent& event) const {
  char c = SingleCharacter(event);
  if (event.capsLock && !event.shift) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  size_t at = c ? SelectionKeys(*env_.settings).find(c) : std::string::npos;
  return at < static_cast<size_t>(columns()) ? static_cast<int>(at) : -1;
}

int Controller::span(const std::string& candidate, int limit) const {
  if (env_.settings->flag(Setting::kVertical)) return 1;  // a line each: a page holds columns() of them, whatever their width
  return std::clamp(env_.columnsSpannedBy ? env_.columnsSpannedBy(candidate) : 1, 1, limit);
}

size_t Controller::firstRowSize(const std::vector<std::string>& words) const {
  size_t count = 0;
  int limit = columns();
  for (int used = 0; count < words.size(); count++) {
    used += span(words[count], limit);
    if (used > limit) break;
  }
  return count;
}

// The next doubtful segment in reading order, wrapping around, excluding `start`.

std::optional<size_t> Controller::doubtfulAfter(size_t start, bool backwards) const {
  if (romanized()) return std::nullopt;
  std::vector<size_t> doubtful;
  for (const Segment& segment : composer_->segments()) {
    if (segment.doubtful && segment.start != start) doubtful.push_back(segment.start);
  }
  if (doubtful.empty()) return std::nullopt;
  if (backwards) {
    for (auto it = doubtful.rbegin(); it != doubtful.rend(); ++it) {
      if (*it < start) return *it;
    }
    return doubtful.back();
  }
  for (size_t candidate : doubtful) {
    if (candidate > start) return candidate;
  }
  return doubtful.front();
}

bool Controller::choosesFromEnd() const {
  return !choosingPrefix() && env_.settings->get(Setting::kCandidatePosition) == 1;
}

bool Controller::keepPinnedRow(const Segment& segment) const {
  if (!roman_.keys.empty() || !roman_.offers.empty()) return false;
  if (env_.candidatesAlwaysOpen || !pinnedRow_ || pinnedRow_->start != segment.start ||
      pinnedRow_->length != segment.length || pinnedRow_->columns != columns() || pinnedRow_->reading != segment.reading) {
    return false;
  }
  // A manual pick moves the highlight. A new prediction must instead lead the row.
  const auto& words = pinnedRow_->words;
  if (!segment.chosen) return !words.empty() && words.front() == segment.text;
  return std::find(words.begin(), words.end(), segment.text) != words.end();
}

std::vector<std::string> Controller::choicesFor(const Segment& segment, int* readingIndex) const {
  std::vector<std::string> candidates = composer_->candidates(segment, choosesFromEnd());
  if (env_.candidatesAlwaysOpen) {
    // The first candidate is what Space takes, so it is the text as shown: the longest candidate
    // the text ends with (你好, not 好; 現 of 要現, not the phrase 藥線).
    std::string text;
    for (const Segment& before : composer_->segments()) {
      if (before.start + before.length <= segment.start) text += before.text;
    }
    std::vector<uint32_t> shown = CharModel::CodePoints(text + segment.text);
    auto showing = std::find_if(candidates.begin(), candidates.end(), [&](const std::string& candidate) {
      std::vector<uint32_t> word = CharModel::CodePoints(candidate);
      return word.size() <= shown.size() && std::equal(word.begin(), word.end(), shown.end() - word.size());
    });
    if (showing != candidates.end()) std::rotate(candidates.begin(), showing, showing + 1);
  } else if (!segment.chosen && !segment.text.empty() && !segment.reading.starts_with('_')) {
    // The sentence prediction can differ from the dictionary's first word. Promote it
    // before packing rows so typing, number keys and the expanded list agree.
    auto predicted = std::find(candidates.begin(), candidates.end(), segment.text);
    if (predicted != candidates.end()) std::rotate(candidates.begin(), predicted, predicted + 1);
  }
  // The syllables' Zhuyin itself, as the system keyboards offer it: last in the first row when
  // every column holds one candidate each (iOS) and it fits that column, otherwise right after
  // the first row, which keeps the candidates' digits and leaves no column empty.
  *readingIndex = -1;
  if (offersAt(segment)) {
    for (const auto& word : roman_.offers) std::erase(candidates, word);
    size_t at = roman_.preferred ? 0 : std::min<size_t>(roman_.known ? 1 : 3, candidates.size());
    candidates.insert(candidates.begin() + at, roman_.offers.begin(), roman_.offers.end());
    return candidates;
  }
  // Punctuation readings start with _; one spelling of several syllables has no one Zhuyin.
  if (candidates.empty() || segment.reading.rfind("_", 0) == 0 || segment.reading.find(Reading::kOr) != std::string::npos) {
    return candidates;
  }
  std::string zhuyin;
  for (char c : segment.reading) {
    if (c != '-' && c != Composer::kAnyTone) zhuyin += c;  // the grid's separator
  }
  if (std::find(candidates.begin(), candidates.end(), zhuyin) == candidates.end()) {
    int firstRow = static_cast<int>(firstRowSize(candidates));
    int limit = columns();
    *readingIndex = firstRow < limit || span(zhuyin, limit) > 1 ? firstRow : limit - 1;
    candidates.insert(candidates.begin() + *readingIndex, zhuyin);
  }
  return candidates;
}

void Controller::pack(const std::vector<std::string>& words, std::vector<int>* rowStarts, std::vector<int>* columns) const {
  rowStarts->clear();
  columns->clear();
  int limit = this->columns(), column = limit;  // the parameter columns shadows the method
  for (int i = 0; i < static_cast<int>(words.size()); i++) {
    int width = span(words[i], limit);
    if (column + width > limit) {
      rowStarts->push_back(i);
      column = 0;
    }
    columns->push_back(column);
    column += width;
  }
}

std::optional<Segment> Controller::activeSegment() const {
  if (japanese_ && activeEnd_ != SIZE_MAX) return japaneseComposer()->conversionSpan(activeStart_, activeEnd_);
  std::optional<Segment> segment = composer_->segmentFrom(activeStart_);
  if (!segment || activeEnd_ >= segment->start + segment->length) return segment;
  size_t length = activeEnd_ - segment->start;
  size_t cut = 0;
  for (size_t i = 0; i < length; i++) cut = segment->reading.find('-', cut) + 1;  // the grid's separator
  // Its characters too when the phrase has one per syllable.
  std::u16string text = ToUtf16(segment->text);
  return Segment{text.size() == segment->length ? ToUtf8(text.substr(0, length)) : "", segment->reading.substr(0, cut - 1),
                 segment->start, length, false};
}

void Controller::startChoosingAt(size_t start, bool render, const std::string& promoted) {
  // Opening the list often follows a walk (a pick, Down), and refine() waits while choosing: without this the
  // list would be of the unreranked sentence, and change under the user once it closed. Only a reranked
  // composition ranks its words by the sentence model, with the cache its rerank filled.
  settleRefine();
  openListAt(start, render, promoted);
}

void Controller::openListAt(size_t start, bool render, const std::string& promoted, size_t end) {
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  activeStart_ = start;
  activeEnd_ = end;
  // 日 from inside a word, where the cursor was moved back to: the rest of the word, as 中 lists from the cursor.
  if (japanese_ && end == SIZE_MAX && !composer_->segmentFrom(start)) {
    for (const Segment& segment : composer_->segments()) {
      if (start > segment.start && start < segment.start + segment.length) activeEnd_ = segment.start + segment.length;
    }
  }
  std::optional<Segment> whole = composer_->segmentFrom(start);
  size_t cursor = composer_->cursor();
  // Choosing the word before the cursor, with the cursor inside a phrase, is choosing the
  // phrase's part before it: 打 of 打|字.
  if (!japanese_ && choosesFromEnd() && whole && start < cursor && cursor < whole->start + whole->length) activeEnd_ = cursor;
  std::optional<Segment> segment = activeSegment();
  if (!segment) return;
  // After an explicit +, the new user phrase takes priority over the automatic prediction.
  if (!promoted.empty()) segment->text = promoted;
  std::vector<std::string> candidates = choicesFor(*segment, &readingIndex_);
  if (candidates.empty()) return;
  if (keepPinnedRow(*segment)) {
    std::string readingWord = readingIndex_ >= 0 ? candidates[readingIndex_] : "";
    std::vector<std::string> ordered;
    ordered.reserve(candidates.size());
    std::unordered_set<std::string> remaining(candidates.begin(), candidates.end());
    for (const std::string& word : pinnedRow_->words) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    for (const std::string& word : candidates) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    candidates = std::move(ordered);
    if (!readingWord.empty()) {
      auto at = std::find(candidates.begin(), candidates.end(), readingWord);
      readingIndex_ = at != candidates.end() ? static_cast<int>(at - candidates.begin()) : -1;
    }
  }
  choosing_ = true;
  expanded_ = false;
  firstRow_ = 0;
  candidates_ = std::move(candidates);
  pack(candidates_, &rowStarts_, &columns_);
  auto current = std::find(candidates_.begin(), candidates_.end(), segment->text);
  // Always open, choosing starts at the first candidate, which is the text as shown (choicesFor).
  selection_ = roman_.preferred || current == candidates_.end() || env_.candidatesAlwaysOpen ? 0 : static_cast<int>(current - candidates_.begin());
  if (render) refresh();
}

void Controller::choose(int index) {
  if (choosing_ && index >= 0 && index < static_cast<int>(candidates_.size())) pick(index);
}

void Controller::chooseAndCommit(int index) {
  if (!choosing_ || index < 0 || index >= static_cast<int>(candidates_.size())) return;
  pick(index, /*moveOn=*/false);
  if (composer_->isEmpty()) return;  // the Zhuyin itself, which already sent the composition
  commitSentence();
}

bool Controller::openSymbolList(const std::string& reading) {
  if (!composer_->insertSymbols(reading)) return false;
  startChoosingAt(composer_->cursor() - 1);
  if (!choosing_) {  // no candidates to choose from
    composer_->backspace();
    refresh();
    return true;
  }
  symbolReading_ = reading;
  if (reading.rfind("_emoji_groups", 0) == 0) emojiGroups_ = reading;
  expanded_ = true;  // the whole list, not a row of it
  refresh();
  return true;
}

void Controller::forgetSelectedLearned() {
  env_.refines->cancelAndWait();
  if (!symbolReading_.empty() || !personal_ || !(romanized() ? env_.pinyinUserChoices : env_.userChoices)) {
    client_.beep();
    return;
  }
  std::optional<Segment> segment = activeSegment();
  if (!segment || selection_ == readingIndex_) {
    client_.beep();
    return;
  }
  std::string word = candidates_[selection_];
  bool isRoman = romanCandidate(selection_);
  bool forgotten = isRoman ? (env_.userChoices && env_.userChoices->forget("latin:" + Lowercase(roman_.keys), word))
                           : composer_->forgetLearnedWord(*segment, word, choosesFromEnd());
  if (!forgotten) {
    client_.beep();
    return;
  }
  if (!isRoman && romanized()) env_.pinyinUserChoicesDirty = true;
  else env_.userChoicesDirty = true;
  SaveUserChoices(env_, /*force=*/true);
  if (romanCandidate(selection_)) {
    updateRomanOffers();
    startChoosingAt(0, false);
  } else if (choosing_) {
    startChoosingAt(activeStart_, false);
  }
  notice_ = "已忘記學習紀錄「" + word + "」";
  refresh();
}

void Controller::excludeSelected() {
  if (romanCandidate(selection_) || !symbolReading_.empty()) {  // symbols and emoji are no dictionary words to exclude
    client_.beep();
    return;
  }
  std::optional<Segment> segment = activeSegment();
  if (!segment || selection_ == readingIndex_ || env_.userPhrasesPath.empty()) {
    client_.beep();  // the Zhuyin itself is no word
    return;
  }
  std::string word = candidates_[selection_];
  // Typed without a tone, the file's line needs the word's whole reading, or it excludes nothing.
  std::string reading = composer_->ownReading(composer_->readingOf(*segment, word, choosesFromEnd()), word);
  if (reading.empty() || reading.find('_') != std::string::npos) {  // punctuation (_punctuation_…) is no word either
    client_.beep();
    return;
  }
  if (!excludeConfirm_) {  // the first press asks, in the proof row
    excludeConfirm_ = true;
    refresh();
    return;
  }
  excludeConfirm_ = false;
  std::string path = excludedPath();
  if (!AppendLine(path, word + ' ' + reading + '\n')) {
    client_.beep();
    return;
  }
  ReloadAfterEdit(env_);
  composer_->reloadWords();
  // The selection stays where it was, now on the next candidate, and the grid as open as it was.
  int place = selection_;
  bool wasExpanded = expanded_;
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_);
  if (choosing_) {
    selection_ = std::min(place, static_cast<int>(candidates_.size()) - 1);
    expanded_ = wasExpanded;
  }
  notice_ = "已排除「" + word + "」，按 " + env_.backspaceKeycap + " 還原";  // in the panel, which the badge under the caret would be pushed aside by
  undoLine_ = word + ' ' + reading + '\n';
  undoPath_ = path;
  refresh();
}

void Controller::promoteSelected() {
  if (romanCandidate(selection_)) {
    client_.beep();
    return;
  }
  std::optional<Segment> segment = activeSegment();
  if (!segment || selection_ == readingIndex_ || env_.userPhrasesPath.empty()) {
    client_.beep();  // the Zhuyin itself is no word
    return;
  }
  std::string word = candidates_[selection_];
  std::string reading = composer_->readingOf(*segment, word, choosesFromEnd());
  if (reading.empty() && spec_.fuzzy) {  // the only word that has none: one of a near sound, which the typed Zhuyin does not read as
    notice_ = "「" + word + "」是近似音，不能加入自訂詞";
    refresh();
    return;
  }
  // A reading typed without a tone stands for several; the file's lines have the word's whole one.
  // Punctuation (_punctuation_…) is no word.
  reading = composer_->ownReading(reading, word);
  if (reading.empty() || reading.find('_') != std::string::npos) {
    client_.beep();
    return;
  }
  std::string line = word + ' ' + reading + '\n';
  std::string text = ReadWholeFile(phrasesPath());
  bool already = HasLine(text, line);
  if (already || !AppendLine(phrasesPath(), line)) {
    client_.beep();
    return;
  }
  ReloadAfterEdit(env_);
  composer_->reloadWords();
  bool wasExpanded = expanded_;
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_, /*render=*/false, word);
  if (choosing_) expanded_ = wasExpanded;
  notice_ = "已加入自訂詞「" + word + "」，按 " + env_.backspaceKeycap + " 還原";
  undoLine_ = line;
  undoPath_ = phrasesPath();
  refresh();
}

void Controller::undoLastLine(const std::string& path, const std::string& line) {
  if (!RemoveLastLine(path, line)) {
    client_.beep();
    return;
  }
  ReloadAfterEdit(env_);
  composer_->reloadWords();
  std::string word = line.substr(0, line.find(' '));
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_);
  if (choosing_) {
    auto back = std::find(candidates_.begin(), candidates_.end(), word);
    if (back != candidates_.end()) selection_ = static_cast<int>(back - candidates_.begin());
  }
  notice_ = "已還原「" + word + "」";
  refresh();
}

void Controller::pickFromTypingRow(int index) {
  if (!rowSegment_) {
    client_.beep();
    return;
  }
  // Not reranked first: the index is into the row as drawn, which a click can reach before refine() has run.
  openListAt(*rowSegment_, /*render=*/false);
  if (choosing_ && index >= 0 && index < rowEnd(0)) {
    pick(index, /*moveOn=*/false);
  } else {
    client_.beep();
    choosing_ = false;
    refresh();
  }
}

void Controller::clickCandidate(int row, int index) {
  // From the window, or on Windows from any app through the server's pipe: anything may come.
  if (row < 0 || index < 0) return;
  // The row shown while typing is not candidates_, which holds the last word chosen, if any:
  // pickFromTypingRow checks the index against the row it opens.
  if (!choosing_ && !associated_) {
    if (row == 0 && rowSegment_) pickFromTypingRow(index);
    return;
  }
  if (index >= static_cast<int>(candidates_.size()) || row >= static_cast<int>(candidates_.size())) return;
  if (!expanded_ && row != 0) return;
  int shown = expanded_ ? firstRow_ + row : rowOf(selection_);
  if (shown >= static_cast<int>(rowStarts_.size())) return;
  int at = rowStarts_[shown] + index;
  if (at >= rowEnd(shown)) return;
  if (associated_) {
    pickAssociated(at);
  } else {
    pick(at);
  }
}

void Controller::toggleGrid() {
  if (!choosing_ && !associated_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_ && !associated_) return;
  expanded_ = !expanded_;
  associated_ ? showAssociated() : refresh();
}

bool Controller::scrollCandidates(int rows) {
  if (!env_.settings->flag(Setting::kWheelScroll)) return false;
  if (!choosing_ && !associated_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_ && !associated_) return false;
  int row = rowOf(selection_);
  int to = std::clamp(row + rows, 0, static_cast<int>(rowStarts_.size()) - 1);
  if (to == row) return false;
  selection_ = expanded_ && !associated_ ? indexInRow(to, columns_[selection_]) : rowStarts_[to];
  associated_ ? showAssociated() : refresh();
  return true;
}

void Controller::pick(int index, bool moveOn) {
  env_.refines->cancelAndWait();  // it learns the pick
  if (romanCandidate(index)) {
    sendRoman(candidates_[index], true);
    return;
  }
  // A later explicit Chinese pick must be able to undo a remembered preference for English.
  if (roman_.known && personal_ && spec_.rememberChoices && env_.userChoices && symbolReading_.empty() && !activeStart_) {
    std::string reading = "latin:" + Lowercase(roman_.keys);
    for (const auto& word : roman_.offers) {
      if (env_.userChoices->boost("", "", reading, word) > 0 && env_.userChoices->forget(reading, word)) {
        env_.userChoicesDirty = true;
      }
    }
    if (env_.userChoicesDirty) SaveUserChoices(env_, false);
  }
  roman_ = {};
  if (symbolReading_.rfind("_emoji_groups", 0) == 0) {
    // The symbols before the groups (～) are picked as any; a group's emoji take the place of the groups.
    int symbols = static_cast<int>(candidates_.size() - env_.lm->emojiGroupCount());
    if (index >= symbols) {
      composer_->backspace();
      openSymbolList("_emoji_list_" + std::to_string(index - symbols));
      return;
    }
  }
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  zhuyinEdited_ = true;  // also when picked by a click, which passes no key
  std::optional<Segment> segment = activeSegment();
  if (segment && index == readingIndex_) {
    // The grid holds only words, so the Zhuyin goes in with the rest of the composition, ending it.
    std::string before, after;
    for (const Segment& other : composer_->segments()) {
      if (other.start + other.length <= segment->start) {
        before += other.text;
      } else if (other.start >= segment->start + segment->length) {
        after += other.text;
      } else {
        // A phrase the chosen part is inside keeps its characters before and after that part.
        // shortcut: a phrase without one character per syllable drops them; such phrases are rare.
        std::u16string text = ToUtf16(other.text);
        if (text.size() != other.length) continue;
        size_t end = segment->start + segment->length;
        if (other.start < segment->start) before += ToUtf8(text.substr(0, segment->start - other.start));
        if (other.start + other.length > end) after += ToUtf8(text.substr(end - other.start));
      }
    }
    std::string text = before + candidates_[index] + after;
    sendComposed(text);
    learn(text);
    composer_->clear();
    choosing_ = false;
    hidePanel();
    return;
  }
  size_t pickedLength = SIZE_MAX;
  if (segment) {
    auto activeChoices = romanized() ? env_.pinyinUserChoices : env_.userChoices;
    uint64_t beforeVer = activeChoices ? activeChoices->version() : 0;
    if (std::string reading = japanese_ ? composer_->readingOf(*segment, candidates_[index]) : ""; !reading.empty()) {
      pickedLength = std::ranges::count(reading, '-') + 1;
    }
    composer_->choose(*segment, candidates_[index], choosesFromEnd());
    if (activeChoices && activeChoices->version() != beforeVer) {
      if (romanized()) env_.pinyinUserChoicesDirty = true;
      else env_.userChoicesDirty = true;
      SaveUserChoices(env_, /*force=*/false);
    }
  }
  if (boBan() && symbolReading_.empty()) {
    commit();
    return;
  }
  std::optional<size_t> next;
  if (moveOn && choosingPrefix()) next = openSegment();
  else if (moveOn && env_.settings->flag(Setting::kNextDoubtful)) next = doubtfulAfter(activeStart_, false);
  // 日: a word shorter than the span it was listed for goes on to the rest of the span.
  if (!next && moveOn && segment && pickedLength < segment->length) next = segment->start + pickedLength;
  if (next) {
    startChoosingAt(*next);
  } else {
    choosing_ = false;
    // With numbered words, choosing the last one is the end of the sentence, as in other 拼音 IMEs.
    if (digitsPick() && choosingPrefix() && !openSegment()) commitWithAssociated(composer_->text());
    else refresh();
  }
}

// MARK: Output

void Controller::dropSymbolList() {
  if (!choosing_ || symbolReading_.empty()) return;
  composer_->backspace();
  symbolReading_.clear();
}

bool Controller::undoChoice() {
  if (!choosingPrefix() || !openSegment()) return false;  // all chosen: it deletes, as before
  std::optional<size_t> start = composer_->undoChoice();
  if (!start) return false;
  bool reopen = std::exchange(choosing_, false);
  updateRomanOffers();
  if (reopen) startChoosingAt(*start);
  else refresh();
  return true;
}

bool Controller::pickHighlighted() {
  if (!digitsPick() || !rowSegment_ || !panel_) return false;
  std::optional<Segment> word = composer_->segmentFrom(*rowSegment_);
  if (!word || word->start + word->length >= composer_->readingCount()) return false;
  pickFromTypingRow(panel_->selection);
  return true;
}

void Controller::startChoosingAtNext() {
  startChoosingAt(openSegment().value_or(defaultSegment()), /*render=*/false);
  if (!choosing_) return;
  selection_ = std::min(static_cast<int>(candidates_.size()) - 1, selection_ + 1);
  refresh();
}

bool Controller::handleAssociated(const KeyEvent& event) {
  // Shift with a digit picks, as in McBopomofo: the digits alone are Zhuyin (大千's 1 is ㄅ). The digit
  // is the key's, whatever the layout types with Shift there (German's Shift+2 is ").
  char c = SingleCharacter(event);
  size_t index = std::string::npos;
  if (event.numpad && c >= '1' && c <= '9' && env_.settings->flag(Setting::kKeypadPicks)) {
    index = c - '1';
  } else if (event.shift && !event.control && !event.alt && !event.win && event.digitKey) {
    index = event.digitKey - '1';
  }
  int row = rowOf(selection_), rows = static_cast<int>(rowStarts_.size());
  if (index < static_cast<size_t>(rowEnd(row) - selection_)) {
    pickAssociated(selection_ + static_cast<int>(index));
    return true;
  }
  // The rows as the candidates' grid goes through them; selection_ is the labeled row's first phrase.
  bool modified = event.shift || event.control || event.alt || event.win;
  if (rows > 1 && !modified) {
    switch (event.key) {
      case Key::kDown:
        if (row + 1 < rows) {
          expanded_ = true;
          selection_ = rowStarts_[row + 1];
        }
        showAssociated();
        return true;
      case Key::kUp:
        if (row > 0) {
          selection_ = rowStarts_[row - 1];
        } else if (expanded_) {
          expanded_ = false;
        } else {
          break;  // past the first row, the list closes and Up goes on
        }
        showAssociated();
        return true;
      case Key::kPageDown:
        selection_ = rowStarts_[expanded_ ? std::min(rows - 1, row + kExpandedRows) : (row + 1) % rows];
        showAssociated();
        return true;
      case Key::kPageUp:
        selection_ = rowStarts_[std::max(0, row - (expanded_ ? kExpandedRows : 1))];
        showAssociated();
        return true;
      case Key::kEscape:
        if (!expanded_) break;
        expanded_ = false;
        showAssociated();
        return true;
      default:
        break;
    }
  }
  hidePanel();
  return event.key == Key::kEscape;
}

void Controller::pickAssociated(int index) {
  std::string phrase = candidates_[index];
  hidePanel();
  insertText(phrase);
  rememberCommitted(phrase);
  learn(phrase);
}

}  // namespace ProjectKey
