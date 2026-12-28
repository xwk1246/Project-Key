#!/bin/sh
# Links what 日 needs beside the dictionary ControllerTest is given, as the front ends find it: link-test-data.sh <directory>
# Without the trained japanese.txt it links nothing, and the test leaves 日 out.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TRAINED="$ROOT/tools/bigram-trainer/.cache"
if [ ! -f "$TRAINED/japanese.txt" ]; then
  echo "no $TRAINED/japanese.txt: testing without 日"
  exit 0
fi
for file in japanese-context.bin japanese-sentence.bin JAPANESE-SENTENCE-NOTICE.txt jmnedict.tsv JMNEDICT-NOTICE.txt japanese-postal.txt; do
  ln -sf "$ROOT/core/data/$file" "$1/$file"
done
for file in japanese.txt japanese-bigram.bin japanese-readings.tsv; do ln -sf "$TRAINED/$file" "$1/$file"; done
