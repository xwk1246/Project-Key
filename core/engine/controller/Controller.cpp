#include "controller/Controller.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "common/TypingStats.h"
#include "common/PhraseFile.h"
#include "controller/PhraseIndex.h"
#include "controller/LearningStore.h"
#include "controller/Typing.h"
#include "engines/japanese/JapaneseComposer.h"
#include "engines/pinyin/PinyinComposer.h"
#include "engines/zhuyin/ZhuyinComposer.h"
#include "model/Punctuation.h"

namespace ProjectKey {

namespace {

// Require a full first syllable followed by one initial (she + d). Short English
// words such as "the" and "not" collide too often with looser abbreviations.
bool MatchesAbbreviatedWord(const IComposer& composer, const std::string& keys) {
  const auto& segments = composer.segments();
  if (keys.size() < 4 || segments.size() != 1 || segments.front().length != 2) return false;
  const auto first = composer.typedLetters(0);
  const auto last = composer.typedLetters(1);
  return last.size() == 1 && first + last == keys &&
         !Reading::WholeSyllables(Romanization::kHanyu, first).empty() &&
         !Reading::InitialsFor(Romanization::kHanyu, last).empty();
}

// How long a key that sends the composition waits for its background rerank, past which it sends the text as shown.
constexpr std::chrono::milliseconds kRefineJoinLimit{30};
// Hard ceiling for requireSettledRefine_ past kRefineJoinLimit, staying well below a front end's IPC timeout (2000 ms on Windows).
constexpr std::chrono::milliseconds kSettledRefineLimit{500};

// Keys that delete, cancel or move the cursor, sending nothing: they act on the composition as shown, and drop
// its background rerank rather than wait for it.
bool LeavesCompositionUnsent(const KeyEvent& event) {
  if (event.control || event.alt || event.win) return false;
  switch (event.key) {
    case Key::kBackspace:
    case Key::kForwardDelete:
    case Key::kEscape:
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd:
      return true;
    default:
      return false;
  }
}

// Keys that open the candidate list or move in it: startChoosingAt settles the rerank only if they open it.
bool MovesInCandidates(const KeyEvent& event) {
  if (event.control || event.alt || event.win) return false;
  return event.key == Key::kUp || event.key == Key::kDown || event.key == Key::kPageUp || event.key == Key::kPageDown;
}

// The layout Setting::kKeyboardLayout names; 大千 for a value it does not know.
const Formosa::Mandarin::BopomofoKeyboardLayout* KeyboardLayout(int value) {
  using Formosa::Mandarin::BopomofoKeyboardLayout;
  switch (value) {
    case 1: return BopomofoKeyboardLayout::ETenLayout();
    case 2: return BopomofoKeyboardLayout::HsuLayout();
    case 3: return BopomofoKeyboardLayout::ETen26Layout();
    case 4: return BopomofoKeyboardLayout::IBMLayout();
    default: return BopomofoKeyboardLayout::StandardLayout();
  }
}

std::string KeysAfter(const std::string& keys, const std::vector<std::string>& sent, bool paired) {
  size_t at = 0;
  for (const std::string& letters : sent) {
    size_t length = paired ? 2 : letters.size();
    if (length == 0 || at + length > keys.size() || (!paired && keys.compare(at, length, letters) != 0)) return {};
    at += length;
    while (at < keys.size() && (std::isdigit(static_cast<unsigned char>(keys[at])) || keys[at] == '\'')) at++;
  }
  return keys.substr(at);
}

}  // namespace

Controller::Controller(Environment& environment, Client& client, bool personal)
    : env_(environment),
      personal_(personal),
      output_(environment, client),
      client_(output_),
      dictation_(environment.dictation, client_) {
  makeComposer();
}

Controller::~Controller() { env_.refines->drop(refineGeneration_); }

bool Controller::privateJapanese() const {
  return JapaneseModeChosen(env_) && env_.settings->flag(Setting::kJapanesePrivate);
}

void Controller::setPersonalEnabled(bool enabled) {
  if (personal_ == enabled) return;
  env_.refines->drop(refineGeneration_);
  if (!enabled) endLookup();
  personal_ = enabled;
  if (!enabled) finishReview(false);
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  // Rebuild composer immediately on next empty state or pause persistent choices right away.
  if (composer_) {
    bool active = personal_ && !privateJapanese() && env_.settings->flag(Setting::kRememberChoices);
    auto choices = romanized() ? env_.pinyinUserChoices : env_.userChoices;
    composer_->setUserChoices(active ? choices : nullptr);
    if (composer_->isEmpty()) {
      composer_.reset();
      makeComposer();
    }
  }
}

void Controller::setFieldKind(FieldKind kind) {
  if (fieldKind_ == kind) return;
  if (kind != FieldKind::kNormal) {
    finishReview(false);
    endLookup();
    closeSymbolKeyboard();
    forgetEnglishRun();
    if (kind == FieldKind::kPassword) {
      dictation_.stop();
      dictated_.clear();
    }
    commit();
    clearTransientState();
    recentText_.clear();
  } else if (fieldRestoreEnglish_) {
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kEnglishMode)) env_.englishMode = true;
  }
  fieldKind_ = kind;
  fieldLatin_ = kind == FieldKind::kLatin;
}

void Controller::setProfile(Composer::Profile profile) {
  profile_ = profile;
  if (composer_) composer_->setProfile(profile_);
}

