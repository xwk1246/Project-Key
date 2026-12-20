// The input method's key handling, shared by every platform: each front end feeds
// it key events and carries out what it does to the app through Client.
// Controller.cpp has the keys and commits; ModeSwitch.cpp, CandidateGrid.cpp and
// Display.cpp the modes, the candidate window and what is shown.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <chrono>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "controller/DictationController.h"
#include "controller/Environment.h"
#include "engines/Composer.h"

namespace ProjectKey {

class ZhuyinComposer;
class PinyinComposer;
class JapaneseComposer;

class Controller {
 public:
  // Without personal, it neither ranks by nor learns from Environment::personal (for an app
  // that could read what the user typed elsewhere back from the candidates).
  Controller(Environment& environment, Client& client, bool personal = true);
  ~Controller();

  // A key press; true when the input method takes it, false when the app should.
  bool handleKey(const KeyEvent& event);
  // Pure in-memory check of whether a plain or shifted Tab may be consumed right now
  // (used by macOS's CGEventTap to avoid IPC on unrelated Tabs).
  bool willHandleTab(bool shift) const;
  // Shift pressed or released: a press and release with no key in between switches 中/英, when it is
  // the side Setting::kShiftSide allows.
  void handleShift(bool down, ShiftKey key = ShiftKey::kEither);
  // Caps Lock pressed: switches 中/英 when Setting::kCapsLockToggle is on, or updates the A/a case indicator when off.
  void setCapsLock(bool on) { env_.capsLock = on; }
  void handleCapsLock(std::optional<bool> on = std::nullopt);
  // Another modifier (Control, Alt, Windows) pressed; it ends a lone Shift.
  void handleOtherModifier();
  // The dictation key (right Alt, or right Option on macOS) pressed or released, which the platform
  // takes while Setting::kDictation is on and its model is loaded; Client::dictate carries out
  // each step (DictationController). Held for kHold or longer, it records until released; a shorter tap
  // records nothing, and a second press within kDoubleTap of it records hands-free until
  // the key is pressed again (within kUndo of the start, that cancels). Another key or a
  // reset while the key is held drops the recording; hands-free goes on through them. Escape, once
  // nothing is being composed, cancels a recording or a transcription, twice for a hands-free
  // recording past kConfirm.
  void dictationKey(bool down, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  // The dictation key while Setting::kDictation is on but its model is not loaded: still loading
  // (loading), or never downloaded.
  void dictationUnavailable(bool loading);
  // While recording, about 30 times a second: the microphone's RMS level (Microphone::level) for
  // the bars. Stops and transcribes at kDictationLimit.
  void dictationTick(float level, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  // What was said, cleaned of fillers: typed now, or once the composition being typed is committed.
  // Empty text shows that nothing was recognized.
  void insertDictation(const std::string& text);
  // The 中/英 button in the taskbar: commits and switches modes.
  void toggleMode();
  // Commits and switches between 中 and 日, for a front end whose English is a page of its own (iOS's
  // ABC); false, staying in 中, when 日 is off or its files are missing.
  bool setJapaneseMode(bool japanese);
  // Shift+Space, or the input menu: switches full-width.
  void toggleFullWidth();
  // The platform's shortcut, or the input menu: switches between 繁 and 簡 (Setting::kTraditional), the
  // composition too, or commits it first when the keyboard layout changes with the script; nothing while
  // 簡體中文 is off.
  void toggleSimplified();
  // Focus left the document: commit what is composed.
  void deactivate();
  // Dynamically enables or pauses personal learning/ranking (e.g. Secure Input or password manager).
  void setPersonalEnabled(bool enabled);
  bool personalEnabled() const { return personal_; }
  // App-aware decoding profile (chat apps vs formal writing).
  void setProfile(Composer::Profile profile);
  Composer::Profile profile() const { return profile_; }
  // The app this controller's fields are in (bundle ID, program name), for Setting::kModePerApp.
  void setApp(std::string app) { app_ = std::move(app); }
  // A field took focus: the optional badge shows the current mode without switching it; with Setting::kModePerApp,
  // that is the mode this app left, or 中 and half-width in an app not typed in before.
  void showMode();
  // The app ended the composition itself: forget it without committing.
  void reset();
  // Deferred reranking (Composer::setDeferredRerank), for a front end that can change the composition
  // after a key: once it has shown a key's result and refinePending() holds, it calls refine(), which
  // shows the composition again if the sentence model changed it. The next key refines first by itself.
  // Once the front end sets Environment::refines' post, refine() queues the rerank in the background instead,
  // and its result shows when post has RefineCoordinator::deliver() called: the keys that only type, delete
  // or move in the composition no longer wait for it, and those that send text wait kRefineJoinLimit at most.
  void setDeferredRerank(bool deferred);
  bool refinePending() const { return composer_->refinePending(); }
  void refine();
  // Drops this controller's rerank, queued, running or done but not shown, where it is not to show (a field out of
  // focus); refinePending() stays, so the next refine() or Enter reranks the composition anew.
  void dropRefine() { env_.refines->drop(std::exchange(refineGeneration_, 0)); }

  bool isComposing() const { return !composer_->isEmpty(); }
  // A syllable is still being typed: Space gives it tone 1.
  bool isTypingSyllable() const { return composer_->hasPendingReading(); }
  // The syllable being typed, its Zhuyin without a tone; empty when none is.
  std::string typingReading() const { return composer_->pendingReading() + composer_->shownReading(); }
  bool englishMode() const { return EnglishModeActive(env_); }
  // The candidate window's last content, if shown; for tests.
  const std::optional<PanelContent>& panel() const { return panel_; }
  // While choosing, every candidate, and picking one by its index there: for a
  // touch screen grid that shows them all, past the rows the panel holds.
  const std::vector<std::string>& candidates() const { return candidates_; }
  void choose(int index);
  // A touch screen's pick: the candidate at that index, then the whole composition committed, with
  // the phrases that follow its last word offered as after Enter (Setting::kAssociatedPhrases).
  void chooseAndCommit(int index);
  // A click on the candidate window: the candidate at PanelContent::rows[row][index], picked
  // as the keypad's digits pick from the row shown while typing, or the chevron.
  void clickCandidate(int row, int index);
  void toggleGrid();
  // The wheel over the candidate window: that many rows on, or back when negative, stopping at the ends.
  // Whether the selection moved.
  bool scrollCandidates(int rows);

  static constexpr int kExpandedRows = 5;  // rows the expanded grid shows at once

 private:
  enum ProofMode { kProofAlways = 0, kProofWhenDoubtful = 1, kProofOff = 2 };

  void makeComposer();
  Setting proofKey() const;
  ProofMode proofMode() const;
  void toggleProof();
  bool proofVisible() const;

  void forgetEnglishRun();
  void clearTransientState();
  void trackEnglish(const KeyEvent& event);
  // What Tab makes of the end of the English run (englishRunOffer): its keys and the spaces after them,
  // as a composition in `mode` that shows `text`.
  struct RunOffer {
    InputMode mode;
    std::string keys;
    size_t spaces;
    std::string text;
  };
  std::optional<RunOffer> englishRunOffer();
  void showEnglishHint();
  void trackZhuyin(const KeyEvent& event);
  // The words typed before the English, and the English, for each reading of the keys.
  std::vector<std::pair<std::string, std::string>> englishTyped();
  std::optional<std::string> englishOf(const std::string& typed) const;
  std::optional<std::pair<InputMode, std::string>> compositionOffer();
  bool convertComposition();
  // 日 typed in romaji, with a Zhuyin layout: romaji typed in 英 or 中 is offered as 日.
  bool offersJapanese() const;
  // 日 typed in romaji, with a Zhuyin layout: Zhuyin syllables typed in it are offered as 中.
  bool keepsTones() const { return japanese_ == 1 && RomanizationOf(spec_.keyboardLayout) == Romanization::kNone; }
  // The kana romaji keys spell with nothing left open, or none.
  std::optional<std::string> romajiKana(const std::string& keys) const;
  // Whether the kana are words of 日's lexicon (read if it was not yet), each a reading of two kana or more,
  // or one kana right after one (は, を).
  bool japaneseWords(const std::string& kana);
  // The kana as 日's lexicon writes them.
  std::string japaneseText(const std::string& kana) const;
  // A composer of 中 on the layout, for what Tab would make of 日's keys while composer_ is 日's.
  IComposer& mandarin();
  // 中's composer, made with the settings makeComposer last read.
  std::unique_ptr<IComposer> makeMandarin() const;
  std::unique_ptr<IComposer> mandarin_;
  // What mandarin() made of keys typed before English in this composition (englishTyped), which every redraw
  // asks for again while the English goes on.
  std::vector<std::pair<std::string, std::string>> mandarinWords_;
  // The user choices' and personal counts' versions mandarin_ and mandarinWords_ were made with.
  std::pair<uint64_t, uint64_t> mandarinLearned_;
  // A new composition reads the models anew: picks and learning since the last one may change mandarin()'s words.
  void dropMandarin();
  // composer_ as the engine it is, for what only that engine does; null while it is another.
  ZhuyinComposer* zhuyinComposer() const;
  PinyinComposer* pinyinComposer() const;
  JapaneseComposer* japaneseComposer() const;
  // Ends 日's open romaji as kana, so a key acts on them.
  void flushKana();
  // The composer spells syllables in a romanization: Space commits, Return sends the letters.
  bool boBan() const { return !japanese_ && !romanized() && env_.settings->flag(Setting::kBoBan); }
  bool romanized() const { return !japanese_ && RomanizationOf(spec_.keyboardLayout) != Romanization::kNone; }
  // Reads 日's lexicon the first time, and with `pairs` its word pairs; false without the lexicon.
  bool loadJapanese(bool pairs);
  // Switches to `mode`; 日 reads its lexicon the first time, and is 中 without it.
  void setMode(InputMode mode);
  // F6 to F10 while 日 composes: the composition shows as convertKanaForm's text until Return sends it,
  // Escape goes back to the words, or any other key acts on them again.
  bool handleKanaForm(const KeyEvent& event);
  std::string kanaForm_;
  std::string lastJapaneseText_, lastJapaneseKana_;
  bool reconvertJapanese();
  bool privateJapanese() const;
  // The user's words for the composer's lexicon, 日's or Mandarin's.
  std::string phrasesPath() const { return japanese_ ? JapanesePhrasesPath(env_) : env_.userPhrasesPath; }
  std::string excludedPath() const { return japanese_ ? JapaneseExcludedPath(env_) : ExcludedPhrasesPath(env_); }
  int japanese_ = 0;  // Setting::kJapanese's value while composer_ is 日's (Environment::japanese alone); 0 otherwise
  bool convertEnglishRun();
  void switchMode(bool english);
  void showModeBadge();  // unless Setting::kShowModeBadge is off
  // Types what was said while a composition was being typed, once it is no longer.
  void flushDictation();
  std::string dictated_;
  bool handleKeyEvent(const KeyEvent& event);
  // The selected candidate is never offered again: it goes in exclude-phrases.txt.
  void excludeSelected();
  // Forgets persistent learned records for the selected candidate (Option+Backspace).
  void forgetSelectedLearned();
  // ` puts the list of symbols in the composition and chooses from it; a capital letter or a
  // symbol key then swaps it for that key's list (Ａ ａ Ⓐ for A), Escape and Backspace take it out again.
  // ~ opens the emoji groups the same way, and picking a group swaps them for its emoji.
  bool openSymbolList(const std::string& reading);
  // Takes an open symbol or emoji list, never picked from, back out of the composition.
  void dropSymbolList();
  std::string symbolReading_;  // while choosing from such a list, its reading
  std::string emojiGroups_;    // the groups' reading a group's emoji go back to: with ～ for ~, alone for a key of its own
  bool excludeConfirm_ = false;  // Delete was pressed once on the selected candidate
  std::string notice_;           // shown in the proof row until the next key, after a word was excluded
  std::string toast_;            // transient notification (e.g. addSelectedWord) shown beside panel or as badge; never replaces proof row
  bool toastHintShown_ = false;  // keeps a showing transient hint alive across deferred refine() refreshes until the next key
  std::string undoLine_;         // the line that Backspace takes out again, while notice_ is shown,
  std::string undoPath_;         // of this file: exclude-phrases.txt or phrases.txt
  void undoLastLine(const std::string& path, const std::string& line);
  // The selected candidate becomes one of the user's own words (phrases.txt), which win over the dictionary's.
  void promoteSelected();
  // Shift+Left and Shift+Right select syllables of the composition, and Enter then adds them as a word
  // of the user's own (phrases.txt) instead of committing.
  std::optional<size_t> selectAnchor_;
  bool addSelectedWord();
  // Types the full-width form of a printable ASCII character, when full-width is on.
  bool typeFullWidth(char c);
  // Forces 中 when 英文模式 is turned off in settings so neither typing nor the mode UI shows Ａ.
  void syncEnglishMode();

  bool handleComposing(const KeyEvent& event);
  bool handleChoosing(const KeyEvent& event);
  int rowOf(int index) const;
  int rowEnd(int row) const;
  int indexInRow(int row, int column) const;
  // The rows of candidates_ the panel shows, the selection's row labeled, as rowStarts_ packs them.
  void fillGrid(PanelContent& content);
  size_t defaultSegment() const;
  // Pinyin advances through unconfirmed words until the user explicitly moves the cursor.
  bool choosingPrefix() const;
  // The target shared by the typing row and the keys that open it.
  std::optional<size_t> openSegment() const;
  std::optional<size_t> segmentBeforeCursor() const;
  // Grid columns per row, as Setting::kGridColumns says.
  int columns() const;
  int selectionKey(const KeyEvent& event) const;  // the column a key picks while choosing, or -1
  // Grid columns a candidate takes in a grid of `limit` columns.
  int span(const std::string& candidate, int limit) const;
  // How many of words, from the first, fit one grid row.
  size_t firstRowSize(const std::vector<std::string>& words) const;
  std::optional<size_t> doubtfulAfter(size_t start, bool backwards) const;
  bool keepPinnedRow(const Segment& segment) const;
  // The segment's candidates as the grid lists them, with its Zhuyin at *readingIndex (-1 for none).
  std::vector<std::string> choicesFor(const Segment& segment, int* readingIndex) const;
  // Choosing the word before the cursor (Setting::kCandidatePosition 1), whose shorter
  // candidates are the ones that end at the cursor.
  bool choosesFromEnd() const;
  // The segment being chosen: from activeStart_, up to activeEnd_.
  std::optional<Segment> activeSegment() const;
  // words packed into grid rows: where each row starts, and the column each word starts at.
  void pack(const std::vector<std::string>& words, std::vector<int>* rowStarts, std::vector<int>* columns) const;
  void openListAt(size_t start, bool render, const std::string& promoted = "", size_t end = SIZE_MAX);
  bool handleJapaneseConversion(const KeyEvent& event);
  void startChoosingAt(size_t start, bool render = true, const std::string& promoted = {});
  // moveOn: then to the next doubtful segment, as Setting::kNextDoubtful says.
  void pick(int index, bool moveOn = true);
  void pickFromTypingRow(int index);  // typing goes on

  void commit();
  // 送出整句: the sentence as the proof row has it, guesses for syllables still shown as Zhuyin, as Tab sends it.
  void commitSentence();
  // Commits `text`, the composition as Enter or Tab sends it, then offers the phrases that commonly
  // follow its last word as a candidate list of their own (Setting::kAssociatedPhrases).
  void commitWithAssociated(const std::string& text);
  // While that list shows: Shift with a digit, or a keypad digit as Setting::kKeypadPicks says, commits that
  // phrase of the labeled row; ↓↑ and the page keys go through its rows as the candidates' do, and Escape
  // folds the grid, then closes the list; true for those. Any other key closes the list and goes on (false).
  bool handleAssociated(const KeyEvent& event);
  void pickAssociated(int index);  // an index into candidates_
  void showAssociated();
  bool associated_ = false;  // candidates_ holds those phrases, while they show
  // Text the composition put in the document, for what the user typed (Environment::personal).
  void learn(const std::string& committed);
  void rememberCommitted(const std::string& text);
  // What a composition made, sent to the app and remembered as sent: in 中, spaced (Setting::kCjkSpacing), also
  // from the text it sent just before, while the caret has stayed after it. learn() takes it as the composition had it.
  void sendComposed(const std::string& text);
  // The rerank of the composition as shown, before its text is sent: whether that changed it.
  bool settleRefine();
  bool submitRefine();
  void onRefineReady(RefineCoordinator::Apply apply);
  void showRefined(const std::vector<Segment>& shown);
  uint64_t refineGeneration_ = 0;  // of the background rerank of the composition as shown, while current
  std::optional<std::chrono::steady_clock::time_point> keyDeadline_;  // of settleRefine's waits, in handleKey
  void refresh();
  // A romanization's composition: the syllables as their letters, spaced apart, but the words
  // picked from the candidates and punctuation as they are; the proof row has the sentence.
  void spell(Composition& composition) const;
  void showPanel(PanelContent content);
  void hidePanel();

  TypingStats* stats();
  void insertText(const std::string& text);
  Environment& env_;
  bool personal_;
  Composer::Profile profile_ = Composer::Profile::kDefault;
  bool deferRerank_ = false;
  std::string app_;
  SimplifiedClient output_;
  Client& client_;  // output_
  DictationController dictation_;
  std::unique_ptr<IComposer> composer_;
  bool choosing_ = false;
  size_t activeStart_ = 0;  // start reading of the segment being chosen
  size_t activeEnd_ = SIZE_MAX;  // where it ends, when only its part before the cursor is chosen
  std::vector<std::string> candidates_;
  int readingIndex_ = -1;  // where the syllables' Zhuyin sits in candidates_; -1 for none
  int selection_ = 0;
  // Candidates packed into grid rows of columns() columns: where each row
  // starts, and the column each candidate starts at.
  std::vector<int> rowStarts_;
  std::vector<int> columns_;
  bool expanded_ = false;  // several rows shown; collapsed shows only the selection's row
  int firstRow_ = 0;       // first grid row on screen
  bool shiftAlone_ = false;
  bool cursorMoved_ = false;  // arrows moved the cursor since the last typed key
  bool typed_ = false;        // this key typed or deleted at the cursor
  std::optional<size_t> rowSegment_;  // the segment whose words the row shown while typing offers
  // First-row order frozen for the current segment while picking from it, so picking
  // candidate 2 slides the selection box to 2 instead of swapping 1 and 2.
  struct PinnedRow {
    size_t start = 0;
    size_t length = 0;
    int columns = 0;
    std::string reading;
    std::vector<std::string> words;
    std::string page;
  };
  std::optional<PinnedRow> pinnedRow_;
  bool sameComposition_ = false;  // refresh() after a rerank that left the segments as shown: the panel only, if it changed
  std::string shown_;  // the composition as last shown, pending reading included
  struct ComposerSpec {
    bool personal = true;
    bool abbreviated = false;
    bool omitTones = false;
    bool fuzzy = false;
    bool rememberChoices = false;
    bool openWord = false;
    bool zhuyinToEnglish = false;
    bool englishPhraseFirst = false;
    bool mixedInput = true;
    bool boBan = false;
    int keyboardLayout = 0;
    int japanese = 0;
    bool japaneseTraditional = false;
    unsigned models = 0;
    uint64_t userPhrasesVersion = 0;
    bool operator==(const ComposerSpec&) const = default;
  } spec_;
  // What English mode let through since the last other key, so Tab
  // can turn Zhuyin typed in the wrong mode back into a composition.
  std::string englishRun_;
  bool englishHintReplaceable_ = false;
  bool englishHintJapanese_ = false;  // the hint is of 日, not 中
  // The keys behind the composition while it is only typed syllables, so
  // Tab can turn English typed in the wrong mode back into English, and a romanization's Return send them.
  // A whole alphabetic run can outlive the point where the phonetic parser stops accepting keys.
  struct RomanRun {
    std::string keys;
    std::vector<std::string> offers;
    bool literal = false;
    bool preferred = false;
    bool known = false;
  } roman_;
  bool romanCandidate(int index) const;
  // Whether the offers are candidates of `segment`: 拼音's of the first word.
  bool offersAt(const Segment& segment) const;
  void updateRomanOffers();
  // Sends a romanization's words beyond Setting::kCompositionLimit, as McBopomofo does when its buffer fills.
  void commitOverflow();
  // 拼音's Backspace right after choosing, with letters still to choose for: the word goes back to its
  // letters. False otherwise.
  bool undoChoice();
  // 拼音's Space in the numbered row, with words after the highlighted one: takes it and goes on to the
  // next. False when it is the last, which Space sends with the sentence.
  bool pickHighlighted();
  // Opens the candidates on the one after the guess, which the row shown while typing highlights.
  void startChoosingAtNext();
  bool digitsPick() const { return romanized() && env_.settings->flag(Setting::kDigitPicks); }
  void sendRoman(std::string word, bool learn = false);
  std::string zhuyinKeys_;
  bool zhuyinEdited_ = false;  // another key changed the composition apart from zhuyinKeys_
  bool backToEnglish_ = false;  // Tab made this composition of English without Setting::kTabSwitchesMode
  char capital_ = 0;  // a capital the app typed right before zhuyinKeys_ (Shift+P, then "roject")
  uint32_t replacing_ = 0;     // UTF-16 units before the caret the next composition replaces
  // Text recently committed by this session, used as context when the app does not expose textBeforeCaret().
  std::string recentText_;
  // Text pushed out by kCompositionLimit before the sentence finishes; learned together on explicit commit.
  std::string pendingLearn_;
  std::optional<PanelContent> panel_;
};

}  // namespace ProjectKey
