#!/usr/bin/env python3
"""Cuts collected Japanese text into clauses and samples the test set (PROTOCOL.md section 3).

Usage: make_testset.py --corpus <training text>... --seed N [--wiki articles.jsonl --wiki-rows N]
                       [--written NAME=FILE ... --written-rows N] > rows.tsv

A clause is a run of the characters the composer converts (prepare_japanese.py's class), 6 to 30 of
them, with at least one kanji. Clauses of 10 or more characters that occur in the training text are
dropped. Each article gives at most three clauses and each written message all of its own. Writes
id, register, source, sentence, and the proposed reading (readings.py) in hiragana.
"""
import argparse
import json
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "lm-trainer"))
from prepare_japanese import BREAK  # noqa: E402
from readings import propose  # noqa: E402

KANJI = re.compile(r"[㐀-鿿豈-﫿々]")
PER_ARTICLE = 3


def clauses(text):
    return [c for c in BREAK.split(text) if 6 <= len(c) <= 30 and KANJI.search(c)]


def in_corpus(candidates, corpus):
    """The clauses of 10 or more characters that occur anywhere in the corpus files: grep finds the lines, then each clause is looked for in them."""
    long = sorted({c for c in candidates if len(c) >= 10})
    if not long:
        return set()
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".txt") as patterns:
        patterns.write("\n".join(long) + "\n")
        patterns.flush()
        result = subprocess.run(["/usr/bin/grep", "-hFf", patterns.name, "--", *corpus], capture_output=True, text=True, check=False)
        if result.returncode != 1:
            result.check_returncode()
        lines = result.stdout
    return {c for c in long if c in lines}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--corpus", nargs="+", required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--wiki")
    parser.add_argument("--wiki-rows", type=int, default=300)
    parser.add_argument("--written", nargs="*", default=[], help="NAME=FILE, one message per line")
    parser.add_argument("--written-rows", type=int, default=100, help="per writer")
    parser.add_argument("--prefix", default="")
    args = parser.parse_args()

    groups = []  # (register, name, [(source, clause)])
    if args.wiki:
        rows = []
        for line in open(args.wiki, encoding="utf-8"):
            article = json.loads(line)
            for c in clauses(article["text"])[:PER_ARTICLE]:
                rows.append((article["url"], c))
        groups.append(("wiki", "wiki", rows, args.wiki_rows))
    for spec in args.written:
        name, path = spec.split("=", 1)
        rows = [(f"written:{name}:{n}", c) for n, line in enumerate(open(path, encoding="utf-8"), 1) for c in clauses(line)]
        groups.append(("written", name, rows, args.written_rows))

    seen = in_corpus([c for *_, rows, _ in groups for _, c in rows], args.corpus)
    rng = random.Random(args.seed)
    print("id\tregister\tsource\tsentence\tkana")
    stats = {}
    for register, name, rows, limit in groups:
        unique, taken = [], set()
        for source, c in rows:
            if c not in seen and c not in taken:
                taken.add(c)
                unique.append((source, c))
        readable = [(s, c, k) for s, c in unique if (k := propose(c))]
        sample = rng.sample(readable, min(limit, len(readable)))
        stats[name] = {"clauses": len(rows), "in_corpus": sum(c in seen for _, c in rows), "unreadable": len(unique) - len(readable), "rows": len(sample)}
        for n, (source, c, kana) in enumerate(sample, 1):
            print(f"{args.prefix}{name}{n:04d}\t{register}\t{source}\t{c}\t{kana}")
    print(json.dumps(stats, ensure_ascii=False), file=sys.stderr)


if __name__ == "__main__":
    main()