void Controller::makeComposer() {
  if (!composer_) replacing_ = 0;
  int keyboardLayout = KeyboardLayoutInUse(env_);
  bool single = RomanizationOf(keyboardLayout) == Romanization::kNone && env_.settings->flag(Setting::kBoBan);
  bool abbreviated = !single && env_.settings->flag(Setting::kAbbreviated);
  bool omitTones = !single && !abbreviated && RomanizationOf(keyboardLayout) == Romanization::kNone && env_.settings->flag(Setting::kOmitTones);
  bool fuzzy = env_.settings->flag(Setting::kFuzzySounds);
  bool rememberChoices = !privateJapanese() && env_.settings->flag(Setting::kRememberChoices);
  bool openWord = !single && env_.settings->get(Setting::kReturnAction) == 1;
  bool mixedInput = !single && env_.settings->flag(Setting::kMixedInput);
  bool zhuyinToEnglish = !single && (mixedInput || env_.settings->flag(Setting::kZhuyinToEnglish));
  bool englishPhraseFirst = zhuyinToEnglish && env_.settings->flag(Setting::kEnglishPhraseFirst);
  if (!ChineseOn(*env_.settings)) loadJapanese(/*pairs=*/true);  // 日 alone: what is typed from the start
  int japanese = JapaneseModeActive(env_) ? env_.settings->get(Setting::kJapanese) : 0;
  if (!env_.settings->flag(Setting::kFullWidthToggle)) env_.fullWidth = false;  // turned off while it was on
  ReloadUserPhrases(env_);
  ReloadLearning(env_);
  if (env_.lm) env_.lm->setJuche(env_.settings->flag(Setting::kJuche));  // a new composition looks dates up again
  // The composer keeps the words it looked up, so new user phrases need a new one.
  ComposerSpec next{personal_, abbreviated, omitTones, fuzzy, rememberChoices, openWord,
                    zhuyinToEnglish, englishPhraseFirst, mixedInput, single, keyboardLayout, japanese,
                    japanese && env_.settings->flag(Setting::kJapaneseTraditional),
                    env_.models, env_.userPhrasesVersion};
  if (composer_ && next == spec_) return;
  env_.refines->drop(refineGeneration_);  // a rerank shows its result in the composer it was made from
  spec_ = next;
  japanese_ = japanese;
  dropMandarin();
  if (japanese_) {  // its lexicon's words by themselves: the other models are Mandarin's, but for the user
    // model and choices, whose kana readings never meet Zhuyin's.
    // On the layout's keys, which trackZhuyin keeps for Tab to make 中 of.
    if (env_.userModel && !env_.japaneseUserModel) env_.japaneseUserModel = NewUserModel();
    composer_ = std::make_unique<JapaneseComposer>(env_.japanese, env_.lm, env_.japaneseBigram,
                                                   spec_.rememberChoices && personal_ ? env_.japaneseUserModel : nullptr,
                                                   japanese_, KeyboardLayout(spec_.keyboardLayout));
    japaneseComposer()->setTraditional(spec_.japaneseTraditional);
    if (env_.japaneseSentences) composer_->setSentenceModel(env_.japaneseSentences);
    if (spec_.rememberChoices && personal_) composer_->setUserChoices(env_.userChoices);
    return;
  }
  composer_ = makeMandarin();
  composer_->setOpenWord(spec_.openWord);
}

ZhuyinComposer* Controller::zhuyinComposer() const { return dynamic_cast<ZhuyinComposer*>(composer_.get()); }

PinyinComposer* Controller::pinyinComposer() const { return dynamic_cast<PinyinComposer*>(composer_.get()); }

JapaneseComposer* Controller::japaneseComposer() const { return dynamic_cast<JapaneseComposer*>(composer_.get()); }

void Controller::flushKana() {
  if (JapaneseComposer* kana = japaneseComposer()) kana->flushPendingInput();
}

std::unique_ptr<IComposer> Controller::makeMandarin() const {
  // An app that is not trusted with what was typed elsewhere neither reads nor teaches the choices either.
  bool learns = spec_.rememberChoices && personal_;
  Romanization rom = RomanizationOf(spec_.keyboardLayout);
  if (learns || rom != Romanization::kNone) EnsurePinyinLearning(env_);
  auto userModel = rom != Romanization::kNone ? env_.pinyinUserModel : env_.userModel;
  auto userChoices = rom != Romanization::kNone ? env_.pinyinUserChoices : env_.userChoices;
  std::unique_ptr<IComposer> composer;
  if (rom != Romanization::kNone) {
    composer = std::make_unique<PinyinComposer>(env_.lm, env_.bigram, learns ? userModel : nullptr,
                                                LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                                                env_.chars, LatticeDecoder::kCharWeight,
                                                learns ? env_.personal : nullptr, spec_.abbreviated, spec_.fuzzy, rom);
  } else {
    auto zhuyin = std::make_unique<ZhuyinComposer>(env_.lm, env_.bigram, learns ? userModel : nullptr,
                                                   LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                                                   env_.chars, LatticeDecoder::kCharWeight,
                                                   learns ? env_.personal : nullptr, spec_.abbreviated,
                                                   spec_.omitTones, spec_.fuzzy, KeyboardLayout(spec_.keyboardLayout));
    if (!spec_.boBan && spec_.mixedInput) {
      zhuyin->setMixedConfig(ZhuyinMixedConfig{env_.mixedWords, env_.isEnglish,
                                               spec_.zhuyinToEnglish, spec_.englishPhraseFirst,
                                               env_.isEnglishPrefix});
    }
    composer = std::move(zhuyin);
  }
  composer->setProfile(profile_);
  composer->setDeferredRerank(deferRerank_);
  composer->setRerankOpen(deferRerank_ && env_.refines->background());
  if (learns && userChoices) composer->setUserChoices(userChoices);
  if (env_.sentences) composer->setSentenceModel(env_.sentences);
  if (env_.bidirectional) composer->setBidirectionalModel(env_.bidirectional);
  return composer;
}

void Controller::learn(const std::string& committed) {
  if (!spec_.rememberChoices || !personal_ || !env_.personal || japanese_) return;  // the personal model is Mandarin's
  env_.refines->cancel();
  env_.personal->learn(committed);
  env_.personalDirty = true;
  SavePersonal(env_, /*force=*/false);
}

bool Controller::canReviewCommit() const {
  return personal_ && !japanese_ && !romanized() && !boBan() && !WritesSimplified(env_) && !lookup_ &&
      !composer_->isEmpty() && CurrentMode(env_) == InputMode::kChinese;
}

bool Controller::handleReviewableCommit(const KeyEvent& event) {
  captureReview_ = (event.key == Key::kReturn || event.key == Key::kTab) && !choosing_ && !event.control &&
      !event.alt && !event.win && canReviewCommit();
  bool handled = handleKey(event);
  captureReview_ = false;
  return handled;
}

void Controller::chooseReviewableCommit(int index) {
  captureReview_ = canReviewCommit();
  chooseAndCommit(index);
  captureReview_ = false;
}

std::string Controller::reviewText() const {
  return review_ ? review_->sent() : std::string{};
}

void Controller::finishReview(bool applied) {
  if (!review_) return;
  auto review = std::move(*review_);
  review_.reset();
  if (review.showing()) client_.hidePanel();
  auto result = std::move(review).finish(applied);
  if (result.corrected) {
    recentText_ = std::move(result.previous);
    rememberCommitted(*result.corrected);
  }
  learn(result.learningText);
}

bool Controller::reviewKey(const KeyEvent& event, std::string& replacement) {
  replacement.clear();
  if (!review_ || japanese_ || romanized() || boBan() || !personal_ || isComposing() || choosing_ || symbolKeyboard_ ||
      CurrentMode(env_) != InputMode::kChinese || WritesSimplified(env_) ||
      (event.control && !review_->showing()) || event.alt || event.win ||
      (!review_->showing() && review_->expired(CommitReview::Clock::now())))
    return false;
  shiftAlone_ = false;
  auto lookup = [this](const std::string& reading) { return env_.lm->getUnigrams(reading); };
  switch (review_->handle(event, lookup)) {
    case CommitReview::Action::Cancel:
      finishReview(false);
      return true;
    case CommitReview::Action::Confirm:
      replacement = review_->replacement();
      return true;
    case CommitReview::Action::Ignore: return true;
    case CommitReview::Action::PassThrough: return false;
    case CommitReview::Action::Update:
      client_.showPanel(review_->panel());
      return true;
  }
  return false;
}

