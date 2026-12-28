"""Readings for the blind test set: an automatic proposal, two independent verifiers, an adjudicator where they differ.

  python -I -X utf8 readings.py propose rows.tsv --proposal p.jsonl --moe <revised.xlsx> <concised.xlsx>
  python -I -X utf8 readings.py agree   rows.tsv --proposal p.jsonl --v1 a*.jsonl --v2 b*.jsonl --disagreements d.jsonl --moe ...
  python -I -X utf8 readings.py apply   rows.tsv --proposal p.jsonl --v1 ... --v2 ... --adjudication j.jsonl \
                                        --out <testset.tsv> --typed <typed.tsv> --moe ...

The authority is the Ministry of Education dictionaries (moe.py), which none of the systems under test wrote.
The proposal: segment the sentence by forward and by backward longest match over the dictionaries' headwords; a syllable
whose covering words give one reading takes it (B). Where they allow several, the reading of annotator A
(tools/corpus-evaluator/annotate.py, McBopomofo's lexicon) is taken if it is among them; otherwise the syllable is open.
Two verifiers then read every sentence independently and write {"sentence", "zhuyin"}: the reading the dictionaries
give the word in this sense, neutral tones included. Every syllable must be one the dictionaries list for its
character; files that break this are refused. Where the two differ, an adjudicator writes {"sentence", "i", "reading"}.
apply writes the main test set (the dictionary convention) and a secondary one in which neutral-tone syllables are typed
with the full tone A gives (typed_form), and records both in MANIFEST (SHA-256), which run.py checks.
"""
import argparse
import csv
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "corpus-evaluator"))
sys.dont_write_bytecode = True
import annotate as mcb  # noqa: E402  (tools/corpus-evaluator/annotate.py)

MAX_WORD = 8


def longest_match(sentence, table, backward=False):
    words, s = [], sentence[::-1] if backward else sentence
    i = 0
    while i < len(s):
        for n in range(min(MAX_WORD, len(s) - i), 0, -1):
            w = s[i:i + n][::-1] if backward else s[i:i + n]
            if n == 1 or w in table:
                words.append(w)
                i += n
                break
    return words[::-1] if backward else words


def options(sentence, table):
    """Per character, the readings B allows: the union over both segmentations of the covering word's readings."""
    allowed = [set() for _ in sentence]
    for backward in (False, True):
        pos = 0
        for w in longest_match(sentence, table, backward):
            readings = [r for r, kind in table[w] if kind == "正"]  # the entries' own readings; variants only in moe_all
            for r in readings or [r for r, _ in table[w]]:
                for k, syl in enumerate(r.split()):
                    allowed[pos + k].add(syl)
            pos += len(w)
    return allowed


def listed(sentence, i, table):
    """Every reading the dictionaries give the character at i: its own entries, and its syllable in every headword of the
    sentence that covers i (謝謝 gives 謝 ㄒㄧㄝ˙, which 謝 alone does not list)."""
    out = [rd for rd, _ in table[sentence[i]]]
    for a in range(max(0, i - MAX_WORD + 1), i + 1):
        for b in range(max(i + 1, a + 2), min(len(sentence), a + MAX_WORD) + 1):
            for rd, _ in table.get(sentence[a:b], []):
                syl = rd.split()[i - a]
                if syl not in out:
                    out.append(syl)
    return out


def read_rows(path):
    with path.open(encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))


def read_jsonl(path):
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]


def write_jsonl(path, items):
    path.write_text("".join(json.dumps(x, ensure_ascii=False) + "\n" for x in items), encoding="utf-8")


def propose(rows, table, lexicon):
    """The automatic proposal and, per sentence, every character the dictionaries read more than one way."""
    out, counts = [], {"syllables": 0, "single": 0, "a_in_context": 0, "open": 0}
    for r in rows:
        s = r["sentence"]
        za = mcb.annotate(s, *lexicon)[0].split()
        if not (len(za) == len(s)):
            raise AssertionError((r["id"], s, za))
        syls, open_, poly = [], [], {}
        for i, (ch, a_syl, allowed) in enumerate(zip(s, za, options(s, table))):
            counts["syllables"] += 1
            every = listed(s, i, table)
            if len(every) > 1:
                poly[str(i)] = every
            if len(allowed) == 1:  # the covering word has one reading: B decides, whatever A says
                counts["single"] += 1
                syls.append(next(iter(allowed)))
            elif a_syl in allowed:
                counts["a_in_context"] += 1
                syls.append(a_syl)
            else:
                counts["open"] += 1
                open_.append(i)
                syls.append(sorted(allowed)[0])
        out.append({"sentence": s, "text_before": r["text_before"], "proposal": " ".join(syls), "polyphonic": poly,
                    "open": open_})
    return out, counts


