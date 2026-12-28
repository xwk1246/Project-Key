#!/bin/sh
# Refreshes vendor/, what the build would otherwise download, from the versions this checkout names
# (MCBOPOMOFO_COMMIT, TAG in tools/bigram-trainer/fetch-models.sh). Needs the internet; the build does not.
#   vendor/mcbopomofo  McBopomofo's engine and dictionary sources, without its macOS app
#   vendor/models      the Chinese models, compressed and split, as GitHub refuses files over 100 MB
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
rm -rf vendor

tools/fetch-mcbopomofo.sh "$work/mcb"
git -C "$work/mcb" clean -fdxq  # what make built
mkdir -p vendor/mcbopomofo/Source
cp "$work/mcb/LICENSE.txt" vendor/mcbopomofo/
cp -R "$work/mcb/Source/Engine" "$work/mcb/Source/Data" vendor/mcbopomofo/Source/
(cd vendor/mcbopomofo/Source/Data && rm -rf Tools bin_legacy tests scripts memo textpool.rc curation/notebooks)
cp MCBOPOMOFO_COMMIT vendor/mcbopomofo/COMMIT

tools/bigram-trainer/fetch-models.sh  # downloads while there is no vendor/models
mkdir vendor/models
for file in $(awk '{print $2}' tools/bigram-trainer/models.sha256); do
  xz -9 -T0 -c "tools/bigram-trainer/.cache/$file" | split -b 45M -d - "vendor/models/$file.xz."
done
cp tools/bigram-trainer/.cache/models-version.txt vendor/models/
du -sh vendor/*