bool Controller::trySendReviewable(const std::string& text, const std::vector<Segment>& segments) {
  if (!captureReview_ || segments.empty() || segments.size() > 64 || composer_->readingCount() > 64 ||
      !pendingLearn_.empty() || text.size() > 1024 || composer_->hasPendingReading() || text != composer_->text())
    return false;

  const auto captured = CommitReview::Clock::now();
  size_t bytes = 0;
  for (const auto& segment : segments) bytes += segment.reading.size() + segment.text.size();
  if (bytes > 4096) return false;

  // The host can reset or deactivate synchronously in insertText. Transfer learning
  // to the review and retire the composition first. Keep the outgoing text alive
  // independently of both objects, since the callback can clear them.
  const auto sent = composedText(text);
  // A key kept only as the spacing boundary is no context for the corrected text either (rememberCommitted).
  review_.emplace(text, sent, boundaryOnly_ ? std::string{} : recentText_, segments, captured);
  composer_->clear();
  rememberCommitted(sent);  // A reset during insertion must leave the history empty.
  insertText(sent);
  return true;
}

std::string Controller::composedText(const std::string& text) const {
  return !japanese_ && env_.settings->flag(Setting::kCjkSpacing) ? CjkSpaced(text, recentText_) : text;
}

void Controller::sendComposed(const std::string& text) {
  const auto sent = composedText(text);
  insertText(sent);
  rememberCommitted(sent);
}

void Controller::rememberCommitted(const std::string& text) {
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  if (auto* kana = japaneseComposer(); kana && personal_ && !privateJapanese() && !kana->isEmpty() && text == kana->text() &&
      kana->readingCount() <= 64 && std::none_of(kana->segments().begin(), kana->segments().end(),
          [](const Segment& s) { return s.reading.starts_with('_'); })) {
    // Surrounding text APIs differ on UTF-16 units versus code points.
    auto count = CharModel::CodePoints(text).size();
    if (count == Utf16Length(text)) {
      lastJapaneseText_ = text;
      lastJapaneseKana_ = kana->convertKanaForm(Key::kF6);
    }
  }
  constexpr size_t kMaxRecentBytes = 96;
  // A key kept only as the spacing boundary has done its part once text follows: left before the text, it
  // would be context to the sentence model and change what is converted next.
  if (!text.empty() && std::exchange(boundaryOnly_, false) && recentText_.size() == 1) recentText_.clear();
  recentText_ += text;
  if (recentText_.size() <= kMaxRecentBytes) return;
  size_t cut = recentText_.size() - kMaxRecentBytes;
  while (cut < recentText_.size() && (static_cast<unsigned char>(recentText_[cut]) & 0xC0) == 0x80) cut++;
  recentText_.erase(0, cut);
}

// Without surrounding text, keep just the last printable ASCII key that typed itself as the spacing
// boundary. The callers clear recentText_ first, so navigation and editing keys invalidate it.
void Controller::rememberTypedKey(const KeyEvent& event) {
  if (event.key != Key::kCharacter || event.control || client_.knowsTextBeforeCaret() ||
      !env_.settings->flag(Setting::kCjkSpacing)) {
    return;
  }
  char c = SingleCharacter(event);
  if (c < '!' || c > '~') return;
  recentText_.assign(1, c);
  boundaryOnly_ = !env_.englishMode;
}

void Controller::clearTransientState() {
  closeCorrection();
  endLookup();
  symbolKeyboard_.reset();
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  shiftAlone_ = false;
  roman_ = {};
  zhuyinKeys_.clear();
  zhuyinEdited_ = false;
  backToEnglish_ = false;
  capital_ = 0;
  thisKey_ = NumberKey::kNone;
  replacing_ = 0;
  selectAnchor_.reset();
  kanaForm_.clear();
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  undoPath_.clear();
  pendingLearn_.clear();
}

void Controller::deactivate() {
  finishReview(false);
  forgetEnglishRun();
  dictation_.interrupt();
  commit();  // learns the text, so it is saved after
  if (game_.chatting()) endChat(/*wrongKey=*/false);
  if (fieldRestoreEnglish_) {
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kEnglishMode)) env_.englishMode = true;
  }
  clearTransientState();
  recentText_.clear();
  if (env_.typingStats) env_.typingStats->flush(true);
  SavePersonal(env_, /*force=*/true);
  SaveUserChoices(env_, /*force=*/true);
}

void Controller::reset() {
  finishReview(false);
  if (env_.typingStats) env_.typingStats->flush(true);
  forgetEnglishRun();
  dictation_.interrupt();
  dropRefine();
  composer_->clear();
  choosing_ = false;
  clearTransientState();
  recentText_.clear();
  hidePanel();
  flushDictation();
}

// MARK: Proof preview setting

// While choosing, the candidate window's own setting applies; otherwise the bubble's.

void Controller::dictationKey(bool down, std::chrono::steady_clock::time_point now) {
  shiftAlone_ = false;
  if (fieldKind_ == FieldKind::kPassword) return;
  dictation_.key(down, now);
}

void Controller::dictationUnavailable(bool loading) {
  shiftAlone_ = false;
  if (fieldKind_ == FieldKind::kPassword) return;
  dictation_.unavailable(loading);
}

void Controller::dictationTick(float level, std::chrono::steady_clock::time_point now) { dictation_.tick(level, now); }

bool Controller::previewsDictation() const {
  const DictationState& dictation = env_.dictation;
  return (dictation.phase == DictationState::kHolding || dictation.phase == DictationState::kHandsFree) && dictation.previews &&
         !isComposing() && !choosing_ && !reviewing() && !symbolKeyboard_ && !env_.settings->flag(Setting::kInputWindow);
}

void Controller::previewDictation(const std::string& text) {
  if (previewsDictation()) dictation_.preview(text);
}

bool Controller::dictationPreviewEnded() {
  if (dictation_.endPreview()) env_.dictation.previews = false;
  return !env_.dictation.previews && !isComposing() && !choosing_ && !reviewing();
}

void Controller::insertDictation(const std::string& text) {
  if (fieldKind_ == FieldKind::kPassword) {
    dictation_.stop();
    dictated_.clear();
    return;
  }
  std::string said = dictation_.finish(text);
  if (said.empty()) return;
  dictated_ += said;
  flushDictation();
}

void Controller::dictationFailed() { dictation_.failed(); }

void Controller::flushDictation() {
  if (fieldKind_ == FieldKind::kPassword) {
    dictated_.clear();
    return;
  }
  if (dictated_.empty() || !composer_->isEmpty() || choosing_) return;
  std::string text = std::exchange(dictated_, {});
  client_.insertText(text);
  rememberCommitted(text);
  learn(text);
}