def decisions(proposal, paths, by_sentence, table):
    """A verifier's readings: the proposal with its corrections {"sentence", "i", "reading"} applied. Every open syllable
    must have a line; every reading must be one the dictionaries list for the character. Sentences that are not in the
    test set (dropped after the verifier saw them) are ignored."""
    got = {p["sentence"]: p["proposal"].split() for p in proposal if p["sentence"] in by_sentence}
    must = {(p["sentence"], i) for p in proposal if p["sentence"] in by_sentence for i in p["open"]}
    name = "+".join(p.name for p in paths)
    for d in (d for path in paths for d in read_jsonl(path)):
        s, i, syl = d["sentence"], int(d["i"]), d["reading"]
        if s not in got:
            continue
        if not 0 <= i < len(s) or syl not in listed(s, i, table):
            sys.exit(f"{name}: {s} [{i}]: {syl} is not a dictionary reading of that character")
        got[s][i] = syl
        must.discard((s, i))
    if set(got) != set(by_sentence):
        sys.exit(f"{name}: the proposal does not cover the test set")
    if must:
        sys.exit(f"{name}: {len(must)} open syllables left undecided, e.g. {next(iter(must))}")
    return got


def typed_form(syls, sentence, a_syls, table):
    """The secondary convention: a neutral-tone syllable is typed with the full tone annotator A gives, when the
    dictionaries list that tone for the character (謝謝 ㄒㄧㄝˋ ㄒㄧㄝ˙ -> ㄒㄧㄝˋ ㄒㄧㄝˋ; 的 ㄉㄜ˙ stays)."""
    return [a_syl if syl.endswith("˙") and not a_syl.endswith("˙") and a_syl in listed(sentence, i, table) else syl
            for i, (syl, a_syl) in enumerate(zip(syls, a_syls))]


def concise_first(syls, sentence, revised, concised):
    """Where both dictionaries have a word and read it differently, the 簡編本's reading: a span read
    with a 重編本-only reading becomes the 簡編本's, when the 簡編本 gives that word exactly one (市場 ㄕˋ ㄔㄤˊ ->
    ㄕˋ ㄔㄤˇ, 認識 ㄖㄣˋ ㄕ˙ -> ㄖㄣˋ ㄕˋ). Longer words first; returns the new readings and the swaps made."""
    out, done, swaps = list(syls), set(), []
    # words only: a character's own entries differ in what they file where (簡編本 lists 台 only as ㄧˊ, ㄊㄞˊ under 臺)
    for n in range(min(MAX_WORD, len(sentence)), 1, -1):
        for a in range(len(sentence) - n + 1):
            w, span = sentence[a:a + n], range(a, a + n)
            short = {r for r, _ in concised.get(w, [])}
            if len(short) != 1 or done & set(span):
                continue
            now = " ".join(out[a:a + n])
            if now not in short and now in {r for r, _ in revised.get(w, [])}:
                (new,) = short
                out[a:a + n] = new.split()
                done |= set(span)
                swaps.append((w, now, new))
    return out, swaps


