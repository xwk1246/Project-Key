#undef NDEBUG
#include <cassert>
#include "DictationShortcut.h"

int main() {
  using ProjectKey::DictationShortcut;
  using Action = DictationShortcut::Action;
  DictationShortcut shortcut;
  auto press = [&](fcitx::Key binding, fcitx::Key raw, bool release = false) {
    return shortcut.update(binding, raw, raw.normalize(), release);
  };
  const fcitx::Key combo("Control+Shift+D"), plain(FcitxKey_d), alt(FcitxKey_Alt_R);
  const fcitx::Key repeated(combo.sym(), combo.states() | fcitx::KeyState::Repeat);
  assert(press(combo, plain) == Action::Pass);
  assert(press(combo, combo) == Action::Press);
  for (int i = 0; i < 100; ++i) {
    assert(press(combo, combo) == Action::Consume);
    assert(press(combo, repeated) == Action::Consume);
  }
  assert(press(combo, alt) == Action::Pass);
  assert(press(combo, plain) == Action::Consume);
  assert(press(combo, plain, true) == Action::Release);
  assert(press(combo, plain) == Action::Pass);
  assert(press(combo, combo) == Action::Press);
  shortcut.reset();
  assert(press(combo, repeated) == Action::Consume);
  assert(press(combo, combo) == Action::Press);
  assert(press(combo, combo, true) == Action::Release);
  const fcitx::Key left("Alt_L");
  const fcitx::Key leftUp(FcitxKey_Alt_L, fcitx::KeyState::Alt);
  assert(press(left, alt) == Action::Pass);
  assert(press(left, left) == Action::Press);
  assert(press(left, alt, true) == Action::Pass);
  assert(press(left, leftUp, true) == Action::Release);
  assert(press(alt, left) == Action::Pass);
  for (int tap = 0; tap < 2; ++tap) {
    assert(press(alt, alt) == Action::Press);
    assert(press(alt, alt) == Action::Consume);
    assert(press(alt, alt, true) == Action::Release);
  }
}
