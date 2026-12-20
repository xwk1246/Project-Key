#!/bin/sh
# Removes from the internal branch what the Linux build does not need: other platforms, CI, the
# evaluation corpora, the training tools, and the packaging that downloads or publishes things.
# Run it after merging upstream, which brings these files back or leaves them in conflict.
set -eu
cd "$(dirname "$0")/.."
git rm -rfq --ignore-unmatch -- \
  platforms/ios platforms/macos platforms/windows \
  platforms/linux/arch platforms/linux/rpm platforms/linux/package-rpm.sh platforms/linux/publish-repos.sh \
  platforms/linux/test-gentoo.sh platforms/linux/README.md \
  .github distribution tests LLAMA_RELEASE \
  docs/benchmark.md docs/engine-performance.md docs/installation.md \
  core/engine/Tests/UpgradesTest.cpp \
  core/data/japanese-context.bin core/data/japanese-sentence.bin core/data/JAPANESE-SENTENCE-NOTICE.txt \
  core/data/japanese-postal.txt core/data/jmnedict.tsv core/data/JMNEDICT-NOTICE.txt
# Of tools/, only what the build runs or installs.
git ls-files -z -- tools | grep -zvxE 'tools/(prune\.sh|vendor\.sh|compile-lexicon\.py|fetch-mcbopomofo\.sh|bigram-trainer/(\.gitignore|fetch-models\.sh|models\.sha256|japanese\.sha256|MODELS-NOTICE\.txt|LICENSE-LGPL-2\.1\.txt))' |
  xargs -0 -r git rm -rfq --ignore-unmatch --
