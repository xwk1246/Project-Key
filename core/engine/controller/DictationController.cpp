#include "controller/DictationController.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "common/PanelMetrics.h"
#include "common/Utf8.h"

namespace ProjectKey {

void DictationController::key(bool down, TimePoint now) {
  DictationState& dictation = state_;
  if (down) {
    switch (dictation.phase) {
      case DictationState::kIdle:
        start(now - dictation.tapped <= kDoubleTap ? DictationState::kHandsFree : DictationState::kHolding, now);
        break;
      case DictationState::kHandsFree:
        now - dictation.since < kUndo ? cancel() : transcribe();
        break;
      case DictationState::kHolding:       // the key repeating
      case DictationState::kTranscribing:  // one at a time
        break;
    }
    return;
  }
  // Released: hands-free's own key, or a hold that a key broke or the limit ended, does nothing.
  if (dictation.phase != DictationState::kHolding) return;
  if (now - dictation.since >= kHold) return transcribe();
  cancel();
  dictation.tapped = now;
}

void DictationController::unavailable(bool loading) {
  client_.showIndicator(loading ? "語音模型載入中" : "未下載語音模型");
}

void DictationController::start(DictationState::Phase phase, TimePoint now) {
  state_ = {phase, now};
  if (!client_.dictate(DictationStep::kRecord)) {
    state_ = {};
    client_.showIndicator("無法使用麥克風");
    return;
  }
  show(now);
}

void DictationController::transcribe() {
  state_.phase = DictationState::kTranscribing;
  client_.dictate(DictationStep::kTranscribe);
  show({});
}

void DictationController::cancel() {
  state_ = {};
  client_.dictate(DictationStep::kCancel);
  endPreview();
  client_.showDictation({});
}

void DictationController::preview(const std::string& text) {
  std::string cleaned = CleanDictation(text);
  if (cleaned.empty() || cleaned == previewed_) return;
  // Marked text would replace it, and cancelling does not bring it back.
  if (previewed_.empty() && client_.hasSelection()) return;
  client_.setComposition(Composition{cleaned, Utf16Length(cleaned)});
  previewed_ = std::move(cleaned);
}

bool DictationController::endPreview() {
  if (previewed_.empty()) return false;
  previewed_.clear();
  client_.setComposition(Composition{});
  return true;
}

void DictationController::breakHold() {
  if (state_.phase == DictationState::kHolding) cancel();
}

void DictationController::interrupt() {
  breakHold();
  endPreview();
}

void DictationController::stop() {
  if (state_.phase != DictationState::kIdle || !previewed_.empty()) cancel();
}

bool DictationController::escape(TimePoint now) {
  DictationState& dictation = state_;
  switch (dictation.phase) {
    case DictationState::kHandsFree:
      if (now - dictation.since >= kConfirm && !dictation.confirming) {
        dictation.confirming = true;
        show(now);
        return true;
      }
      cancel();
      return true;
    case DictationState::kTranscribing:
      cancel();
      return true;
    case DictationState::kIdle:
    case DictationState::kHolding:  // Alt+Escape: the app's, and it breaks the hold
      return false;
  }
  return false;
}

void DictationController::tick(float level, TimePoint now) {
  DictationState& dictation = state_;
  if (dictation.phase != DictationState::kHolding && dictation.phase != DictationState::kHandsFree) return;
  if (now - dictation.since >= kDictationLimit) return transcribe();
  dictation.heard |= level > kSilentLevel;
  // -50 dBFS (quiet) to -10 dBFS (loud) on the bars, rising at once and falling slowly.
  float loudness = std::clamp((20 * std::log10(std::max(level, 1e-6f)) + 50) / 40, 0.f, 1.f);
  dictation.level = loudness > dictation.level ? loudness : dictation.level * 0.85f + loudness * 0.15f;
  show(now);
}

void DictationController::show(TimePoint now) {
  const DictationState& dictation = state_;
  DictationView view;
  if (dictation.phase == DictationState::kTranscribing) {
    view.state = DictationView::kTranscribing;
    view.label = "辨識中";
    client_.showDictation(view);
    return;
  }
  view.state = DictationView::kRecording;
  // The middle bar tallest, so the voice shows as a swell.
  static_assert(Metrics::kVoiceBars == 5);
  for (float weight : {0.45f, 0.75f, 1.f, 0.75f, 0.45f}) view.bars.push_back(dictation.level * weight);
  long long left = std::chrono::ceil<std::chrono::seconds>(kDictationLimit - (now - dictation.since)).count();
  if (dictation.confirming) {
    view.label = "再按一次 Esc 取消";
  } else if (left <= kCountdown.count()) {
    view.label = (left < 10 ? "0:0" : "0:") + std::to_string(std::max(0LL, left));
  } else if (!dictation.heard && now - dictation.since >= kSilent) {
    view.label = "未偵測到聲音";
  }
  client_.showDictation(view);
}

void DictationController::failed() {
  if (state_.phase != DictationState::kTranscribing) return;  // cancelled (Esc) while it was transcribing
  state_ = {};
  endPreview();
  client_.showDictation({});
  client_.showIndicator("語音模型載入失敗");
}

std::string DictationController::finish(const std::string& text) {
  if (state_.phase != DictationState::kTranscribing) return "";  // cancelled (Esc) while it was transcribing
  state_ = {};
  client_.showDictation({});
  std::string cleaned = CleanDictation(text);
  if (cleaned.empty()) {
    endPreview();
    client_.showIndicator("未辨識到語音");
  }
  previewed_.clear();  // the text to be typed replaces it
  return cleaned;
}

}  // namespace ProjectKey