TypingStats* Controller::stats() {
  if (!personal_ || privateJapanese() || env_.userPhrasesPath.empty() || !env_.settings->flag(Setting::kTypingStats)) return nullptr;
  if (!env_.typingStats) {
    auto folder = Path(env_.userPhrasesPath).parent_path();
    if (folder.empty()) return nullptr;
    env_.typingStats = std::make_shared<TypingStats>(Utf8(folder / TypingStats::kFile));
  }
  return env_.typingStats.get();
}

void Controller::insertText(const std::string& text) {
  client_.insertText(text);
  if (auto* counts = stats()) {
    size_t count = std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
    counts->commit(count, TypingStats::localDay());
  }
}

bool Controller::resumeZhuyin(const std::string& initial, char next, bool replaceInitial) {
  if (game_.suspended() || isComposing() || choosing_ || englishMode() || !zhuyinComposer() || !composer_->isReadingKey(next)) return false;
  const auto* layout = KeyboardLayout(spec_.keyboardLayout);
  auto first = layout->keySequenceFromSyllable(Formosa::Mandarin::BopomofoSyllable::FromComposedString(initial));
  if (first.size() != 1 || layout->syllableFromKeySequence(first).composedString() != initial) return false;
  auto joined = layout->syllableFromKeySequence(first + next);
  if (layout->keySequenceFromSyllable(joined) != first + next ||
      !joined.composedString().starts_with(initial)) return false;
  if (composer_->typeReadingKey(first.front(), boBan()) != Composer::KeyResult::kHandled) return false;
  replacing_ = replaceInitial ? 1 : 0;
  return true;
}

bool Controller::handleKey(const KeyEvent& event) {
  if (review_) finishReview(false);
  if (fieldKind_ == FieldKind::kPassword) {
    shiftAlone_ = false;
    return false;
  }
  // Escape takes back a composition or a row first, then dictation (including in Latin fields).
  if (event.key == Key::kEscape && !event.control && !event.alt && !event.win && composer_->isEmpty() && !symbolKeyboard_ &&
      dictation_.escape(std::chrono::steady_clock::now())) {
    shiftAlone_ = false;
    return true;
  }
  if (fieldLatin_) {
    shiftAlone_ = false;
    dictation_.interrupt();
    forgetEnglishRun();
    recentText_.clear();
    env_.capsLock = event.capsLock;
    if (!event.control && !event.alt && !event.win && !event.dead) {
      std::string lowered = Lowercase(event.characters);
      if (event.capsLock && !event.shift && lowered != event.characters &&
          SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
        insertText(lowered);
        return true;
      }
    }
    return false;
  }
  if (game_.chatting() && game_.leftChat(client_.pointerHidden())) endChat(/*wrongKey=*/false);
  if (game_.suspended()) {
    shiftAlone_ = false;
    const auto now = GameMode::Clock::now();
    const bool pointerHidden = client_.pointerHidden();
    const bool opened = game_.openedChat(event, pointerHidden);  // and this key is the first typed in it
    if (opened || game_.opensChat(event, pointerHidden, now)) startChat(/*byKey=*/true, now);
    if (!opened) return false;
  }
  if (event.physicalKey && !event.repeat) {
    if (auto* counts = stats()) {
      counts->resume();
      int limit = env_.settings->get(Setting::kSwitchLife);
      auto reminder = counts->press(event.physicalKey, std::max(0, limit), TypingStats::localDay(),
                                    env_.settings->get(Setting::kStatsShape), env_.settings->get(Setting::kStatsLegends));
      counts->flush(!reminder.empty());  // before the client runs: ClearChoices may free counts
      if (!reminder.empty()) client_.showIndicator(reminder);
    }
  }
  // A key ends a run of Shift taps, and the mode it is typed in is the one the next tap leaves.
  env_.shiftWalk.reset();
  if (InputMode now = CurrentMode(env_); now != env_.typedIn) env_.typedBefore = std::exchange(env_.typedIn, now);
  lastKey_ = std::exchange(thisKey_, NumberKey::kNone);
  keyDeadline_ = std::chrono::steady_clock::now() + kRefineJoinLimit;
  bool handled = handleKeyEvent(event);
  keyDeadline_.reset();
  // Sent or dropped, the composition Tab made of English gives way to 英 (Setting::kTabSwitchesMode).
  if (backToEnglish_ && composer_->isEmpty()) setMode(InputMode::kEnglish);
  flushDictation();
  if (!handled && game_.chatting() && GameMode::ClosesChat(event)) endChat(/*wrongKey=*/false);
  return handled;
}

void Controller::setDeferredRerank(bool deferred) {
  deferRerank_ = deferred;
  composer_->setDeferredRerank(deferred);
  composer_->setRerankOpen(deferred && env_.refines->background());
}

// Pinyin reranks synchronously, even with a background coordinator. A new word
// boundary can change the Space/Tab decision without changing the sentence text.
bool Controller::refineComposer() {
  const bool checkWord = composer_->refinePending() && roman_.known && !roman_.literal &&
                         spec_.abbreviated && RomanizationOf(spec_.keyboardLayout) == Romanization::kHanyu;
  const bool wasWord = checkWord && MatchesAbbreviatedWord(*composer_, roman_.keys);
  const bool changed = composer_->refine();
  if (checkWord && wasWord != MatchesAbbreviatedWord(*composer_, roman_.keys)) {
    updateRomanOffers();
    return true;
  }
  return changed;
}

void Controller::refine(bool synchronous) {
  // Not under an open candidate list, whose words are those of the text as it stands.
  if (choosing_) return;
  if (!synchronous && env_.refines->background() && (refining() || submitRefine())) return;
  if (synchronous && env_.refines->background()) {
    dropRefine();  // A legacy client must not cancel another connection.
    env_.refines->waitOwner(this);  // Only wait if this controller's own refiner is still running on the worker.
  }
  const bool pending = composer_->refinePending();
  const std::vector<Segment> shown = composer_->segments();
  if (refineComposer() || pending) showRefined(shown);
}

// Drawn again only where the rerank changes it: with the segments as they were, at most the row of guesses,
// which is ranked anew.
void Controller::showRefined(const std::vector<Segment>& shown) {
  sameComposition_ = composer_->segments() == shown;
  if (!sameComposition_ || rowSegment_) refresh();
  sameComposition_ = false;
}

bool Controller::submitRefine() {
  IComposer::RefineJob job = composer_->refineJob();
  if (!job) return false;
  refineGeneration_ = env_.refines->submit(
      std::move(job), [this](RefineCoordinator::Apply apply) { onRefineReady(std::move(apply)); }, incrementalRefine_, this);
  return true;
}

void Controller::onRefineReady(RefineCoordinator::Apply apply) {
  refineGeneration_ = 0;
  // As in refine(), and not once the composition is gone. The composer shows nothing if it changed meanwhile.
  if (choosing_ || composer_->isEmpty()) return;
  const std::vector<Segment> shown = composer_->segments();
  apply();
  showRefined(shown);
}

