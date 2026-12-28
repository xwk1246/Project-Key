"""Checks a dictionary (data.txt) before it ships, for the faults that reached McBopomofo's users:

- rows out of order: ParselessPhraseDB binary-searches the readings by their bytes, so a row out of
  place is never found;
- a word's syllable with no character of its own (McBopomofo #601): typing it beeps and clears
  the composition;
- common characters fallen off the first page (McBopomofo #910, 一ˋ's 議 on page 12);
- common words that lose to their own characters (McBopomofo #889, a score formula broken in a
  Python 3 port), so the sentence is typed character by character;
- optional --reported <reported-terms.tsv>: curated reachability regression guard;
- optional --rejected <rejected-terms.tsv>: curated drop/floor regression guard;
- optional --punctuation <standard-punctuation.txt>: its marks come first, in its order.

Usage: check-dictionary.py [--reported FILE] [--rejected FILE] [--punctuation FILE] <data.txt>...
(exits 1 on the first file with a fault)
"""
import argparse
import math
import re
import sys

# reading: characters that must be among its first FIRST_PAGE words.
FIRST_PAGE = 9
FLOOR = -6.8
ZHUYIN_READING = re.compile(r"^[ㄅ-ㄩˊˇˋ˙]+(?:-[ㄅ-ㄩˊˇˋ˙]+)*$")
COMMON = {
    "ㄧˋ": "意議義易藝億益",
    "ㄕˋ": "是事市式世士識",
    "ㄉㄜ˙": "的",
    "ㄨㄛˇ": "我",
    "ㄋㄧˇ": "你",
    "ㄊㄚ": "他她它",
    "ㄓㄜˋ": "這",
    "ㄧㄡˇ": "有",
    "ㄅㄨˋ": "不部步",
    "ㄗㄞˋ": "在再",
    "ㄖㄣˊ": "人",
    "ㄌㄜ˙": "了",
    "ㄇㄣ˙": "們",
    "ㄉㄚˋ": "大",
    "ㄓㄨㄥ": "中",
    "ㄍㄨㄛˊ": "國",
    "ㄕㄤˋ": "上",
    "ㄒㄧㄚˋ": "下",
    "ㄏㄠˇ": "好",
    "ㄧ": "一",
    "ㄐㄧ": "機基",
    "ㄕˊ": "時十實",
    "ㄒㄧㄥ": "星興",
}
# Words whose score must beat the best characters of their syllables.
WORDS = ["面試", "電腦", "時間", "公司", "問題", "學校", "政府", "台灣", "工作", "時候", "知道", "我們", "程式", "資料", "朋友"]


def check_reported(reported_path, rows):
    faults = []
    by_word = {}
    for reading, entries in rows.items():
        if reading.startswith("_"):
            continue
        for score, word in entries:
            by_word.setdefault(word, {})[reading] = score
    with open(reported_path, encoding="utf-8") as f:
        for number, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            word = cols[0].strip()
            explicit = cols[1].strip() if len(cols) >= 3 and ZHUYIN_READING.match(cols[1].strip()) else ""
            if not word:
                continue
            if word not in by_word:
                faults.append(f"reported {reported_path}:{number}: {word} is missing from dictionary")
            elif explicit and explicit not in by_word[word]:
                faults.append(f"reported {reported_path}:{number}: {word} ({explicit}) is missing from dictionary")
    return faults


def check_rejected(rejected_path, rows):
    faults = []
    lookup = {}
    for reading, entries in rows.items():
        for score, word in entries:
            lookup[(reading, word)] = max(score, lookup.get((reading, word), -math.inf))
    with open(rejected_path, encoding="utf-8") as f:
        for number, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            if len(cols) < 3 or cols[2].strip() not in ("drop", "floor"):
                faults.append(f"rejected {rejected_path}:{number}: invalid row format")
                continue
            reading, word, action = cols[0].strip(), cols[1].strip(), cols[2].strip()
            score = lookup.get((reading, word))
            if action == "drop" and score is not None:
                faults.append(f"rejected {rejected_path}:{number}: {reading} {word} ({score:.2f}) should be dropped")
            elif action == "floor" and score is not None and score > FLOOR + 1e-6:
                faults.append(f"rejected {rejected_path}:{number}: {reading} {word} ({score:.2f}) exceeds floor {FLOOR}")
    return faults


def read_punctuation(path):
    """{reading: its marks in file order, each once}. The full-width space is a mark, so only ' ' separates."""
    marks = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("_"):
                reading, mark, _ = line.split(" ")
                marks.setdefault(reading, {})[mark] = None
    return {reading: list(found) for reading, found in marks.items()}


def check_punctuation(punctuation_path, data_path):
    data, listed = read_punctuation(data_path), read_punctuation(punctuation_path)
    if not listed:
        return [f"{punctuation_path} lists no punctuation"]
    return [f"{reading}: {' '.join(data.get(reading, []))} does not start with {' '.join(marks)}"
            for reading, marks in listed.items() if data.get(reading, [])[:len(marks)] != marks]


def check(path, reported_path=None, rejected_path=None, punctuation_path=None):
    faults, rows, readings = [], {}, []
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            fields = line.split()
            if line.startswith("#") or len(fields) < 3:
                continue
            reading, word, score = fields[0], fields[1], float(fields[2])
            if readings and reading.encode() < readings[-1].encode():
                faults.append(f"line {number}: {reading} sorts before {readings[-1]}")
            readings.append(reading)
            rows.setdefault(reading, []).append((score, word))
    for words in rows.values():
        words.sort(reverse=True)
    best = {reading: words[0][0] for reading, words in rows.items() if "-" not in reading}

    lone = {s for reading in rows if reading[0] != "_" for s in reading.split("-") if s not in best}
    for syllable in sorted(lone):
        example = next(w for r, ws in rows.items() if syllable in r.split("-") for _, w in ws)
        faults.append(f"{syllable} (in {example}) has no character of its own: typing it beeps")

    for reading, characters in COMMON.items():
        page = [w for _, w in rows.get(reading, [])[:FIRST_PAGE]]
        for c in characters:
            if c not in page:
                faults.append(f"{reading}: {c} is not on the first page ({''.join(page)})")

    for word in WORDS:
        found = [(r, s) for r, ws in rows.items() for s, w in ws if w == word]
        if not found:
            faults.append(f"{word} is missing")
            continue
        reading, score = max(found, key=lambda x: x[1])
        characters = sum(best.get(s, -99) for s in reading.split("-"))
        if score <= characters:
            faults.append(f"{word} {score:.2f} loses to its characters {characters:.2f}")

    if reported_path:
        faults.extend(check_reported(reported_path, rows))
    if rejected_path:
        faults.extend(check_rejected(rejected_path, rows))
    if punctuation_path:
        faults.extend(check_punctuation(punctuation_path, path))
    return faults


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reported", help="Path to reported-terms.tsv reachability guard")
    parser.add_argument("--rejected", help="Path to rejected-terms.tsv rejection/floor guard")
    parser.add_argument("--punctuation", help="Path to standard-punctuation.txt candidate order guard")
    parser.add_argument("dictionaries", nargs="+", help="data.txt files to check")
    args = parser.parse_args()
    failed = False
    for path in args.dictionaries:
        faults = check(path, args.reported, args.rejected, args.punctuation)
        print(f"{path}: {'ok' if not faults else f'{len(faults)} faults'}")
        for fault in faults[:50]:
            print("  " + fault)
        failed |= bool(faults)
    sys.exit(1 if failed else 0)
