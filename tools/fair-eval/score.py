"""Scores the systems' outputs on the frozen test set, with intervals and paired tests.

  python -I score.py <testset.tsv> <results dir> [--adjudicated adjudications.jsonl] [--sheet sheet.jsonl]

<results dir> holds one <system>.tsv per system (run.py's output). Measures, all fixed before the runs:
  - sentence accuracy: the output equals the reference once spellings the Ministry of Education dictionary accepts
    either way are folded: evaluate.py's VARIANTS, the characters 嘗周臺裏 → 嚐週台裡, and with --variants the
    dictionary's 也作/亦作 pairs that share a reading. Pronouns are not folded. The strict figure without folding is also given;
  - character error rate (CER): edit operations against the reference over reference characters;
  - with --adjudicated, accuracy that also counts outputs a blind judge accepted as correct.
95% intervals: Wilson for one proportion; paired bootstrap (10,000 resamples of rows) for differences and error ratios.
Also given: the mean of the registers' accuracies (各類平均), and accuracy by sentence length.
Paired tests: exact McNemar on sentence correctness, Holm-adjusted over the system pairs.
--sheet writes every distinct wrong (reference, output) pair, shuffled and without system names, for the blind judge.
"""
import argparse
import csv
import json
import math
import random
import sys
from itertools import combinations
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "corpus-evaluator"))
sys.dont_write_bytecode = True
from evaluate import accept_variants, char_errors, mcnemar_exact_p  # noqa: E402

SEED, RESAMPLES = 20261208, 10000
LENGTHS = [(4, 8), (9, 16), (17, 40)]  # sentence length slices, in characters
# Character folds of 善解's lenient judge, without its pronoun folds (他/她/它/牠, 你/妳 is a choice the context decides).
FOLD = str.maketrans("嘗周臺裏", "嚐週台裡")
NAMES = {"projectkey": "Project Key", "shanjie": "善解", "zeroc": "0c", "bopomola": "善解（BopoMola）",
         "lingxi": "0c（靈犀注音）", "zingime": "晶晶", "vchewing": "唯音", "mcbopomofo": "小麥注音",
         "plainbopomofo": "簡單注音", "chewing": "超注音", "bpmhalf": "ㄅ半注音", "apple": "macOS 內建注音",
         "bopomola-chat": "善解（聊天設定）", "bopomola-formal": "善解（書面設定）", "taipo": "Taipo", "chiakey": "千秋",
         "ruhi": "如喜", "gouge": "狗哥智慧輸入法", "zhiyin": "知音", "llavon": "拉風輸入法",
         "vchewing-5.2.3": "唯音 5.2.3（原廠辭典）", "vchewing-5.2.3-pksm": "唯音 5.2.3 + Project Key DOTF",
         "vchewing-5.2.3-sjtl": "唯音 5.2.3 + 善解 1.3.0 DOTF"}


def name(s):
    return NAMES.get(s, s)


def read_tsv(path):
    with path.open(encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))


def wilson(k, n, z=1.959964):
    if n == 0:
        return 0.0, 0.0
    p = k / n
    centre = (p + z * z / (2 * n)) / (1 + z * z / n)
    half = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / (1 + z * z / n)
    return centre - half, centre + half


def bootstrap(n, stat, rng):
    """Percentile interval of stat(indices) over RESAMPLES resamples of range(n)."""
    values = sorted(stat([rng.randrange(n) for _ in range(n)]) for _ in range(RESAMPLES))
    return values[int(0.025 * RESAMPLES)], values[int(0.975 * RESAMPLES) - 1]


def holm(pvalues):
    order = sorted(range(len(pvalues)), key=pvalues.__getitem__)
    adjusted, running = [0.0] * len(pvalues), 0.0
    for rank, i in enumerate(order):
        running = max(running, min(1.0, (len(pvalues) - rank) * pvalues[i]))
        adjusted[i] = running
    return adjusted