// In the background, the rerank waits kRefineJoinLimit at most, and the text goes as shown if it is not done;
// either way no result of it shows after. A key's waits share that limit: Enter settles as it arrives and again
// as it commits.
bool Controller::settleRefine() {
  if (!env_.refines->background()) return refineComposer();
  if (env_.refines->current(refineGeneration_) || submitRefine()) {
    const uint64_t generation = std::exchange(refineGeneration_, 0);
    const auto now = std::chrono::steady_clock::now();
    const auto limit = keyDeadline_ ? std::max(*keyDeadline_, now) - now : std::chrono::steady_clock::duration(kRefineJoinLimit);
    if (RefineCoordinator::Apply apply = env_.refines->join(generation, limit, !requireSettledRefine_)) return apply();
    if (requireSettledRefine_) {
      // Keep the valid result past kRefineJoinLimit instead of decoding the same sentence twice,
      // while staying well within a front end's IPC reply deadline.
      if (auto apply = env_.refines->join(generation, kSettledRefineLimit)) return apply();
      if (!env_.refines->current(generation)) {
        env_.refines->waitOwner(this);
        return refineComposer();
      }
    }
    env_.refines->drop(generation);
    return false;
  }
  env_.refines->waitOwner(this);
  return refineComposer();  // nothing to rerank, or a composer that reranks only in refine()
}

void Controller::endLookup() {
  if (!lookup_) return;
  lookup_.reset();
  client_.setComposition(Composition{});
}

void Controller::openSymbolKeyboard() {
  ReloadSymbolTable(env_);
  dropSymbolList();
  choosing_ = false;
  symbolKeyboard_.emplace(env_.symbolTable);
  showSymbolKeyboard();
  if (env_.symbolTable && !env_.symbolTable->problem.empty() &&
      symbolTableProblemVersion_ != env_.symbolTableVersion) {
    symbolTableProblemVersion_ = env_.symbolTableVersion;
    client_.showIndicator(env_.symbolTable->problem);
  }
}

void Controller::closeSymbolKeyboard() {
  if (!symbolKeyboard_) return;
  symbolKeyboard_.reset();
  if (!composer_->isEmpty()) refresh();
  else hidePanel();
}

void Controller::applySymbolKeyboardAction(SymbolKeyboardController::Action action, const std::string& committed) {
  switch (action) {
    case SymbolKeyboardController::Action::Update:
      showSymbolKeyboard();
      return;
    case SymbolKeyboardController::Action::Beep:
      client_.beep();
      return;
    case SymbolKeyboardController::Action::Close:
      closeSymbolKeyboard();
      return;
    case SymbolKeyboardController::Action::Commit:
    case SymbolKeyboardController::Action::CommitAndStay: {
      const bool stay = action == SymbolKeyboardController::Action::CommitAndStay;
      if (composer_->isEmpty()) {
        if (!stay) {
          symbolKeyboard_.reset();
          hidePanel();
        }
        insertText(committed);
        rememberCommitted(committed);
        if (stay) showSymbolKeyboard();
      } else {
        auto insertSymbolLiteral = [&]() -> bool {
          if (committed.empty()) return false;
          if (composer_->insertLiteral(committed)) return true;
          // Lexicon::IsLiteral only accepts '-' as a standalone atom; split around '-'.
          size_t inserted = 0;
          for (size_t pos = 0; pos < committed.size();) {
            std::string part;
            if (committed[pos] == '-') {
              part = "-";
              ++pos;
            } else {
              size_t dash = committed.find('-', pos);
              size_t end = dash == std::string::npos ? committed.size() : dash;
              part = committed.substr(pos, end - pos);
              pos = end;
            }
            if (!composer_->insertLiteral(part)) {
              while (inserted-- > 0) composer_->backspace();
              return false;
            }
            ++inserted;
          }
          return inserted > 0;
        };
        if (!insertSymbolLiteral()) {
          client_.beep();
          return;
        }
        if (!stay) symbolKeyboard_.reset();
        zhuyinEdited_ = true;
        roman_ = {};
        refresh();
      }
      return;
    }
    case SymbolKeyboardController::Action::PassThrough:
      closeSymbolKeyboard();
      return;
  }
}

bool Controller::symbolKeyboardKey(const KeyEvent& event) {
  if (!symbolKeyboard_) return false;
  std::string committed;
  auto action = symbolKeyboard_->handle(event, committed);
  if (action == SymbolKeyboardController::Action::PassThrough) {
    closeSymbolKeyboard();
    return false;
  }
  applySymbolKeyboardAction(action, committed);
  return true;
}

void Controller::clickSymbolTab(int tab) {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->clickTab(tab), {});
}

void Controller::clickSymbolSlot(int slot) {
  if (!symbolKeyboard_) return;
  std::string committed;
  auto action = symbolKeyboard_->clickSlot(slot, committed);
  applySymbolKeyboardAction(action, committed);
}

void Controller::toggleSymbolPin() {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->togglePin(), {});
}

void Controller::nextSymbolTab(bool backwards) {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->nextTab(backwards), {});
}

void Controller::confirmSymbolSelection() {
  if (!symbolKeyboard_) return;
  std::string committed;
  auto action = symbolKeyboard_->confirmSelected(committed);
  applySymbolKeyboardAction(action, committed);
}

bool Controller::lookupKey(const KeyEvent& event) {
  if (!lookup_) {
    auto text = ReadWholeFile(env_.userPhrasesPath);
    auto index = BuildPhraseIndex(text);
    if (index.empty()) return false;
    lookup_.emplace(std::move(index));
    hidePanel();
  } else {
    switch (lookup_->handle(event)) {
      case PhraseLookup::Action::Cancel:
        endLookup();
        return true;
      case PhraseLookup::Action::PassThrough:
        endLookup();
        return false;
      case PhraseLookup::Action::Commit: {
        auto word = lookup_->selected();
        endLookup();
        insertText(word);
        rememberCommitted(word);
        return true;
      }
      case PhraseLookup::Action::NoMatch:
        client_.beep();
        break;
      case PhraseLookup::Action::Update:
        break;
    }
  }
  auto marked = lookup_->markedText();
  Composition shown;
  shown.text = marked;
  shown.caret = Utf16Length(marked);
  client_.setComposition(shown);
  return true;
}

// Let ordinary Zhuyin reading keys and non-ASCII literals keep typing without stalling on a deferred sentence rerank.
bool Controller::defersRefine(const KeyEvent& event) const {
  if (choosing_ || env_.englishMode || japanese_ || romanized() || composer_->isEmpty() ||
      !corrections_.empty() || event.control || event.alt || event.win || event.numpad || event.dead) {
    return false;
  }
  if (event.key == Key::kSpace) return !event.shift && composer_->hasPendingReading();
  if (event.key != Key::kCharacter) return false;
  char c = SingleCharacter(event);
  if (c < 0x20 || c > 0x7e) return !event.emojiList;  // Non-ASCII characters (e.g. ü) insert into the composition without committing.
  return (!event.shift || !std::isalpha(static_cast<unsigned char>(c))) && !digitsPick() && composer_->isReadingKey(c);
}

