#!/bin/sh
# Builds with build.sh, then runs the engine, controller and settings tests.
set -eu
. "$(dirname "$0")/build.sh"  # cds here and defines BUILD and MCB

# ControllerTest tests 日 only with japanese.txt beside the dictionary it is given, as the addon finds them.
TRAINED=../../tools/bigram-trainer/.cache
../../tools/link-test-data.sh "$MCB/Source/Data"
LEXICON="$TRAINED/data.txt"
if [ ! -f "$LEXICON" ]; then LEXICON="$MCB/Source/Data/data.txt"; fi
"$BUILD/FlatLexiconTest" "$LEXICON" "$BUILD/data.txt.pklx"
for test in ComposerTest ControllerTest GermanKeyboardTest; do
  "$BUILD/$test" "$MCB/Source/Data/data.txt"
done
"$BUILD/OcrTest"
"$BUILD/RowsTest"
"$BUILD/DictationShortcutTest"
"$BUILD/CommitBatchTest"
"$BUILD/PoolStressTest" 5
sh ./test-profile.sh