def main():
    p = argparse.ArgumentParser()
    p.add_argument("testset", type=Path)
    p.add_argument("results", type=Path)
    p.add_argument("--adjudicated", type=Path)
    p.add_argument("--sheet", type=Path)
    p.add_argument("--variants", type=Path, help="善解's eval/variants.tsv (MOE 也作/亦作 pairs that share a reading)")
    a = p.parse_args()
    table = {}
    if a.variants:
        for line in a.variants.read_text(encoding="utf-8-sig").splitlines():
            if "\t" in line and not line.startswith("#"):
                v, standard = line.split("\t")[:2]
                table[v.translate(FOLD)] = standard.translate(FOLD)
    longest = sorted(table, key=len, reverse=True)

    def norm(text):
        text = text.translate(FOLD)
        for v in longest:
            if v in text:
                text = text.replace(v, table[v])
        return text

    rows = read_tsv(a.testset)
    systems = sorted((f.stem for f in a.results.glob("*.tsv")), key=lambda s: (s != "projectkey", s))
    out = {s: {r["id"]: r["output"] for r in read_tsv(a.results / f"{s}.tsv")} for s in systems}
    for s in systems:
        if not (set(out[s]) == {r["id"] for r in rows}):
            raise AssertionError(f"{s}: ids differ from the test set")
    accepted = set()
    if a.adjudicated:
        for line in a.adjudicated.read_text(encoding="utf-8").splitlines():
            d = json.loads(line)
            if d["acceptable"]:
                accepted.add((d["reference"], d["output"]))

    ref = [r["sentence"] for r in rows]
    reg = [r["register"] for r in rows]
    chars = [len(x) for x in ref]
    right, strict, errs, adj = {}, {}, {}, {}
    for s in systems:
        o = [out[s][r["id"]] for r in rows]
        folded = [norm(accept_variants(x, y)) for x, y in zip(ref, o)]
        right[s] = [int(norm(x) == y) for x, y in zip(ref, folded)]
        strict[s] = [int(x == y) for x, y in zip(ref, o)]
        errs[s] = [char_errors(norm(x), y) for x, y in zip(ref, folded)]
        adj[s] = [int(ok or (x, y) in accepted) for ok, x, y in zip(right[s], ref, o)]

    if a.sheet:
        pairs = sorted({(x, out[s][r["id"]]) for s in systems for r, x, ok in zip(rows, ref, right[s]) if not ok})
        random.Random(SEED).shuffle(pairs)
        a.sheet.write_text("".join(json.dumps({"reference": x, "output": y}, ensure_ascii=False) + "\n" for x, y in pairs), encoding="utf-8")
        print(f"{len(pairs)} distinct wrong outputs -> {a.sheet}")

    rng = random.Random(SEED)
    result = {"rows": len(rows), "chars": sum(chars), "registers": {}, "lengths": {}, "systems": {}, "pairs": []}
    groups = {"all": list(range(len(rows)))}
    for g in sorted(set(reg)):
        groups[g] = [i for i, x in enumerate(reg) if x == g]
    lengths = {f"{lo}–{hi} 字": [i for i, n in enumerate(chars) if lo <= n <= hi] for lo, hi in LENGTHS}
    for kind, g, idx in [("registers", g, idx) for g, idx in groups.items()] + [("lengths", g, idx) for g, idx in lengths.items() if idx]:
        n, nc = len(idx), sum(chars[i] for i in idx)
        block = {"rows": n, "chars": nc, "systems": {}}
        for s in systems:
            k = sum(right[s][i] for i in idx)
            e = sum(errs[s][i] for i in idx)
            lo, hi = wilson(k, n)
            block["systems"][s] = {"right": k, "accuracy": k / n, "wilson95": [lo, hi], "strict": sum(strict[s][i] for i in idx),
                                   "char_errors": e, "cer": e / nc, "adjudicated": sum(adj[s][i] for i in idx)}
        result[kind][g] = block
    # every register counts the same, however many rows it has
    # and apart, the registers of collected text (their rows' source is a URL) and of text a language model wrote
    kinds = {"all": [g for g in groups if g != "all"]}
    for g in kinds["all"]:
        kinds.setdefault("collected" if rows[groups[g][0]]["source"].startswith("http") else "written", []).append(g)
    result["macro_accuracy"] = {k: {s: sum(result["registers"][g]["systems"][s]["accuracy"] for g in gs) / len(gs) for s in systems} for k, gs in kinds.items()}

    idx_all = groups["all"]
    pv = []
    # the pre-specified comparisons: Project Key against each other system (Holm over these); otherwise every pair
    pairs = [("projectkey", s) for s in systems[1:]] if systems and systems[0] == "projectkey" else list(combinations(systems, 2))
    for x, y in pairs:
        b = sum(right[x][i] and not right[y][i] for i in idx_all)
        c = sum(right[y][i] and not right[x][i] for i in idx_all)
        diff = (sum(right[x]) - sum(right[y])) / len(rows)
        dlo, dhi = bootstrap(len(rows), lambda ii: sum(right[x][i] - right[y][i] for i in ii) / len(ii), rng)

        def ratio(ii, x=x, y=y):
            ey = sum(1 - right[y][i] for i in ii)
            return sum(1 - right[x][i] for i in ii) / ey if ey else float("inf")

        rlo, rhi = bootstrap(len(rows), ratio, rng)
        cer_d = (sum(errs[x]) - sum(errs[y])) / result["chars"]
        clo, chi = bootstrap(len(rows), lambda ii: (sum(errs[x][i] for i in ii) - sum(errs[y][i] for i in ii)) / sum(chars[i] for i in ii), rng)
        pval = mcnemar_exact_p(b, c)
        pv.append(pval)
        result["pairs"].append({"a": x, "b": y, "a_only": b, "b_only": c, "accuracy_diff": diff, "accuracy_diff95": [dlo, dhi],
                                "error_ratio": ratio(idx_all), "error_ratio95": [rlo, rhi], "cer_diff": cer_d, "cer_diff95": [clo, chi],
                                "mcnemar_p": pval})
    for pair, adjp in zip(result["pairs"], holm(pv)):
        pair["mcnemar_p_holm"] = adjp
    (a.results / "scores.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    groups_order = list(result["registers"])
    lines = ["| 系統 | " + " | ".join(f"{g}（{result['registers'][g]['rows']} 句）整句正確（95% CI） | {g} CER" for g in groups_order) + " | 各類平均（全部／真實／生成） | 嚴格 |",
             "|---|" + "---|---|" * len(groups_order) + "---|---|"]
    for s in sorted(systems, key=lambda s: -result["registers"]["all"]["systems"][s]["right"]):
        cells = []
        for g in groups_order:
            m = result["registers"][g]["systems"][s]
            cells.append(f"{m['right']}（{m['accuracy']:.1%}，{m['wilson95'][0]:.1%}–{m['wilson95'][1]:.1%}） | {m['cer']:.2%}")
        lines.append(f"| {name(s)} | " + " | ".join(cells) + " | " + "／".join(f"{result['macro_accuracy'][k][s]:.1%}" if k in result["macro_accuracy"] else "－" for k in ("all", "collected", "written")) + f" | {result['registers']['all']['systems'][s]['strict']} |")
    lines += ["", "| 系統 | " + " | ".join(f"{g}（{b['rows']} 句）" for g, b in result["lengths"].items()) + " |", "|---|" + "---|" * len(result["lengths"])]
    for s in sorted(systems, key=lambda s: -result["registers"]["all"]["systems"][s]["right"]):
        lines.append(f"| {name(s)} | " + " | ".join(f"{b['systems'][s]['accuracy']:.1%}" for b in result["lengths"].values()) + " |")
    lines += ["", "| 比較 | 僅前者正確 | 僅後者正確 | 正確率差（95% CI） | 錯誤句數比（95% CI） | McNemar p（Holm） |", "|---|---|---|---|---|---|"]
    for q in result["pairs"]:
        lines.append(f"| {name(q['a'])} 對 {name(q['b'])} | {q['a_only']} | {q['b_only']} | {q['accuracy_diff']:+.1%}（{q['accuracy_diff95'][0]:+.1%}–{q['accuracy_diff95'][1]:+.1%}） "
                     f"| {q['error_ratio']:.2f}（{q['error_ratio95'][0]:.2f}–{q['error_ratio95'][1]:.2f}） | {q['mcnemar_p_holm']:.3g} |")
    (a.results / "scores.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