void Controller::settleBeforeKey(const KeyEvent& event) {
  const bool commitsDirectly = !choosing_ && !selectAnchor_ && corrections_.empty() &&
                               !event.control && !event.alt && !event.win &&
                               (event.key == Key::kReturn || (event.key == Key::kTab && !event.shift));
  if (!env_.refines->background()) {
    if (!defersRefine(event)) {
      if (commitsDirectly) refineComposer();
      else refine();  // what the front end has not asked for yet: the key acts on the text as the sentence model has it
    }
  } else if (defersRefine(event) || LeavesCompositionUnsent(event)) {
    env_.refines->drop(refineGeneration_);  // its rerank is of the text before the key
  } else if (choosing_) {
    env_.refines->drop(refineGeneration_);
  } else if (!MovesInCandidates(event)) {
    if (settleRefine() && !commitsDirectly) refresh();
  }
}

void Controller::prepareComposer() {
  roman_ = {};
  // Before the composer is made, which is 中's again if 日 is left here.
  syncEnglishMode();
  // With both switches turned off, there is no way back to 中, but from 英 with the system's.
  InputMode now = CurrentMode(env_);
  if (now != InputMode::kChinese && !(now == InputMode::kEnglish && env_.systemSwitch) &&
      !SwitchesMode(*env_.settings, Setting::kShiftToggle) && !SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
    env_.englishMode = env_.japaneseMode = false;
  }
  uint64_t loaded = env_.userPhrasesVersion;
  makeComposer();
  // The files were just edited: a line they hold to no effect is said once, in the proof row.
  if (env_.userPhrasesVersion != loaded) notice_ = env_.lm->userPhrasesProblem();
}

bool Controller::normalizeKey(KeyEvent& event) {
  // With Caps Lock the switch, the lock it leaves on does not capitalize; and in 中 a lock left on
  // never does, so Caps Lock alone never turns 中 into English. The key acts as its lowercase
  // letter (Shift still capitalizes), including German Ä Ö Ü.
  env_.capsLock = event.capsLock;
  std::string lowered = Lowercase(event.characters);
  bool capsLetter = event.capsLock && !event.shift && lowered != event.characters &&
                    (!env_.englishMode || SwitchesMode(*env_.settings, Setting::kCapsLockToggle));
  if (capsLetter) {
    event.capsLock = false;
    event.characters = lowered;
  }
  // 全拼 types ü as v, which a keyboard with an ü key types with it too, within a syllable (lü: 綠).
  if (romanized() && RomanizationOf(spec_.keyboardLayout) < Romanization::kMicrosoft && event.characters == "ü" &&
      composer_->hasPendingReading() && composer_->isReadingKey('v')) {
    event.characters = "v";
  }
  // The Shift a layout takes for a digit or a mark, as AZERTY's tones and German's ', is part of the character.
  if (char c = SingleCharacter(event); event.key == Key::kCharacter && c >= 0x20 && !std::isalpha(c) && !event.control &&
                                       !event.alt && !event.win) {
    event.shift = false;
  }
  return capsLetter;
}

bool Controller::handleKeyEvent(const KeyEvent& original) {
  if (!env_.lm) return false;  // no dictionary loaded, even the bundled one: the keys go to the app
  // On German/European layouts ; requires Shift (Shift+,), so Ctrl+; arrives as Ctrl+Shift+; on both
  // initial press (physicalKey 51) and key repeat (physicalKey 0). US Ctrl+Shift+; normally reports ":"
  // across Windows, macOS, and Linux, or ";" from physical key 39 when a platform leaves Shift out under
  // Control. Requiring ":" or physicalKey 39 keeps US lookup working without hijacking German Ctrl+;.
  const bool lookupShortcut =
      original.control && original.shift && !original.alt && !original.win &&
      (original.characters == ":" || (original.characters == ";" && original.physicalKey == 39));
  const bool lookupOpen = lookup_.has_value();
  // Pressed again before anything is looked up, or with no phrases to look up, the shortcut is the key it is
  // without the lookup: ： with Ctrl's punctuation.
  if (lookupOpen && lookup_->empty() && lookupShortcut) {
    endLookup();
  } else if (lookupOpen || (lookupShortcut && personal_ && CurrentMode(env_) == InputMode::kChinese && composer_->isEmpty() &&
                            !choosing_ && !symbolKeyboard_ && !env_.userPhrasesPath.empty())) {
    shiftAlone_ = false;
    dictation_.interrupt();
    const bool handled = lookupKey(original);
    if (handled || lookupOpen) return handled;
  }
  if (symbolKeyboard_) {
    shiftAlone_ = false;
    dictation_.interrupt();
    if (symbolKeyboardKey(original)) return true;
  }
  settleBeforeKey(original);
  KeyEvent event = original;
  shiftAlone_ = false;
  dictation_.interrupt();
  typed_ = false;
  if (!choosing_) {
    notice_.clear();
    toast_.clear();
    toastHintShown_ = false;
  }
  if ((!corrections_.empty() || (choosing_ && event.shift && event.key == Key::kReturn)) &&
      handleCorrection(event)) return true;
  if (composer_->isEmpty()) prepareComposer();
  if (event.key == Key::kBackspace && event.shift && !event.control && !event.alt && !event.win &&
      composer_->isEmpty() && reconvertJapanese()) return true;
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  const char deadAscii = event.dead ? SingleCharacter(event) : 0;
  // A dead key types nothing itself; only the system's layout can join it to the next key, in the app.
  // In Chinese mode, dead `, ^, and ~ (German Shift+´, ^, macOS ⌥N) open the symbol/emoji lists or
  // type their punctuation mark. In Japanese Romaji/Zhuyin modes (1/2), only ~ has a mapping (〜 /
  // emoji); in JIS Kana (3), ~ maps to ろ, so all dead keys stay dead there.
  const bool deadSymbol = event.dead && !env_.englishMode && !event.control && !event.alt && !event.win &&
                          ((deadAscii == '~' && japanese_ != 3) || (!japanese_ && (deadAscii == '`' || deadAscii == '^')));
  if (event.dead && !deadSymbol) {
    forgetEnglishRun();
    commit();
    recentText_.clear();
    return false;
  }
  if (deadSymbol) event.dead = false;
  const bool capsLetter = normalizeKey(event);

  if (event.emojiList && !env_.englishMode && !choosing_ && !composer_->hasPendingReading() && openSymbolList("_emoji_groups_alone")) {
    return true;
  }
  // Ctrl 輸入標點: it goes on as Shift's punctuation does, the Ctrl in the event keeping the key from typing Zhuyin.
  bool controlPunctuation = event.control && !event.alt && !event.win && CurrentMode(env_) == InputMode::kChinese &&
                            env_.settings->flag(Setting::kControlPunctuation) &&
                            composer_->hasPunctuation(SingleCharacter(event), /*control=*/true);
  bool choosingAltForget = choosing_ && event.alt && !event.control && !event.win && event.key == Key::kBackspace;
  if ((event.control || event.alt || event.win) && !controlPunctuation && !choosingAltForget) {
    forgetEnglishRun();
    bool proofToggle = event.control && event.shift && event.isP;
    if (proofToggle && !composer_->isEmpty()) {
      if (!romanized()) toggleProof();
      refresh();
      return true;
    }
    commit();  // let the shortcut act on committed text
    recentText_.clear();
    return false;
  }
  if (event.key == Key::kSpace && event.shift && !(japanese_ && choosing_) && env_.settings->flag(Setting::kFullWidthToggle)) {
    toggleFullWidth();
    return true;
  }
  if (env_.englishMode) return typeEnglish(event, capsLetter);
  const bool plainTab = event.key == Key::kTab && !event.shift;
  if (plainTab && convertComposition()) return true;
  // Accept the highlighted word before tracking the next Zhuyin syllable. Numbered
  // choices take priority over the same keys on the phonetic layout.
  if (choosing_ && boBan() && symbolReading_.empty() && event.key == Key::kCharacter && !event.shift && !event.control &&
      !event.numpad) {
    char c = SingleCharacter(event);
    if (c && selectionKey(event) < 0 && composer_->isReadingKey(c) && !composer_->isToneKey(c)) {
      pick(selection_);
    }
  }
  if (!romanized()) trackZhuyin(event);
  if (handleKanaForm(event)) return true;
  // The app's text wins where its quotes are not those last sent, as after it was cleared. Only here: Windows TSF
  // and Fcitx5 show the text as it was before the key, and none while a composition is open.
  if (romanized() && composer_->isEmpty() && event.key == Key::kCharacter && !event.control && client_.knowsTextBeforeCaret()) {
    std::string before = client_.textBeforeCaret();
    if (Punctuation::LeavesQuoteOpen(before) != Punctuation::LeavesQuoteOpen(recentText_)) recentText_ = std::move(before);
  }
  bool handled = choosing_ ? handleChoosing(event) : handleComposing(event);
  if (!handled) {
    recentText_.clear();
    rememberTypedKey(event);
  }
  return handled;
}

