#!/usr/bin/env python3
"""Sentences the engine gets wrong without its sentence model, each beside what it wrote, for contrast.py.

Usage: engine_pairs.py <data.txt> <projectkey adapter> <bigram.bin> [--skip FILE]... < text > right TAB wrong

contrast.py's own wrong sentences swap one word at random. These are the mistakes the sentence model is there to
undo: each sentence (cut as prepare.py cuts them) is typed by its likeliest reading, and kept when the words
models alone write another sentence of the same sounds (再過兩天 as 在過兩天). A line of a --skip file that holds
a sentence takes it out, so evaluation sentences are not trained on.
"""
import collections
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "corpus-evaluator"))
from contrast import SAME
from evaluate import KEY_OF, to_keys
from prepare import extract_sentences

MAX_WORD, MIN_LENGTH, MAX_LENGTH, JOBS = 8, 4, 30, 6


def main():
    args = [a for a in sys.argv[1:] if a != "--skip"]
    data, adapter, bigram, skip_files = args[0], args[1], args[2], args[3:]
    adapter = Path(adapter).resolve(strict=True)
    best, sounds = {}, collections.defaultdict(set)  # word -> (score, reading); character -> its syllables
    for line in open(data, encoding="utf-8"):
        parts = line.split()
        if len(parts) != 3 or parts[0].startswith("_") or not all(s in KEY_OF for s in parts[0].replace("-", "")):
            continue
        reading, word, score = parts[0], parts[1], float(parts[2])
        syllables = reading.split("-")
        if len(syllables) != len(word) or len(word) > MAX_WORD:
            continue
        if word not in best or score > best[word][0]:
            best[word] = (score, syllables)
        for char, syllable in zip(word, syllables):
            sounds[char].add(syllable)
    skip = "\n".join(open(f, encoding="utf-8", errors="ignore").read() for f in skip_files)

    def reading_of(sentence):
        syllables, at = [], 0
        while at < len(sentence):
            for length in range(min(MAX_WORD, len(sentence) - at), 0, -1):
                found = best.get(sentence[at:at + length])
                if found:
                    syllables += found[1]
                    at += length
                    break
            else:
                return None
        return " ".join(syllables)

    sentences, seen = [], set()
    for sentence in extract_sentences(sys.stdin):
        if MIN_LENGTH <= len(sentence) <= MAX_LENGTH and sentence not in seen and sentence not in skip:
            seen.add(sentence)
            reading = reading_of(sentence)
            if reading:
                sentences.append((sentence, to_keys(reading)))
    print(len(sentences), "sentences", file=sys.stderr, flush=True)

    def typed(chunk):
        keys = "".join(k + "\n" for _, k in chunk).encode()
        out = subprocess.run([adapter, data, bigram], input=keys, capture_output=True, check=True, env={**os.environ, "PK_NO_SENTENCE": "1"})
        return [line.split("\t")[1] if "\t" in line else "" for line in out.stdout.decode("utf-8").splitlines()]

    size = max(1, len(sentences) // JOBS + 1)
    chunks = [sentences[i:i + size] for i in range(0, len(sentences), size)]
    with ThreadPoolExecutor(JOBS) as pool:
        outputs = [text for texts in pool.map(typed, chunks) for text in texts]
    if not (len(outputs) == len(sentences)):
        raise AssertionError("the adapter answered fewer lines than it was given")
    pairs = 0
    for (sentence, _), wrong in zip(sentences, outputs):
        differs = [(a, b) for a, b in zip(sentence, wrong) if a != b]
        # Of the same sounds, and not only another way to write the same word (他/她).
        if len(wrong) == len(sentence) and differs and all(sounds[a] & sounds[b] for a, b in differs) and \
                not all(any(a in group and b in group for group in SAME) for a, b in differs):
            print(sentence, wrong, sep="\t")
            pairs += 1
    print(pairs, "pairs", file=sys.stderr)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    main()
