#!/usr/bin/env python3
"""Turns Japanese training text into character ids for train.py (japanese-sentence.bin).

Usage: prepare_japanese.py <out dir> [--min-count N] < text

Like prepare.py, but a sentence is a run of the characters the Japanese composer
writes: kanji, hiragana, katakana, ー and the iteration marks. Any other character
(punctuation, digits, Latin) ends it, since the composer converts what lies
between them on its own. Writes the same vocab.txt, train.bin and valid.bin.
"""
import argparse
import collections
import re
import sys
from pathlib import Path

import numpy as np

from prepare import SPECIALS, Ids, encode_stream

JAPANESE = r"ぁ-ゖゝゞァ-ヺーヽヾ々〆ヵヶ㐀-鿿豈-﫿"
BREAK = re.compile(f"[^{JAPANESE}]+")
DEFAULT_MIN_COUNT = 20


def extract_sentences(lines):
    for line in lines:
        for piece in BREAK.split(line):
            if len(piece) >= 2:
                yield piece


def main():
    parser = argparse.ArgumentParser(description="Prepare Japanese character-level GPT-2 training binaries")
    parser.add_argument("out", type=Path)
    parser.add_argument("--min-count", type=int, default=DEFAULT_MIN_COUNT)
    args = parser.parse_args()

    args.out.mkdir(parents=True, exist_ok=True)
    texts = list(extract_sentences(sys.stdin))
    counts = collections.Counter()
    for text in texts:
        counts.update(text)
    chars = sorted(c for c, n in counts.items() if n >= args.min_count)
    vocab_tokens = list(SPECIALS) + chars
    (args.out / "vocab.txt").write_text("".join(token + "\n" for token in vocab_tokens), encoding="utf-8")
    if not (len(vocab_tokens) < 0xD800):
        raise AssertionError('Failed check: len(vocab_tokens) < 55296')
    ids = Ids({ord(c): chr(len(SPECIALS) + i) for i, c in enumerate(chars)})
    for name, part in (("train", [t for i, t in enumerate(texts) if i % 100]), ("valid", texts[::100])):
        stream = encode_stream(part, ids)
        np.frombuffer(stream.encode("utf-16-le"), dtype=np.uint16).tofile(args.out / f"{name}.bin")
        print(f"{name}: {len(part)} sentences, {len(stream)} ids")
    unknown = sum(n for c, n in counts.items() if n < args.min_count)
    print(f"vocabulary {len(vocab_tokens)}, {unknown} of {sum(counts.values())} characters unknown")


if __name__ == "__main__":
    main()