// MARK: English typed as Zhuyin

bool Controller::romanCandidate(int index) const {
  if (!symbolReading_.empty() || roman_.offers.empty()) return false;
  std::optional<Segment> segment = activeSegment();
  return segment && offersAt(*segment) &&
         std::find(roman_.offers.begin(), roman_.offers.end(), candidates_[index]) != roman_.offers.end();
}

bool Controller::offersAt(const Segment& segment) const {
  return romanized() && !roman_.offers.empty() && segment.start == 0;
}

void Controller::updateRomanOffers() {
  roman_.offers.clear();
  roman_.preferred = roman_.known = roman_.tabOnly = false;
  const auto& keys = roman_.keys;
  std::string lower = Lowercase(keys);
  if (keys.empty()) return;
  if (lower.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos) {
    if (roman_.literal) {
      roman_.offers.push_back(keys);
      roman_.preferred = true;
    }
    return;
  }
  if (keys.size() == 1 && !roman_.literal) return;
  if (!spec_.mixedInput && !roman_.literal) return;
  static const MixedWords defaults;
  const MixedWords& words = env_.mixedWords ? *env_.mixedWords : defaults;
  bool mixed = false;
  bool whole = false;
  if (keys.size() <= 64) {
    whole = !roman_.literal && composer_->isSyllableKeys(lower);
    roman_.offers = words.pinyinMatches(RomanizationOf(spec_.keyboardLayout), lower);
    mixed = !roman_.offers.empty();
    if (auto name = words.officialCase(lower)) roman_.offers.push_back(*name);
    // Keep common words available on systems without a spelling service.
    static constexpr std::string_view common[] = {
        "hello", "world", "test", "can", "english", "thanks", "good", "morning", "please", "sorry", "yes", "no",
        "computer", "email", "project", "key", "code", "open", "file", "input", "method", "keyboard", "git"};
    // Only split at real segment boundaries. Never ask the system spell checker about every suffix.
    if (roman_.offers.empty() && !roman_.literal && !whole) {
      std::string prefix, typed;
      for (const auto& segment : composer_->segments()) {
        prefix += segment.text;
        for (size_t i = segment.start; i < segment.start + segment.length; ++i) typed += composer_->typedLetters(i);
        if (typed.empty() || !lower.starts_with(typed) || typed.size() + 4 > lower.size()) break;
        std::string tail = lower.substr(typed.size());
        auto brand = words.officialCase(tail);
        if (brand || std::find(std::begin(common), std::end(common), tail) != std::end(common)) {
          roman_.offers.push_back(prefix + brand.value_or(tail));
          mixed = true;
          break;
        }
      }
    }
    bool builtIn = !roman_.offers.empty() || std::find(std::begin(common), std::end(common), lower) != std::end(common);
    roman_.known = builtIn || (env_.isEnglish && env_.isEnglish(lower));
    roman_.tabOnly = !builtIn && roman_.known && !whole && !roman_.literal && keys == lower &&
                     spec_.abbreviated && RomanizationOf(spec_.keyboardLayout) == Romanization::kHanyu &&
                     MatchesAbbreviatedWord(*composer_, lower);
  }
  bool explicitCase = keys != lower;
  std::erase(roman_.offers, keys);
  if (explicitCase) roman_.offers.insert(roman_.offers.begin(), keys);
  else roman_.offers.push_back(keys);
  roman_.preferred = roman_.literal || explicitCase || mixed || (roman_.known && !whole && !roman_.tabOnly);
  if (!explicitCase && roman_.known && personal_ && spec_.rememberChoices && env_.userChoices) {
    double best = 0;
    for (auto it = roman_.offers.begin(); it != roman_.offers.end(); ++it) {
      double score = env_.userChoices->boost("", "", "latin:" + lower, *it);
      if (score > best) {
        best = score;
        std::rotate(roman_.offers.begin(), it, it + 1);
        roman_.preferred = true;
        roman_.tabOnly = false;
      }
    }
  }
}

void Controller::sendRoman(std::string word, bool learn) {
  if (learn && roman_.known && personal_ && spec_.rememberChoices && env_.userChoices) {
    env_.refines->cancelAndWait();
    env_.userChoices->observe("", "", "latin:" + Lowercase(roman_.keys), word, roman_.offers.front());
    env_.userChoicesDirty = true;
    SaveUserChoices(env_, false);
  }
  sendComposed(word);
  composer_->clear();
  roman_ = {};
  choosing_ = false;
  hidePanel();
}

