#!/usr/bin/env python3
"""Runs JapaneseEval on a test set and scores it (PROTOCOL.md section 5).

Usage: run.py <JapaneseEval> <model dir> <rows.tsv> [--sentence-model japanese-sentence.bin] [--out outputs.tsv]

Each clause's kana is typed into an empty composer with no choice made, and its text compared with
the clause. Reports, per register and overall: sentence accuracy (exact match) and character
accuracy (1 - character edit distance / reference characters). A file listed in
tests/fair-ja/MANIFEST must match its SHA-256.
"""
import argparse
import csv
import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "corpus-evaluator"))
from evaluate import char_errors  # noqa: E402

MANIFEST = ROOT / "tests" / "fair-ja" / "MANIFEST"


def check_frozen(path):
    for line in MANIFEST.read_text().splitlines():
        digest, name = line.split()
        if name == path.name and hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            sys.exit(f"{path} does not match {MANIFEST}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("eval")
    parser.add_argument("models")
    parser.add_argument("rows", type=Path)
    parser.add_argument("--sentence-model")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()

    check_frozen(args.rows)
    with args.rows.open(encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))
    executable = Path(args.eval).resolve(strict=True)
    if not executable.is_file():
        parser.error("Expected a JapaneseEval executable file")
    command = [executable, args.models] + ([args.sentence_model] if args.sentence_model else [])
    feed = "".join(f"OK:\t{r['kana']}\t\tConversion Expected\t{r['sentence']}\n" for r in rows)
    done = subprocess.run(command, input=feed, capture_output=True, text=True, check=True)
    outputs = [line.split("\t")[2] for line in done.stdout.splitlines()]
    if not (len(outputs) == len(rows)):
        raise AssertionError("JapaneseEval skipped a row")

    totals = {}
    for row, output in zip(rows, outputs):
        for key in (row["register"], "all"):
            t = totals.setdefault(key, [0, 0, 0, 0])
            t[0] += 1
            t[1] += output == row["sentence"]
            t[2] += len(row["sentence"])
            t[3] += char_errors(row["sentence"], output)
    print("| register | clauses | sentence accuracy | character accuracy |\n|---|---|---|---|")
    for key, (n, right, chars, errors) in sorted(totals.items(), key=lambda kv: kv[0] == "all"):
        print(f"| {key} | {n} | {right / n:.1%} | {1 - errors / chars:.2%} |")
    if args.out:
        with args.out.open("w", encoding="utf-8") as f:
            f.write("id\tsentence\toutput\n")
            for row, output in zip(rows, outputs):
                f.write(f"{row['id']}\t{row['sentence']}\t{output}\n")


if __name__ == "__main__":
    main()
