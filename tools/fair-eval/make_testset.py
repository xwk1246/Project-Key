"""Builds the blind test set's rows (text only; annotate.py adds the readings) from the collected text.

Usage: python -I make_testset.py --input news formal news.jsonl 900 --input chat chat chat.txt 0 --corpora <dir> --moe <revised.xlsx> <concised.xlsx> --out rows.tsv

Every rule is fixed here, before any input method has seen a row:
  1. Units are clauses: text between punctuation marks. A clause that holds anything but CJK Unified Ideographs
     (U+4E00-U+9FFF), such as digits or Latin letters, is dropped whole rather than cut.
  2. A unit has 4 to 40 characters, and every character is a headword of the Ministry of Education dictionaries.
  3. Repeated units are kept once.
  4. Units of 10 characters or more that occur anywhere in Project Key's training text are dropped: every text file
     (TEXT_FILES) under the --corpora folders except the Japanese ones. A document with any such unit in Project Key's
     held-out files (reg_* files and everything under a reg folder, text it may have been checked against) is dropped whole. The other systems' training text is not available; their
     protection is that the text was published or written after their models were built.
  5. Each --input is one register (REGISTER PROFILE PATH N). With N above 0: at most 12 units per document, then a
     simple random sample of N. With N = 0: every unit left.
  A .jsonl input holds one document per line ({"url", "body"}); any other file holds one message per line.
  PROFILE (chat or formal) is the kind of app the register is typed in; run.py gives it to input methods that set
  themselves by app. The seed is SEED. text_before is the text before the unit in the same paragraph or message (at most 64 characters),
  for the run with context.
"""
import argparse
import json
import random
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python -I leaves the script's folder off sys.path
sys.dont_write_bytecode = True
import moe  # noqa: E402

SEED = 20261208
PER_RELEASE = 12
MIN_LEN, MAX_LEN, SEEN_LEN, CONTEXT = 4, 40, 10, 64
TEXT_FILES = {".txt", ".tsv", ".csv", ".json", ".jsonl"}
ESCAPE = re.compile(r"\\u([0-9a-fA-F]{4})")
HAN = re.compile(r"^[一-鿿]+$")
BREAK = re.compile(r"[，。！？；：、「」『』（）()《》〈〉【】…—─‧·・,.!?;:'\"“”‘’/\s]+")


def units(paragraph):
    """(text_before, clause) for each clause of a paragraph, punctuation kept in text_before."""
    pos = 0
    for piece in BREAK.split(paragraph):
        start = paragraph.find(piece, pos) if piece else pos
        pos = start + len(piece)
        if piece:
            yield paragraph[:start][-CONTEXT:], piece


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--input", nargs=4, action="append", required=True, metavar=("REGISTER", "PROFILE", "PATH", "N"))
    p.add_argument("--exclude", type=Path, nargs="*", default=[], help="earlier test sets: their sentences are not reused")
    p.add_argument("--prefix", default="", help="put before every id, to keep ids unique across sets")
    p.add_argument("--corpora", type=Path, nargs="+", required=True)
    p.add_argument("--moe", type=Path, nargs=2, required=True)
    p.add_argument("--out", type=Path, required=True)
    a = p.parse_args()
    table = moe.load(*a.moe)
    stats = {}

    inputs = [(register, profile, Path(path), int(n)) for register, profile, path, n in a.input]
    registers = [i[0] for i in inputs]
    if not (len(set(registers)) == len(registers)):
        raise AssertionError("one --input per register")
    if not (all(i[1] in ("chat", "formal") for i in inputs)):
        raise AssertionError("PROFILE is chat or formal")
    candidates = []  # (register, source, text_before, unit)
    for register, _, path, _ in inputs:
        for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            document = json.loads(line) if path.suffix == ".jsonl" else {"url": f"{path.name}:{n}", "body": line}
            for paragraph in document["body"].split("\n"):
                for before, unit in units(paragraph.strip()):
                    candidates.append((register, document["url"], before, unit))
    stats["clauses"] = {r: sum(c[0] == r for c in candidates) for r in registers}

    kept, seen = [], set()
    for path in a.exclude:  # sentences of earlier sets count as already seen
        seen |= {line.split("\t")[4] for line in path.read_text(encoding="utf-8").splitlines()[1:]}
    drop = {"not only Han": 0, "length": 0, "not in MOE": 0, "repeated": 0, "in Project Key's training text": 0}
    for c in candidates:
        unit = c[3]
        if not HAN.match(unit):
            drop["not only Han"] += 1
        elif not MIN_LEN <= len(unit) <= MAX_LEN:
            drop["length"] += 1
        elif any(ch not in table for ch in unit):
            drop["not in MOE"] += 1
        elif unit in seen:
            drop["repeated"] += 1
        else:
            seen.add(unit)
            kept.append(c)

    import ahocorasick  # pyahocorasick

    long_units = {c[3] for c in kept if len(c[3]) >= SEEN_LEN}
    automaton = ahocorasick.Automaton()
    for u in long_units:
        automaton.add_word(u, u)
    automaton.make_automaton()
    found, found_dev = set(), set()
    files = sorted(f for folder in a.corpora for f in folder.rglob("*") if f.suffix in TEXT_FILES and f.is_file() and not f.name.startswith("ja-"))
    for f in files:
        # reg: Project Key's own held-out text, collected the same days; a release found there may have been looked at.
        into = found_dev if f.name.startswith("reg_") or "reg" in f.parts else found
        with f.open(encoding="utf-8", errors="replace") as text:
            for line in text:
                if "\\u" in line:  # JSON written with escapes
                    line = ESCAPE.sub(lambda m: chr(int(m.group(1), 16)), line)
                for _, u in automaton.iter(line):
                    into.add(u)
        print(f"scanned {f}: {len(found)} + {len(found_dev)} units found so far", file=sys.stderr, flush=True)
    seen_releases = {c[1] for c in kept if c[3] in found_dev}
    drop["release in Project Key's held-out text"] = sum(c[1] in seen_releases for c in kept)
    kept = [c for c in kept if c[1] not in seen_releases]
    drop["in Project Key's training text"] = sum(c[3] in found for c in kept)
    kept = [c for c in kept if c[3] not in found]
    stats["dropped"] = drop
    stats["releases dropped"] = sorted(seen_releases)
    stats["files scanned"] = len(files)

    rng = random.Random(SEED)
    order = {id(c): i for i, c in enumerate(kept)}
    groups = {}
    for register, _, _, n in inputs:
        group = [c for c in kept if c[0] == register]
        if n:
            by_document = {}
            for c in group:
                by_document.setdefault(c[1], []).append(c)
            capped = [c for url in sorted(by_document) for c in rng.sample(by_document[url], min(PER_RELEASE, len(by_document[url])))]
            group = sorted(rng.sample(capped, min(n, len(capped))), key=lambda c: order[id(c)])
        groups[register] = group
    stats["eligible"] = {r: sum(c[0] == r for c in kept) for r in registers}
    stats["rows"] = {r: len(g) for r, g in groups.items()}

    with a.out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("id\tregister\tsource\ttext_before\tsentence\tprofile\n")  # sentence stays the fifth column: --exclude reads it there
        for register, profile, _, _ in inputs:
            for i, (_, source, before, unit) in enumerate(groups[register], 1):
                if not ("\t" not in before + source and "|" not in before):
                    raise AssertionError("Failed check: '\\t' not in before + source and '|' not in before")
                f.write(f"{a.prefix}{register}{i:04d}\t{register}\t{source}\t{before}\t{unit}\t{profile}\n")
    a.out.with_suffix(".stats.json").write_text(json.dumps(stats, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(stats, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
