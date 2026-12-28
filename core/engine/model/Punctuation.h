// Single source of truth for Project Key's Chinese punctuation mappings and reading lookup.
//
// Rules (#11, #240):
// 1. Punctuation follows the keycap character produced by the active OS keyboard layout, never
//    physical scan-code position.
// 2. Common Chinese punctuation has a reachable mapping without AltGr or dead keys on supported
//    layouts (US, German QWERTZ, French AZERTY, UK, JIS), while AltGr/Option keys ([ ] { } \)
//    also work once platforms strip layout-consumed modifiers.
// 3. In romanization/Shuangpin layouts (where / is not a phonetic key), / types 、 with /, ／, ÷
//    as candidates; Zhuyin layouts keep / for their own phonetic symbols.
#pragma once

#include <span>
#include <string>
#include <string_view>

namespace ProjectKey {

class Lexicon;

namespace Punctuation {

// Authoritative candidate list owned by Project Key for a Mandarin _punctuation_* reading.
// Empty when the reading uses the loaded dictionary's own entries directly.
std::span<const std::string_view> Marks(std::string_view reading);

// The reading that the user's custom and excluded words list a mark under: the closing " has its key's.
const std::string& UserReading(const std::string& reading);

// Resolves the dictionary reading key (_ctrl_punctuation_<k>, _punctuation_<layout>_<k>, or
// _punctuation_<k>) for a punctuation key in a layout. Shared by Zhuyin, Pinyin, and Japanese
// composers so all composers follow one lookup rule.
std::string Reading(Lexicon& lm, std::string_view layoutName, char key, bool control);

// Whether `text` has an unclosed 「 since the last line break, which the next " closes.
bool LeavesQuoteOpen(std::string_view text);

}  // namespace Punctuation

}  // namespace ProjectKey
