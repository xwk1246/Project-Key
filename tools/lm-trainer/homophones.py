#!/usr/bin/env python3
"""Picks corpus sentences so that words typed with the same keys are seen equally often.

Usage: homophones.py <data.txt> [--per-word N] [--min-count N] < corpus > text

A corpus has 定位 many times as often as 訂位, so a model trained on it reads
很難訂位 as 很難定位: it has learned which word is common, not where each one
belongs. For every reading that two or more words of the dictionary share, this
keeps up to N sentences per word (a rare word's are repeated, at most three
times), which a model is then fine-tuned on beside its own corpus (train.py --init).
Sentences are cut as prepare.py cuts them. Self-check: homophones.py --test
"""
import argparse
import collections
import random
import sys

from prepare import extract_sentences

MAX_WORD = 4


def homophone_words(lines):
    """Words of 2 to MAX_WORD Han characters whose reading another such word has."""
    by_reading = collections.defaultdict(set)
    for line in lines:
        parts = line.split()
        if len(parts) == 3 and 2 <= len(parts[1]) <= MAX_WORD and all("一" <= c <= "鿿" for c in parts[1]):
            by_reading[parts[0]].add(parts[1])
    return {reading: words for reading, words in by_reading.items() if len(words) > 1}


def sample(sentences, groups, per_word, min_count, rng):
    words = {word for group in groups.values() for word in group}
    firsts = {word[0] for word in words}
    counts = collections.Counter()
    kept = collections.defaultdict(list)
    for sentence in sentences:
        for i, char in enumerate(sentence):
            if char not in firsts:
                continue
            for length in range(2, min(MAX_WORD, len(sentence) - i) + 1):
                word = sentence[i:i + length]
                if word in words:
                    counts[word] += 1
                    if len(kept[word]) < per_word:
                        kept[word].append(sentence)
                    elif rng.randrange(counts[word]) < per_word:  # reservoir: every sentence as likely
                        kept[word][rng.randrange(per_word)] = sentence
    for group in groups.values():
        seen = [word for word in group if counts[word] >= min_count]
        if len(seen) < 2:
            continue  # nothing to tell apart
        for word in seen:
            repeats = min(3, -(-per_word // len(kept[word])))
            for _ in range(repeats):
                yield from kept[word]


def test():
    groups = homophone_words(["ㄉㄧㄥˋ-ㄨㄟˋ 定位 -4", "ㄉㄧㄥˋ-ㄨㄟˋ 訂位 -5", "ㄇㄠ 貓 -3", "ㄏㄠˇ-ㄔ 好吃 -4"])
    if not (list(groups.values()) == [{"定位", "訂位"}]):
        raise AssertionError("Failed check: list(groups.values()) == [{'定位', '訂位'}]")
    out = list(sample(["衛星定位很準"] * 10 + ["餐廳很難訂位", "今天很好吃"], groups, 4, 1, random.Random(0)))
    if not (out.count("衛星定位很準") == 4 and out.count("餐廳很難訂位") == 3 and "今天很好吃" not in out):
        raise AssertionError("Failed check: out.count('衛星定位很準') == 4 and out.count('餐廳很難訂位') == 3 and ('今天很好吃' not in out)")
    if list(sample(["衛星定位很準"], groups, 4, 1, None)):
        raise AssertionError("A reading with only one observed word must not produce pairs")
    print("ok")


def main():
    if "--test" in sys.argv:
        return test()
    parser = argparse.ArgumentParser()
    parser.add_argument("data")
    parser.add_argument("--per-word", type=int, default=150)
    parser.add_argument("--min-count", type=int, default=5)
    args = parser.parse_args()
    groups = homophone_words(open(args.data, encoding="utf-8"))
    for sentence in sample(extract_sentences(sys.stdin), groups, args.per_word, args.min_count, random.Random(0)):
        print(sentence)


if __name__ == "__main__":
    main()
