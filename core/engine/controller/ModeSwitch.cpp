// Controller: switching 中, 英 and 日, full-width and 繁/簡, and Tab turning keys typed in the wrong mode
// into what they were meant to be.
#include "controller/Controller.h"

#include <algorithm>
#include <cctype>

#include "controller/Typing.h"
#include "engines/japanese/JapaneseComposer.h"
#include "engines/zhuyin/ZhuyinComposer.h"

namespace ProjectKey {

namespace {

// Whether `keys` hold a tone key, which plain words do not: Space for the first tone does not count.
bool HasToneKey(const IComposer& composer, const std::string& keys) {
  return std::any_of(keys.begin(), keys.end(), [&](char key) { return composer.isToneKey(key); });
}

// Whether the `length` bytes that end `before` begin a word: not the end of Osaka, whose O's Shift cut the English run.
bool WordStarts(const std::string& before, size_t length) {
  return before.size() <= length || !std::isalnum(static_cast<unsigned char>(before[before.size() - length - 1]));
}

// Whether each word of the keys is a Zhuyin syllable: "wu " (ㄊㄧ, first tone) or "su" (ㄋㄧ, no tone) is one
// as well as a spelling the checker allows.
bool Syllables(const IComposer& composer, const std::string& keys) {
  for (size_t start = 0; start <= keys.size();) {
    size_t end = keys.find(' ', start);
    if (end == std::string::npos) end = keys.size();
    std::string word = keys.substr(start, end - start);
    if (!word.empty() && !composer.isSyllableKeys(word + " ") && !composer.isSyllableKeys(word)) return false;
    start = end + 1;
  }
  return true;
}

}  // namespace

void Controller::syncEnglishMode() {
  if (env_.englishMode && !env_.settings->flag(Setting::kEnglishMode)) {
    env_.englishMode = false;
    forgetEnglishRun();
  }
}

void Controller::showMode() {
  if (!env_.settings->flag(Setting::kModePerApp)) {
    // Turning the feature off keeps the current state for all apps.
    if (env_.appTraditional && SwitchesScript(*env_.settings) && *env_.appTraditional != env_.settings->flag(Setting::kTraditional)) {
      env_.settings->set(Setting::kTraditional, *env_.appTraditional);
    }
    env_.appTraditional.reset();
    env_.modeApp.clear();
    env_.appModes.clear();
  } else if (!app_.empty() && app_ != env_.modeApp) {  // an app that does not say which it is keeps the mode
    // The first app inherits the current mode. New apps start with the global Chinese script.
    bool traditional = env_.settings->flag(Setting::kTraditional);
    if (env_.modeApp.empty()) {
      env_.appTraditional = traditional;
    } else {
      env_.appModes[env_.modeApp] = {CurrentMode(env_), env_.fullWidth, env_.appTraditional.value_or(traditional)};
      auto [it, inserted] = env_.appModes.try_emplace(app_, Environment::AppMode{InputMode::kChinese, false, traditional});
      const auto& mode = it->second;
      env_.englishMode = mode.language == InputMode::kEnglish;
      env_.japaneseMode = mode.language == InputMode::kJapanese && env_.settings->flag(Setting::kJapanese) && loadJapanese(true);
      env_.fullWidth = mode.fullWidth;
      env_.appTraditional = mode.traditional;
    }
    env_.modeApp = app_;
  }
  syncEnglishMode();
  if (!env_.settings->flag(Setting::kFullWidthToggle)) env_.fullWidth = false;
  env_.shiftWalk.reset();  // a new field: the next tap goes back to the mode last typed in
  if (!ChineseOn(*env_.settings)) loadJapanese(/*pairs=*/true);  // 日 alone: what is typed from the start
  if (env_.settings->flag(Setting::kShowModeOnFocus)) showModeBadge();
}

bool Controller::loadJapanese(bool pairs) {
  if (!env_.japanese && !env_.japanesePath.empty()) {
    auto japanese = std::make_shared<Lexicon>();
    japanese->loadLanguageModel(env_.japanesePath.c_str());
    japanese->setJapanese(Utf8(Path(env_.japanesePath).parent_path() / "japanese-readings.tsv"));
    if (japanese->isDataModelLoaded()) env_.japanese = japanese;
    if (!env_.japanese) env_.japanesePath.clear();  // tried once, not at every key the Tab offers look at
  }
  if (pairs && env_.japanese && !env_.japaneseBigram) {
    auto bigram = std::make_shared<Bigram>();
    if (bigram->load(Utf8(Path(env_.japanesePath).parent_path() / "japanese-bigram.bin"))) env_.japaneseBigram = bigram;
    auto sentences = std::make_shared<SentenceModel>();
    if (sentences->load(Utf8(Path(env_.japanesePath).parent_path() / "japanese-sentence.bin"))) env_.japaneseSentences = sentences;
  }
  return env_.japanese != nullptr;
}

bool Controller::setJapaneseMode(bool japanese) {
  commit();
  if (japanese && !loadJapanese(/*pairs=*/true)) return false;
  env_.japaneseMode = japanese;
  makeComposer();
  return true;
}

void Controller::setMode(InputMode mode) {
  if (mode == InputMode::kJapanese && env_.settings->flag(Setting::kJapanese)) {
    env_.japaneseMode = loadJapanese(/*pairs=*/true);
  } else {
    env_.japaneseMode = false;
  }
  switchMode(mode == InputMode::kEnglish);
}

void Controller::showModeBadge() {
  if (env_.settings->flag(Setting::kShowModeBadge)) client_.showIndicator(ModeLabel(env_));
}

void Controller::switchMode(bool english) {
  backToEnglish_ = false;
  env_.englishMode = english && env_.settings->flag(Setting::kEnglishMode);
  capital_ = 0;
  if (env_.englishMode) recentText_.clear();
  showModeBadge();
}

bool Controller::typeFullWidth(char c) {
  if (!env_.fullWidth || c < ' ' || c > '~') return false;
  recentText_.clear();
  insertText(FullWidth(c));
  return true;
}

void Controller::handleCapsLock(std::optional<bool> on) {
  shiftAlone_ = false;
  dictation_.interrupt();
  if (on) env_.capsLock = *on;
  if (!SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
    if (EnglishModeActive(env_)) showModeBadge();
    return;
  }
  commit();
  forgetEnglishRun();
  env_.shiftWalk.reset();
  InputMode now = CurrentMode(env_);
  if (env_.settings->flag(Setting::kJapanese) && ChineseOn(*env_.settings) && !SwitchesMode(*env_.settings, Setting::kShiftToggle)) {
    // Without the Shift switch it is the only way to 日: 中, 英, 日 in turn.
    setMode(now == InputMode::kChinese ? InputMode::kEnglish : now == InputMode::kEnglish ? InputMode::kJapanese : InputMode::kChinese);
  } else {
    // Between 英 and the other mode, 中 or 日 as last typed in, like the system's Caps Lock switch to and from ABC.
    setMode(now != InputMode::kEnglish ? InputMode::kEnglish : env_.typedIn != InputMode::kEnglish ? env_.typedIn : env_.typedBefore);
  }
}

void Controller::handleShift(bool down, ShiftKey key) {
  if (down) dictation_.interrupt();
  // A Shift tap switches between enabled languages; the other side's, with one side chosen, is only a Shift.
  int side = env_.settings->get(Setting::kShiftSide);
  bool switches = side == static_cast<int>(ShiftKey::kEither) || key == ShiftKey::kEither || static_cast<int>(key) == side;
  if (!SwitchesMode(*env_.settings, Setting::kShiftToggle) || !switches) {
    shiftAlone_ = false;
  } else if (down) {
    shiftAlone_ = true;
  } else if (shiftAlone_) {
    shiftAlone_ = false;
    toggleMode();
  }
}

void Controller::handleOtherModifier() {
  shiftAlone_ = false;
  dictation_.interrupt();
}

void Controller::toggleFullWidth() {
  if (!env_.settings->flag(Setting::kFullWidthToggle)) {
    env_.fullWidth = false;
    return;
  }
  commit();
  forgetEnglishRun();
  syncEnglishMode();
  env_.fullWidth = !env_.fullWidth;
  showModeBadge();
}

void Controller::toggleSimplified() {
  shiftAlone_ = false;  // the shortcut may include Shift and bypass handleKey
  if (!SwitchesScript(*env_.settings)) return;
  int own = env_.settings->get(Setting::kSimplifiedKeyboardLayout);
  bool layoutChanges = own >= 0 && own != env_.settings->get(Setting::kKeyboardLayout);
  if (layoutChanges) {
    // Keys typed in one layout mean other syllables in the next: what they made goes to the app as it is.
    commit();
    forgetEnglishRun();
  }
  syncEnglishMode();
  if (env_.appTraditional) env_.appTraditional = WritesSimplified(env_);
  else env_.settings->set(Setting::kTraditional, WritesSimplified(*env_.settings));
  showModeBadge();
  if (!composer_->isEmpty()) refresh();  // the composition shows in the other script
}

void Controller::toggleMode() {
  syncEnglishMode();
  if (!CanSwitchModes(*env_.settings)) {
    env_.shiftWalk.reset();
    return;
  }
  commit();
  forgetEnglishRun();
  std::vector<InputMode> modes;
  if (ChineseOn(*env_.settings)) modes.push_back(InputMode::kChinese);
  if (env_.settings->flag(Setting::kEnglishMode)) modes.push_back(InputMode::kEnglish);
  if (env_.settings->flag(Setting::kJapanese)) modes.push_back(InputMode::kJapanese);
  auto at = [](const std::vector<InputMode>& list, InputMode mode) { return std::ranges::find(list, mode) - list.begin(); };
  InputMode now = CurrentMode(env_);
  if (env_.shiftWalk && (!std::ranges::count(modes, env_.shiftWalk->first) || !std::ranges::count(modes, env_.shiftWalk->second))) env_.shiftWalk.reset();
  if (!env_.shiftWalk) {
    // The first tap goes back to the mode typed in before; with none, on in 中, 英, 日's order.
    InputMode back = env_.typedIn != now ? env_.typedIn : env_.typedBefore;
    env_.shiftWalk = {now, back != now && std::ranges::count(modes, back) ? back : modes[(at(modes, now) + 1) % modes.size()]};
  }
  // Taps with no key between: where they started, that first stop, then the mode left.
  auto [start, first] = *env_.shiftWalk;
  std::vector<InputMode> walk = {start, first};
  for (InputMode mode : modes) {
    if (mode != start && mode != first) walk.push_back(mode);
  }
  setMode(walk[(at(walk, now) + 1) % walk.size()]);
}

void Controller::forgetEnglishRun() {
  englishRun_.clear();
  englishHintReplaceable_ = false;
  if (panel_ && !panel_->keyHint.empty()) hidePanel();
}

void Controller::trackEnglish(const KeyEvent& event) {
  char c = SingleCharacter(event);
  if (event.key == Key::kBackspace) {
    if (!englishRun_.empty()) englishRun_.pop_back();
  } else if (!event.shift && !event.numpad &&
             (c == ' ' || (c >= 'a' && c <= 'z') || (c && (composer_->isReadingKey(c) || composer_->isToneKey(c))))) {
    // Any letter: with nothing open, a romanization's i or tone digit is no reading key, yet is in ni3.
    englishRun_ += c;
  } else {
    englishRun_.clear();
  }
}

// What Tab turns the end of the English run into: Zhuyin with a tone key into 中 (plain words like "so "
// can happen to spell a first-tone syllable), else with 日 typed in romaji, its last word into 日 when it
// is romaji of 日's words and no English one.

std::optional<Controller::RunOffer> Controller::englishRunOffer() {
  if (!env_.settings->flag(Setting::kEnglishToZhuyin)) return std::nullopt;
  size_t spaces = 0;
  std::string keys = ZhuyinAtEnd(*composer_, englishRun_, &spaces);
  if (HasToneKey(*composer_, keys)) {
    composer_->typeKeys(keys);
    std::string text = composer_->text();
    composer_->clear();
    return RunOffer{InputMode::kChinese, keys, spaces, text};
  }
  if (!offersJapanese()) return std::nullopt;
  std::string body = englishRun_.substr(0, englishRun_.size() - spaces);
  std::string word = body.substr(body.rfind(' ') + 1);
  std::optional<std::string> kana = romajiKana(word);
  if (!kana || !japaneseWords(*kana) || englishOf(word)) return std::nullopt;
  return RunOffer{InputMode::kJapanese, word, spaces, japaneseText(*kana)};
}

// While English mode passes through Zhuyin or romaji, shows what Tab would turn it into.

void Controller::showEnglishHint() {
  englishHintReplaceable_ = false;
  // Avoid synchronous client IPC on ordinary English keys and Backspace when there is nothing to offer.
  std::optional<RunOffer> offer = englishRunOffer();
  if (!offer) {
    if (panel_ && !panel_->keyHint.empty()) hidePanel();
    return;
  }
  // Tab replaces the keys only where the app shows them before the caret (convertEnglishRun); the
  // key just passed through may not have reached the app yet.
  std::string typed = offer->keys + std::string(offer->spaces, ' ');
  std::string before = client_.textBeforeCaret();
  size_t shown = before.ends_with(typed)                                                           ? typed.size()
                 : typed.size() > 1 && before.ends_with(typed.substr(0, typed.size() - 1)) ? typed.size() - 1
                                                                                             : 0;
  bool replaceable = shown && (offer->mode != InputMode::kJapanese || WordStarts(before, shown));
  if (!replaceable) {
    if (panel_ && !panel_->keyHint.empty()) hidePanel();
    return;
  }
  englishHintReplaceable_ = true;
  englishHintJapanese_ = offer->mode == InputMode::kJapanese;
  PanelContent content;
  content.columns = columns();
  content.segments = {offer->text};
  content.doubtful = {false};
  content.caret = Utf16Length(content.segments[0]);
  content.showsProof = true;
  content.keyHint = env_.tabKeycap;
  content.replacedText = typed;  // the English that goes
  showPanel(content);
}

// MARK: Zhuyin that is English

void Controller::trackZhuyin(const KeyEvent& event) {
  char c = SingleCharacter(event);
  bool englishSpace = !choosing_ && !event.shift && !event.control && !event.numpad &&
                      event.key == Key::kSpace && !japanese_ && !boBan() &&
                      env_.settings->get(Setting::kSpaceAction) == 0 && zhuyinComposer() &&
                      zhuyinComposer()->trailingPureEnglish();
  bool typing = !choosing_ && !event.shift && !event.control && !event.numpad &&
                (event.key == Key::kSpace ? (composer_->hasPendingReading() || englishSpace)
                                          : c && composer_->isReadingKey(c));
  // Shift+letter commits and the app types the capital, which may begin the word the keys go on to spell.
  if (!choosing_ && event.shift && c >= 'A' && c <= 'Z' && !env_.fullWidth) {
    capital_ = c;
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropMandarin();
    return;
  }
  if (composer_->isEmpty()) {
    if (!typing || !zhuyinKeys_.empty()) capital_ = 0;
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropMandarin();
  }
  // Opening the candidates and moving among them changes nothing; any other key
  // (Backspace, arrows in the text, picking) edits the composition apart from the keys.
  bool browsing = false;
  switch (event.key) {
    case Key::kDown:
    case Key::kTab:
    case Key::kSpace:  // opens the candidates as Down does; with a reading pending it types
      browsing = choosing_ || composer_->pendingReading().empty();
      break;
    case Key::kUp:
    case Key::kLeft:
    case Key::kRight:
    case Key::kPageUp:
    case Key::kPageDown:
    case Key::kEscape:
    case Key::kBackspace:  // while choosing it only closes the candidates, as Escape does
      browsing = choosing_;
      break;
    case Key::kReturn:  // commits, or picks, which counts as an edit itself
      browsing = !selectAnchor_;
      break;
    default:
      break;
  }
  if (typing) {
    zhuyinKeys_ += (event.key == Key::kSpace ? ' ' : c);
  } else if (!browsing) {
    zhuyinEdited_ = true;
  }
}

// The keys behind the composition as English when they spell words that are not all Zhuyin syllables: all
// of them, or the first letters after a syllable a tone ended that do, the words before going first
// (ㄧˋ ㄉㄧㄢˇ then blur: 一點blur; ㄕㄨㄛ then hello world: 說hello world). A first word that is also a
// syllable a space ended reads either way, Chinese first unless Setting::kEnglishPhraseFirst: 吃 then cereal, and
// "t cereal"; 因 then next, and "up next".

std::vector<std::pair<std::string, std::string>> Controller::englishTyped() {
  std::vector<std::pair<std::string, std::string>> found;
  if (zhuyinEdited_ || japanese_ || !env_.settings->flag(Setting::kZhuyinToEnglish)) return found;
  auto wordsOf = [&](const std::string& keys) {
    IComposer& words = mandarin();  // first: it drops mandarinWords_ when they are out of date
    for (const auto& [typed, text] : mandarinWords_) {
      if (typed == keys) return text;
    }
    words.typeKeys(keys);
    std::string text = words.text();
    words.clear();
    mandarinWords_.emplace_back(keys, text);
    return text;
  };
  // A capital the app typed begins the composition, not the letters.
  for (size_t run = 0; run < zhuyinKeys_.size() && found.empty() && !(capital_ && run > 0); run++) {
    // A layout's tone letter (許氏's d) ends no run, as it spells too.
    char end = run ? zhuyinKeys_[run - 1] : ' ';
    if (end != ' ' && (!composer_->isToneKey(end) || (end >= 'a' && end <= 'z'))) continue;
    std::string letters = zhuyinKeys_.substr(run);
    if (Syllables(*composer_, capital_ ? static_cast<char>(capital_ - 'A' + 'a') + letters : letters)) continue;
    std::optional<std::string> english = englishOf(letters);
    if (!english) continue;
    size_t space = letters.find(' ');
    if (!capital_ && space != std::string::npos && Syllables(*composer_, letters.substr(0, space))) {
      std::string rest = letters.substr(space + 1);
      std::optional<std::string> shorter = Syllables(*composer_, rest) ? std::nullopt : englishOf(rest);
      if (shorter) found.emplace_back(wordsOf(zhuyinKeys_.substr(0, run + space + 1)), *shorter);
    }
    found.emplace(env_.settings->flag(Setting::kEnglishPhraseFirst) ? found.begin() : found.end(),
                  wordsOf(zhuyinKeys_.substr(0, run)), *english);
  }
  return found;
}

// The keys, after the capital the app typed before them, as English when they spell it; empty otherwise.

std::optional<std::string> Controller::englishOf(const std::string& typed) const {
  return MixedWords::ResolveEnglish(typed, capital_, env_.mixedWords.get(), env_.isEnglish);
}

// What Tab turns the composition into, and the mode it goes on in: English (英); in 中, romaji of 日's
// words that are not Zhuyin syllables (日); in 日, Zhuyin syllables with a tone key, kept by handleComposing (中).

std::optional<std::pair<InputMode, std::string>> Controller::compositionOffer() {
  if (choosing_ || composer_->isEmpty() || romanized() || zhuyinEdited_) return std::nullopt;
  if (!japanese_) {
    auto english = englishTyped();
    if (!english.empty()) return std::pair{InputMode::kEnglish, english.front().first + english.front().second};
    if (capital_ || !offersJapanese() || Syllables(*composer_, zhuyinKeys_)) return std::nullopt;
    std::optional<std::string> kana = romajiKana(zhuyinKeys_);
    if (!kana || !japaneseWords(*kana)) return std::nullopt;
    return std::pair{InputMode::kJapanese, japaneseText(*kana)};
  }
  // In romaji only: typed as Zhuyin, こん is dip too.
  if (japanese_ == 1 && env_.settings->flag(Setting::kZhuyinToEnglish)) {
    // Romaji of 日's words stays: たけ is take too.
    std::optional<std::string> kana = romajiKana(zhuyinKeys_);
    if (!kana || !japaneseWords(*kana)) {
      if (std::optional<std::string> english = englishOf(zhuyinKeys_)) return std::pair{InputMode::kEnglish, *english};
    }
  }
  if (!keepsTones()) return std::nullopt;
  IComposer& chinese = mandarin();
  if (!HasToneKey(chinese, zhuyinKeys_) || ZhuyinAtEnd(chinese, zhuyinKeys_, nullptr) != zhuyinKeys_) return std::nullopt;
  chinese.typeKeys(zhuyinKeys_);
  std::string text = chinese.text();
  chinese.clear();
  return std::pair{InputMode::kChinese, text};
}

// Tab: the composition as compositionOffer has it, and on in that mode, English sent to the app and 英
// when 英文模式 and Setting::kTabSwitchesMode are on; the others' keys typed again, for Tab to take on again.

bool Controller::convertComposition() {
  std::optional<std::pair<InputMode, std::string>> offer = compositionOffer();
  if (!offer) return false;
  std::string keys = std::exchange(zhuyinKeys_, "");
  composer_->clear();
  hidePanel();
  if (offer->first == InputMode::kEnglish) {
    insertText(offer->second.substr(capital_ ? 1 : 0));  // takes the composition's place
    if (env_.settings->flag(Setting::kEnglishMode) && env_.settings->flag(Setting::kTabSwitchesMode)) {
      setMode(InputMode::kEnglish);
    } else {
      capital_ = 0;
      recentText_.clear();
    }
    return true;
  }
  std::string kana = offer->first == InputMode::kJapanese ? romajiKana(keys).value_or("") : "";
  setMode(offer->first);
  makeComposer();
  if (offer->first == InputMode::kJapanese) {
    JapaneseComposer::InsertKana(*composer_, kana);
  } else {
    composer_->typeKeys(keys);
  }
  zhuyinKeys_ = keys;
  refresh();
  return true;
}

// Replaces the end of the English run that englishRunOffer takes with a composition of it, in 中 or 日;
// without Setting::kTabSwitchesMode, 英 returns when the composition ends (handleKey). False when there is none.

bool Controller::convertEnglishRun() {
  std::optional<RunOffer> offer = englishRunOffer();
  englishRun_.clear();
  englishHintReplaceable_ = false;
  // Only what the preview shows: after plain words like "so ", Tab is a Tab.
  if (!offer) return false;
  std::string typed = offer->keys + std::string(offer->spaces, ' ');
  // The keys must still be right before the caret: the app may have moved it.
  std::string before = client_.textBeforeCaret();
  if (!before.ends_with(typed) || (offer->mode == InputMode::kJapanese && !WordStarts(before, typed.size()))) return false;
  // The composition takes the English's place.
  replacing_ = static_cast<uint32_t>(typed.size());
  if (offer->mode == InputMode::kJapanese) {
    std::string kana = romajiKana(offer->keys).value_or("");
    setMode(InputMode::kJapanese);
    backToEnglish_ = !env_.settings->flag(Setting::kTabSwitchesMode);
    makeComposer();
    JapaneseComposer::InsertKana(*composer_, kana);
    zhuyinKeys_ = offer->keys;  // Tab takes them on again
    zhuyinEdited_ = false;
    refresh();
    return true;
  }
  composer_->typeKeys(offer->keys);
  // The keys of an earlier composition, ended by a commit that kept them, are not behind this one.
  zhuyinKeys_.clear();
  zhuyinEdited_ = true;
  env_.englishMode = false;
  backToEnglish_ = !env_.settings->flag(Setting::kTabSwitchesMode);
  refresh();
  showModeBadge();
  return true;
}

bool Controller::willHandleTab(bool shift) const {
  if (!env_.lm || associated_) return false;
  const bool inEnglish = EnglishModeActive(env_) &&
                         (!composer_->isEmpty() || SwitchesMode(*env_.settings, Setting::kShiftToggle) ||
                          SwitchesMode(*env_.settings, Setting::kCapsLockToggle));
  if (inEnglish) {
    return !shift && englishHintReplaceable_ && env_.settings->flag(Setting::kEnglishToZhuyin) &&
           (englishHintJapanese_ || HasToneKey(*composer_, ZhuyinAtEnd(*composer_, englishRun_, nullptr)));
  }
  return choosing_ || !composer_->isEmpty();
}

bool Controller::reconvertJapanese() {
  auto* kana = japaneseComposer();
  if (!kana || !personal_ || privateJapanese() || lastJapaneseText_.empty() || !client_.knowsTextBeforeCaret() ||
      !client_.textBeforeCaret().ends_with(lastJapaneseText_)) return false;
  JapaneseComposer::InsertKana(*kana, lastJapaneseKana_);
  if (kana->isEmpty() || kana->convertKanaForm(Key::kF6) != lastJapaneseKana_) {
    kana->clear();
    return false;
  }
  kana->beginConversion();
  auto span = kana->initialConversion();
  replacing_ = Utf16Length(lastJapaneseText_);
  if (recentText_.ends_with(lastJapaneseText_)) recentText_.resize(recentText_.size() - lastJapaneseText_.size());
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  openListAt(span.start, true, "", span.start + span.length);
  return true;
}

bool Controller::handleKanaForm(const KeyEvent& event) {
  JapaneseComposer* kana = japaneseComposer();
  if (kana && !choosing_ && event.key == Key::kTab && event.shift && !event.control && !kana->isEmpty()) {
    kana->flushPendingInput();
    auto completion = kanaForm_.empty() ? kana->correction() : std::string{};
    if (completion.empty()) completion = kana->nextCompletion(kanaForm_);
    if (!completion.empty()) {
      kanaForm_ = std::move(completion);
      hidePanel();
      client_.setComposition(Composition{kanaForm_, Utf16Length(kanaForm_)});
      return true;
    }
  }
  if (kana && kana->supportsKanaForm(event.key) && !kana->isEmpty()) {
    kana->flushPendingInput();
    choosing_ = false;
    kanaForm_ = kana->convertKanaForm(event.key);
    hidePanel();
    client_.setComposition(Composition{kanaForm_, Utf16Length(kanaForm_)});
    return true;
  }
  if (kanaForm_.empty()) return false;
  std::string text = std::exchange(kanaForm_, "");
  if (event.key == Key::kReturn) {
    insertText(text);
    rememberCommitted(text);
    composer_->clear();
    return true;
  }
  if (event.key != Key::kEscape) return false;  // the words again, for the key to act on
  refresh();
  return true;
}

std::optional<std::string> Controller::romajiKana(const std::string& keys) const {
  return JapaneseComposer::RomajiToKana(env_.lm, keys);
}

bool Controller::japaneseWords(const std::string& kana) {
  if (!loadJapanese(/*pairs=*/false)) return false;
  return JapaneseComposer::HasJapaneseWords(*env_.japanese, kana);
}

std::string Controller::japaneseText(const std::string& kana) const {
  // shortcut: before 日 is first switched to, without its word pairs (42 MB, read then), so the preview may rank
  // words otherwise than the composition Tab makes; read them here if that shows.
  return JapaneseComposer::ConvertKanaText(env_.japanese, env_.japaneseBigram, kana);
}

IComposer& Controller::mandarin() {
  // Its lookups and words follow what was learned: picks and forgetting in the choices, commits in the counts.
  const auto& choices = RomanizationOf(spec_.keyboardLayout) != Romanization::kNone ? env_.pinyinUserChoices
                                                                                     : env_.userChoices;
  std::pair<uint64_t, uint64_t> learned{choices ? choices->version() : 0, env_.personal ? env_.personal->version() : 0};
  if (std::exchange(mandarinLearned_, learned) != learned) dropMandarin();
  if (!mandarin_) {
    mandarin_ = makeMandarin();
    if (auto* zhuyin = dynamic_cast<ZhuyinComposer*>(mandarin_.get())) zhuyin->setScratch(true);
  }
  return *mandarin_;
}

void Controller::dropMandarin() {
  mandarin_.reset();
  mandarinWords_.clear();
}

bool Controller::offersJapanese() const {
  return env_.settings->get(Setting::kJapanese) == 1 && env_.settings->flag(Setting::kEnglishMode) &&
         RomanizationOf(spec_.keyboardLayout) == Romanization::kNone;
}

// The keys typed after the words sent, whose keys, tone digits and ' go; empty when they don't line up.
// 雙拼 (`paired`) takes two keys a syllable and keeps no letters of them to compare.

}  // namespace ProjectKey
