#pragma once

#include <string>
#include <string_view>
#include <utility>

namespace ProjectKey {

// Coalesces multiple commits within one Fcitx5 dispatch into a single clearPreedit + commitString.
// Wayland text-input-v3 is double-buffered per done event, and compositors such as GNOME Mutter
// defer done until an idle callback; a second commit_string before done overwrites the first in
// compliant clients (Chromium, Electron, GTK, Qt), dropping the earlier text (#211).
class CommitBatch {
 public:
  void begin() { ++depth_; }
  bool pending() const { return clearPreedit_ || !text_.empty(); }

  // Buffers text while inside a dispatch batch; returns false when unbatched so the caller commits at once.
  bool enqueue(std::string_view text) {
    if (depth_ == 0) return false;
    clearPreedit_ = true;
    text_.append(text);
    return true;
  }

  template <typename ClearFn, typename CommitFn>
  void flush(ClearFn&& clear, CommitFn&& commit) {
    if (!pending()) return;
    bool shouldClear = std::exchange(clearPreedit_, false);
    std::string out = std::exchange(text_, {});
    if (shouldClear) clear();
    if (!out.empty()) commit(out);
  }

  template <typename ClearFn, typename CommitFn>
  void end(ClearFn&& clear, CommitFn&& commit) {
    if (depth_ > 0 && --depth_ == 0) flush(clear, commit);
  }

 private:
  int depth_ = 0;
  bool clearPreedit_ = false;
  std::string text_;
};

}  // namespace ProjectKey
