#!/usr/bin/env python3
"""Turns training text into character ids for train.py.

Usage: prepare.py <out dir> [--context-sep] [--min-count N] [--reading-tags] < text

Text is cut into sentences of Han characters with their punctuation removed, the
form the evaluation corpus and an input method's composing buffer take. A
sentence ends at 。！？； or a line end, and at any character that is neither Han
nor punctuation (digits, Latin), since dropping those would join words that
never stand together. Each sentence is written as [CLS] characters [SEP], or
with --context-sep as [CLS] previous [SEP] current [SEP] for cross-sentence context.
Writes vocab.txt (BertTokenizerFast's format), train.bin and valid.bin
(uint16 ids, every 100th sentence held out).
"""
import argparse
import collections
import re
import sys
from pathlib import Path

import numpy as np

SPECIALS = ["[PAD]", "[UNK]", "[CLS]", "[SEP]", "[MASK]"]
UNK, CLS, SEP = 1, 2, 3
DEFAULT_MIN_COUNT = 10  # rarer characters become [UNK]
MAX_CONTEXT_PREFIX = 16
HAN = r"㐀-鿿豈-﫿\U00020000-\U0002ffff"
SOFT = "，、：「」『』（）〈〉《》“”‘’—…·－ 　"
BREAK = re.compile(f"[^{HAN}{re.escape(SOFT)}]+")
DROP = re.compile(f"[{re.escape(SOFT)}]")
DEFAULT_POLYPHONE_TAGS = (
    "為/ㄨㄟˊ", "為/ㄨㄟˋ", "得/ㄉㄜˊ", "得/ㄉㄟˇ", "得/ㄉㄜ˙",
    "長/ㄔㄤˊ", "長/ㄓㄤˇ", "重/ㄓㄨㄥˋ", "重/ㄔㄨㄥˊ",
    "行/ㄒㄧㄥˊ", "行/ㄏㄤˊ", "還/ㄏㄞˊ", "還/ㄏㄨㄢˊ",
    "發/ㄈㄚ", "發/ㄈㄚˇ", "覺/ㄐㄩㄝˊ", "覺/ㄐㄧㄠˋ",
    "數/ㄕㄨˋ", "數/ㄕㄨˇ", "好/ㄏㄠˇ", "好/ㄏㄠˋ",
    "分/ㄈㄣ", "分/ㄈㄣˋ", "間/ㄐㄧㄢ", "間/ㄐㄧㄢˋ",
)


class Ids(dict):
    def __missing__(self, char):
        return chr(UNK)


def extract_sentences(lines):
    for line in lines:
        for piece in BREAK.split(line):
            piece = DROP.sub("", piece)
            if len(piece) >= 2:
                yield piece


def encode_stream(part, ids, context_sep=False):
    if not context_sep:
        return "".join(chr(CLS) + text.translate(ids) + chr(SEP) for text in part)
    chunks = []
    previous = ""
    for text in part:
        encoded = text.translate(ids)
        if previous:
            prefix = previous[-MAX_CONTEXT_PREFIX:].translate(ids)
            chunks.append(chr(CLS) + prefix + chr(SEP) + encoded + chr(SEP))
        else:
            chunks.append(chr(CLS) + encoded + chr(SEP))
        previous = text
    return "".join(chunks)


def main():
    parser = argparse.ArgumentParser(description="Prepare character-level GPT-2 training binaries")
    parser.add_argument("out", type=Path, help="output directory for vocab.txt, train.bin, valid.bin")
    parser.add_argument("--min-count", type=int, default=DEFAULT_MIN_COUNT)
    parser.add_argument("--context-sep", action="store_true", help="emit [CLS] prev [SEP] cur [SEP] training pairs")
    parser.add_argument("--reading-tags", action="store_true", help="append polyphone reading-tag metadata table")
    args = parser.parse_args()

    args.out.mkdir(parents=True, exist_ok=True)
    texts = list(extract_sentences(sys.stdin))
    counts = collections.Counter()
    for text in texts:
        counts.update(text)
    chars = sorted(c for c, n in counts.items() if n >= args.min_count)
    vocab_tokens = list(SPECIALS) + chars
    if args.reading_tags:
        (args.out / "reading_tags.txt").write_text("\n".join(DEFAULT_POLYPHONE_TAGS) + "\n", encoding="utf-8")
    (args.out / "vocab.txt").write_text("".join(token + "\n" for token in vocab_tokens), encoding="utf-8")
    # Ids stay below the surrogate range, so each one is a single UTF-16 unit.
    if not (len(vocab_tokens) < 0xD800):
        raise AssertionError('Failed check: len(vocab_tokens) < 55296')
    ids = Ids({ord(c): chr(len(SPECIALS) + i) for i, c in enumerate(chars)})
    splits = (("train", [t for i, t in enumerate(texts) if i % 100]), ("valid", texts[::100]))
    for name, part in splits:
        stream = encode_stream(part, ids, context_sep=args.context_sep)
        np.frombuffer(stream.encode("utf-16-le"), dtype=np.uint16).tofile(args.out / f"{name}.bin")
        print(f"{name}: {len(part)} sentences, {len(stream)} ids")
    unknown = sum(n for c, n in counts.items() if n < args.min_count)
    print(f"vocabulary {len(vocab_tokens)}, {unknown} of {sum(counts.values())} characters unknown")


if __name__ == "__main__":
    main()
