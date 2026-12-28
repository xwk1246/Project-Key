# Japanese conversion data and evaluation

The live dictionary and bigrams still come from the model release. All extra lookups are local.
The Japanese engine supplies optional labels and transition costs to the shared lattice.
Other languages leave those callbacks empty. Missing metadata disables the extra scoring.
The first 12 ordinary candidates can also be reranked by their neighbours. Explicit selections
remain locked. JPC2 preserves distinct left/right POS analyses per reading and spelling.
The Japanese-only Viterbi pass minimizes lexical and connection costs, including sentence
boundaries. A small per-kana preference retains support from the initial bigram path.
The first-pass choice remains authoritative for explicit selections, user phrases and
short standalone words. JPC1 remains readable without the second pass.

After the cost matrix, each little-endian JPC2 record stores a 64-bit fingerprint,
a packed 32-bit pair of POS IDs and category flags, and a signed 16-bit lexical cost.
The remaining bytes are sorted UTF-8 reading and spelling rows for long compounds.
The generator reads only the source dictionary, POS definitions, costs and corrections.
It does not consume evaluation cases.

## Regenerating the shipped data

Use Mozc revision `ab464869f9730206a0d79a38490f25a7bc4d727f` and the Japan Post
[UTF-8 ZIP](https://www.post.japanpost.jp/service/search/zipcode/download/utf-zip.html).
The source archive used here had SHA-256 `a091fca4727f031abdf17235f6835984de6e4a8f14b053e9c5424d6aa1108cf4`.
Japan Post updates that URL periodically. Run from the repository root.

```sh
python3 tools/bigram-trainer/single_kanji.py "$MOZC/src/data/single_kanji/single_kanji.tsv" > core/engine/model/SingleKanji.inc
python3 tools/bigram-trainer/japanese_context.py "$MOZC/src/data/dictionary_oss"
python3 tools/bigram-trainer/japanese_postal.py utf_ken_all.zip
```

## Conversion benchmark

Build the Linux targets and use the directory containing the model files.

```sh
platforms/linux/build/JapaneseEval platforms/linux/build/mcbopomofo/Source/Data \
  < "$MOZC/src/data/dictionary_oss/evaluation.tsv" > /tmp/project-key-japanese.tsv
```

The summary separates `Required first` (unqualified Conversion Expected rows)
from `all first` (also requires exact first place for rows allowing lower ranks).
Neither is an estimate of production accuracy. These cases were used during development,
so use a separate held-out set when estimating generalization.

Each row reports input, expected text, first conversion and rank for a single selectable span
(0 if unavailable). Use only upstream OK rows with Conversion Expected commands. Compare exact
first results even when the upstream test permits a lower rank. This measures a curated regression
suite, not the frequency of errors in everyday typing. Multiple expected outputs can share an input.
The single-span denominator excludes input that requires several selections. ControllerTest separately
checks real key sequences, commits, private mode, reconversion and corrections.

## JMnedict

The [EDRDG name dictionary](https://www.edrdg.org/enamdict/enamdict_doc.html) is a separate
memory-mapped index. To update it, download [the XML archive](https://www.edrdg.org/pub/Nihongo/JMnedict.xml.gz),
update the attribution and run the following command from the repository root.
The command uses uv to install the declared lxml dependency (6.1 or newer).

```sh
uv run --script tools/bigram-trainer/jmnedict.py JMnedict.xml.gz
```

The 2026-12-17 archive SHA-256 was `1d6a1175854df686f9d074fc4016d12833573b03c1a0b076a194f00fe6f988a6`.
The resulting 745,517 distinct spelling/reading pairs include kana-only entries.
The candidate list can use all exact matches. Only unambiguous names longer than the
eight-kana reading grid are added as automatic paths by this index. Ordinary dictionary
entries keep their own scores. The adaptation is licensed under CC BY-SA 4.0.