void Controller::commitOverflow() {
  int limit = env_.settings->get(Setting::kCompositionLimit);
  if (limit <= 0 || !romanized() || choosing_ || selectAnchor_ || roman_.literal || roman_.preferred) return;
  if (composer_->cursor() != composer_->readingCount()) return;  // the user is correcting an earlier word
  settleRefine();
  size_t count = composer_->overflow(static_cast<size_t>(limit));
  if (!count) return;
  std::vector<std::string> sent;
  for (size_t i = 0; i < count; i++) sent.push_back(composer_->typedLetters(i));
  std::string learnChunk = learningText(composer_->segments(), count);
  std::string text = composer_->popFront(count);
  sendComposed(text);
  // Defer personal.txt learning until the full sentence is explicitly confirmed (avoiding half-baked overflow pollution).
  pendingLearn_ += learnChunk;
  roman_.keys = KeysAfter(roman_.keys, sent, RomanizationOf(spec_.keyboardLayout) >= Romanization::kMicrosoft);
  updateRomanOffers();
  pinnedRow_.reset();
}

void Controller::commitProgressivePrefix(size_t count, const std::string& text, const std::string& learnChunk) {
  std::vector<std::string> sent;
  if (romanized()) {
    for (size_t i = 0; i < count; ++i) sent.push_back(composer_->typedLetters(i));
  }
  const std::string beforeHan = client_.knowsTextBeforeCaret() ? client_.textBeforeCaret() : recentText_;
  std::string popped = composer_->popFront(count);
  if (popped != text) composer_->setTextBefore(beforeHan + text);
  sendComposed(text);
  pendingLearn_ += learnChunk;
  if (romanized()) {
    roman_.keys = KeysAfter(roman_.keys, sent, RomanizationOf(spec_.keyboardLayout) >= Romanization::kMicrosoft);
    updateRomanOffers();
  }
  choosing_ = false;
  pinnedRow_.reset();
  refresh();
}

std::vector<std::string> Controller::nextWordPredictions(const std::string& textBefore, size_t maxCount) const {
  if (maxCount == 0 || textBefore.empty()) return {};
  std::vector<uint32_t> cps = CharModel::CodePoints(textBefore);
  size_t hanStart = cps.size();
  while (hanStart > 0 && CharModel::IsHan(cps[hanStart - 1]) && cps.size() - hanStart < 4) --hanStart;
  if (hanStart == cps.size()) return {};

  auto encodeRange = [&](size_t from, size_t to) {
    std::string s;
    for (size_t i = from; i < to; ++i) {
      uint32_t cp = cps[i];
      if (cp < 0x80) {
        s.push_back(static_cast<char>(cp));
      } else if (cp < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      }
    }
    return s;
  };

  std::vector<std::string> results;
  std::unordered_set<std::string> seen;
  const bool simplify = WritesSimplified(env_);
  auto pushWord = [&](const std::string& word) {
    if (word.empty() || results.size() >= maxCount) return;
    std::string display = simplify ? composedText(word) : word;
    if (seen.insert(display).second) results.push_back(std::move(display));
  };

  if (env_.bigram && env_.bigram->isLoaded()) {
    for (size_t from = hanStart; from < cps.size() && results.size() < maxCount; ++from) {
      for (const std::string& w : env_.bigram->nextWords(encodeRange(from, cps.size()), maxCount)) {
        pushWord(w);
      }
    }
  }
  if (results.size() < maxCount && env_.chars && env_.chars->isLoaded()) {
    const uint32_t c2 = cps.back();
    const uint32_t c1 = (cps.size() - hanStart >= 2) ? cps[cps.size() - 2] : CharModel::kBoundary;
    std::vector<CharModel::Continuation> deltas;
    env_.chars->continuations(c1, c2, deltas);
    std::unordered_map<uint32_t, double> byChar;
    for (const auto& d : deltas) {
      if (CharModel::IsHan(d.codePoint)) byChar[d.codePoint] += d.delta;
    }
    std::vector<std::pair<double, uint32_t>> ranked;
    ranked.reserve(byChar.size());
    for (const auto& [cp, score] : byChar) ranked.emplace_back(score, cp);
    const size_t need = std::min(ranked.size(), maxCount - results.size());
    std::partial_sort(ranked.begin(), ranked.begin() + static_cast<ptrdiff_t>(need), ranked.end(),
                      [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < need; ++i) {
      std::vector<uint32_t> one{ranked[i].second};
      uint32_t cp = one[0];
      std::string ch;
      if (cp < 0x10000) {
        ch.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        ch.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        ch.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else {
        ch.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        ch.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        ch.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        ch.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      }
      pushWord(ch);
    }
  }
  return results;
}

void Controller::commit(std::string_view suffix) {
  endLookup();
  symbolKeyboard_.reset();
  if (roman_.preferred && !composer_->isEmpty()) {
    sendRoman(roman_.offers.front() + std::string(suffix));
    return;
  }
  roman_ = {};
  flushKana();
  if (zhuyinComposer()) zhuyinComposer()->finishNumber();
  if (!choosing_) settleRefine();
  bool listOpen = choosing_ && !symbolReading_.empty();
  dropSymbolList();  // leaving the app with a list open sends nothing of it
  if (!composer_->isEmpty()) {
    // A pending reading alone commits nothing but still ends the composition.
    bool hasKanaForm = !kanaForm_.empty();
    std::string text = hasKanaForm ? std::exchange(kanaForm_, "") : composer_->text();
    std::string sent = composedText(text);
    std::string learning = std::exchange(pendingLearn_, "") + (hasKanaForm ? text : learningText(composer_->segments()));
    if (!suffix.empty()) sent.append(suffix);
    rememberCommitted(sent);
    composer_->clear();
    learn(learning);
    insertText(sent);
    if (isComposing()) return;
  } else {
    if (listOpen) client_.setComposition(Composition{});  // the list was all there was: nothing replaces it
    if (!suffix.empty()) insertText(std::string(suffix));
  }
  choosing_ = false;
  hidePanel();
  flushDictation();
}

std::string Controller::learningText(const std::vector<Segment>& segments, size_t maxStart) {
  std::string result;
  for (const Segment& segment : segments) {
    if (segment.start < maxStart) result += segment.macro ? " " : segment.text;
  }
  return result;
}

void Controller::commitSentence() {
  composer_->endOpenSyllable();  // 為 for ㄨㄟ typed last without a tone, where 簡拼 is off
  settleRefine();                // that walk dropped the deferred reranking the text was shown with
  commitText(composer_->text() + composer_->pendingReading(), learningText(composer_->segments()));
}

void Controller::commitText(const std::string& text, std::string learning) {
  roman_ = {};
  if (trySendReviewable(text, composer_->segments())) {
    // A synchronous host callback may have started the next composition or a phrase lookup.
    if (isComposing()) return;
  } else {
    std::string sent = composedText(text);
    std::string combined = std::exchange(pendingLearn_, "") + learning;
    rememberCommitted(sent);
    composer_->clear();
    learn(combined);
    insertText(sent);
    if (isComposing()) return;
  }
  commit();
}

}  // namespace ProjectKey
