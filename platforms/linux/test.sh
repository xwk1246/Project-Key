#!/bin/sh
# Builds with build.sh, then runs the engine, controller and settings tests.
set -eu
. "$(dirname "$0")/build.sh"  # cds here and defines BUILD and MCB

# ControllerTest tests 日 only with japanese.txt beside the dictionary it is given, as the addon finds them.
TRAINED=../../tools/bigram-trainer/.cache
if [ -f "$TRAINED/japanese.txt" ]; then
  ln -sf "$PWD/../../core/data/japanese-context.bin" "$MCB/Source/Data/japanese-context.bin"
  ln -sf "$PWD/../../core/data/japanese-sentence.bin" "$MCB/Source/Data/japanese-sentence.bin"
  ln -sf "$PWD/../../core/data/JAPANESE-SENTENCE-NOTICE.txt" "$MCB/Source/Data/JAPANESE-SENTENCE-NOTICE.txt"
  ln -sf "$PWD/../../core/data/jmnedict.tsv" "$MCB/Source/Data/jmnedict.tsv"
  ln -sf "$PWD/../../core/data/JMNEDICT-NOTICE.txt" "$MCB/Source/Data/JMNEDICT-NOTICE.txt"
  ln -sf "$PWD/../../core/data/japanese-postal.txt" "$MCB/Source/Data/japanese-postal.txt"
  for file in japanese.txt japanese-bigram.bin japanese-readings.tsv; do ln -sf "$PWD/$TRAINED/$file" "$MCB/Source/Data/$file"; done
else
  echo "no $TRAINED/japanese.txt: testing without 日"
fi
LEXICON="$TRAINED/data.txt"
if [ ! -f "$LEXICON" ]; then LEXICON="$MCB/Source/Data/data.txt"; fi
"$BUILD/FlatLexiconTest" "$LEXICON" "$BUILD/data.txt.pklx"
for test in ComposerTest ControllerTest; do
  "$BUILD/$test" "$MCB/Source/Data/data.txt"
done
"$BUILD/RowsTest"
"$BUILD/DictationShortcutTest"
"$BUILD/PoolStressTest" 5
sh ./test-profile.sh