def write_testset(path, rows, zhuyin):
    with path.open("w", encoding="utf-8", newline="\n") as f:
        extra = ["profile"] if rows and "profile" in rows[0] else []  # the first sets have no profile column and keep their hashes
        f.write("\t".join(["id", "register", "source", "text_before", "sentence", "zhuyin"] + extra) + "\n")
        for r in rows:
            f.write("\t".join([r["id"], r["register"], r["source"], r["text_before"], r["sentence"], " ".join(zhuyin[r["sentence"]])] + [r[k] for k in extra]) + "\n")
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    import moe

    p = argparse.ArgumentParser()
    p.add_argument("mode", choices=["propose", "agree", "apply"])
    p.add_argument("rows", type=Path)
    p.add_argument("--moe", type=Path, nargs=2, required=True)
    p.add_argument("--proposal", type=Path, required=True)
    p.add_argument("--v1", type=Path, nargs="+", help="first verifier's corrections")
    p.add_argument("--v2", type=Path, nargs="+", help="second verifier's corrections")
    p.add_argument("--disagreements", type=Path, help="agree: where the verifiers differ, for the adjudicator")
    p.add_argument("--adjudication", type=Path, nargs="+", help="apply: the adjudicator's decisions")
    p.add_argument("--out", type=Path, help="apply: the test set (dictionary convention)")
    p.add_argument("--typed", type=Path, help="apply: the secondary test set (full tones as typed)")
    a = p.parse_args()
    table = moe.load(*a.moe)
    rows = read_rows(a.rows)
    by_sentence = {r["sentence"]: r for r in rows}
    if not (len(by_sentence) == len(rows)):
        raise AssertionError("sentences must be unique")

    if a.mode == "propose":
        out, counts = propose(rows, table, mcb.load_lexicon(mcb.fetch_data()))
        write_jsonl(a.proposal, out)
        print(json.dumps(counts), f"-> {a.proposal}")
        return

    proposal = read_jsonl(a.proposal)
    v1 = decisions(proposal, a.v1, by_sentence, table)
    v2 = decisions(proposal, a.v2, by_sentence, table)
    diff = {s: [i for i, (x, y) in enumerate(zip(v1[s], v2[s])) if x != y] for s in by_sentence}

    if a.mode == "agree":
        poly = [(s, i) for s in by_sentence for i in range(len(s)) if len(listed(s, i, table)) > 1]
        disagreements = [{"sentence": s, "text_before": by_sentence[s]["text_before"],
                          "positions": [{"i": i, "char": s[i], "readings": sorted({v1[s][i], v2[s][i]}),
                                         "listed": listed(s, i, table)} for i in diff[s]]}
                         for s in by_sentence if diff[s]]
        write_jsonl(a.disagreements, disagreements)
        stats = {"sentences": len(rows), "sentences_identical": len(rows) - len(disagreements),
                 "polyphonic_syllables": len(poly), "polyphonic_identical": sum(v1[s][i] == v2[s][i] for s, i in poly),
                 "syllables_differing": sum(map(len, diff.values()))}
        print(json.dumps(stats), f"-> {a.disagreements}")
        return

    final = {s: list(v1[s]) for s in by_sentence}
    settled = {(d["sentence"], int(d["i"])): d["reading"] for path in a.adjudication or [] for d in read_jsonl(path)}
    for s, positions in diff.items():
        for i in positions:
            if (s, i) not in settled:
                sys.exit(f"{s} [{i}]: no reading decided between {v1[s][i]} and {v2[s][i]}")
    # every adjudicated position, including ones reviewed after a guideline change where the verifiers agreed;
    # a later file overrides an earlier one
    for (s, i), choice in settled.items():
        if s in final:
            if choice not in listed(s, i, table):
                sys.exit(f"{s} [{i}]: {choice} is not a dictionary reading of {s[i]}")
            final[s][i] = choice
    revised, concised = moe.load(a.moe[0]), moe.load(a.moe[1])
    swaps = []
    for s in final:
        final[s], made = concise_first(final[s], s, revised, concised)
        swaps += [(s, *m) for m in made]
    write_jsonl(a.proposal.with_name(a.out.stem + ".concise-swaps.jsonl"),[{"sentence": s, "word": w, "revised": r, "concised": c} for s, w, r, c in swaps])
    print(f"{len(swaps)} spans read as the 簡編本 reads them")
    for s, syls in final.items():  # the proposal's own syllables too
        bad = [i for i, syl in enumerate(syls) if syl not in listed(s, i, table)]
        if bad:
            raise AssertionError((s, bad, syls))
    lexicon = mcb.load_lexicon(mcb.fetch_data())
    typed = {s: typed_form(final[s], s, mcb.annotate(s, *lexicon)[0].split(), table) for s in by_sentence}
    manifest_path = a.out.with_name("MANIFEST")
    entries = {}  # other sets already frozen in this folder keep their lines
    if manifest_path.exists():
        entries = {line.split("  ", 1)[1]: line for line in manifest_path.read_text(encoding="utf-8").splitlines() if "  " in line}
    for path, readings in ((a.out, final), (a.typed, typed)):
        entries[path.name] = f"{write_testset(path, rows, readings)}  {path.name}"
    manifest = "".join(entries[name] + "\n" for name in sorted(entries))
    manifest_path.write_text(manifest, encoding="utf-8", newline="\n")
    changed = sum(x != y for s in by_sentence for x, y in zip(final[s], typed[s]))
    print(f"{len(rows)} rows -> {a.out.name}, {a.typed.name} ({changed} syllables typed with a full tone); MANIFEST:\n{manifest}")


if __name__ == "__main__":
    main()
