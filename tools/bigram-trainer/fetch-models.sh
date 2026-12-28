#!/bin/sh
# Downloads the published dictionary and context models (MODELS-NOTICE.txt) into .cache/,
# where the platform builds pick them up, checks them against models.sha256, and records
# the tag's date in .cache/models-version.txt.
# They are published once per training run as the GitHub release $TAG. To ship newly trained ones:
# 1. Run train.sh. Or, to carry only McBopomofo's newer dictionary into the published one, without
#    retraining: supplement.py rebase <McBopomofo's new data.txt> <its old one> .cache/data.txt
#    (the old one: the data.txt fetch-mcbopomofo.sh builds at the MCBOPOMOFO_COMMIT the release was trained on),
#    then supplement.py readings <the result> <McBopomofo's new data.txt> reading-shares.tsv, as rebase
#    brings back McBopomofo's scores for single characters.
#    After a rebase, or to carry only newer standard-punctuation.txt, reported-terms.tsv and rejected-terms.tsv
#    into the published dictionary:
#    python3 supplement.py merge standard-punctuation.txt .cache/data.txt > .cache/merged.txt &&
#      python3 supplement.py curated .cache/merged.txt reported-terms.tsv rejected-terms.tsv > .cache/curated.txt &&
#      python3 ../check-dictionary.py --reported reported-terms.tsv --rejected rejected-terms.tsv \
#        --punctuation standard-punctuation.txt .cache/curated.txt &&
#      mv .cache/curated.txt .cache/data.txt
# 2. Publish them as a pre-release under a new date tag, so the settings window's update check
#    (GitHub's latest release) never finds it:
#    gh release create modelsv2-YYYY-MM-DD --prerelease --latest=false --title "Models v2 YYYY-MM-DD" \
#      .cache/data.txt .cache/bigram.bin .cache/chars.bin .cache/sentence.bin .cache/bidir.bin MODELS-NOTICE.txt LICENSE-LGPL-2.1.txt
#    From then on the settings windows offer it to anyone with older models: they take the newest
#    modelsv2-* release with data.txt, bigram.bin and chars.bin, check each file against the SHA-256
#    GitHub lists, and the engine switches to it (core/engine/model/Models.h). The models' file formats
#    must stay readable by the releases already installed; a format change needs a new tag prefix.
# 3. Set TAG below to the new tag, so new installs bundle it, update the checksums with
#    (cd .cache && shasum -a 256 data.txt bigram.bin chars.bin sentence.bin bidir.bin) > models.sha256
#    and commit both.
# 日's files (japanese.py, JAPANESE-NOTICE.txt) are a release of their own, $JAPANESE_TAG with
# japanese.sha256, which the update check does not look at: they change only with a new program.
set -eu
cd "$(dirname "$0")"
TAG=modelsv2-2026-12-29
URL=https://github.com/KoukeNeko/Project-Key/releases/download/$TAG
mkdir -p .cache
vendored=../../vendor/models
if [ -d "$vendored" ]; then  # in the checkout (tools/vendor.sh), without 日's: nothing to download
  for file in $(awk '{print $2}' models.sha256); do
    cat "$vendored/$file.xz."* | xz -dc > ".cache/$file"
  done
  cp "$vendored/models-version.txt" .cache/
  [ "$(cat .cache/models-version.txt)" = "${TAG#modelsv2-}" ] || { echo "vendor/models is not $TAG: run tools/vendor.sh" >&2; exit 1; }
  cd .cache
  sha256sum -c ../models.sha256
  exit 0
fi
for file in data.txt bigram.bin chars.bin sentence.bin bidir.bin; do  # sentence.bin / bidir.bin: tools/lm-trainer
  curl -fsSL --retry 3 -o ".cache/$file" "$URL/$file"
done
JAPANESE_TAG=japanese-2026-12-07
for file in japanese.txt japanese-bigram.bin japanese-readings.tsv JAPANESE-NOTICE.txt; do
  curl -fsSL --retry 3 -o ".cache/$file" "${URL%/*}/$JAPANESE_TAG/$file"
done
cd .cache
# Git Bash on Windows has sha256sum but no shasum; macOS has shasum.
cat ../models.sha256 ../japanese.sha256 | if command -v sha256sum >/dev/null; then sha256sum -c -; else shasum -a 256 -c -; fi
# The builds install it with the models; the settings window shows it.
echo "${TAG#modelsv2-}" > models-version.txt
