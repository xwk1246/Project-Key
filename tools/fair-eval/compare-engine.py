"""Replay the same frozen Zhuyin input on two Project Key adapters, one at a time.

Build both with the current tools/corpus-evaluator/adapters/projectkey.cpp.
Use --limit 300 for a quick check. Tone timings exclude dispatch and display.
"""
import argparse
import filecmp
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from run import check_frozen, sha256, to_keys
from score import FOLD, accept_variants, read_tsv


def replay(binary, models, keys, trace, candidates, require_flat=False):
    env = {k: v for k, v in os.environ.items() if not k.startswith("PK_")}
    env.update(PK_DEFER="1", PK_TRACE=str(trace), PK_TONE_STATS="1", PK_INFERENCE_STATS="1")
    if require_flat:
        env["PK_REQUIRE_FLAT"] = "1"
    if candidates:
        env["PK_CANDIDATES"] = "1"
    command = [binary.resolve(), models / "data.txt", models / "bigram.bin"]
    if sys.platform == "linux" and Path("/usr/bin/time").is_file():
        command = ["/usr/bin/time", "-f", "peak RSS %M KiB, user %U s, system %S s", *command]
    elif sys.platform == "darwin":
        command = ["/usr/bin/time", "-l", *command]
    result = subprocess.run(command, input=keys, env=env, capture_output=True)
    diagnostics = result.stderr.decode()
    if result.returncode:
        sys.exit(f"{binary} exited {result.returncode}\n{diagnostics}")
    if "tone (engine)" not in diagnostics or not trace.exists() or not trace.stat().st_size:
        sys.exit(f"{binary} did not record tone timings and a key trace")
    print(binary, diagnostics, sep="\n", end="", flush=True)
    return [line.split("\t")[1:] for line in result.stdout.decode().splitlines()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("changed", type=Path)
    parser.add_argument("models", type=Path)
    parser.add_argument("testset", nargs="+", type=Path)
    parser.add_argument("--limit", type=int)
    parser.add_argument("--context", action="store_true")
    parser.add_argument("--candidates", action="store_true")
    parser.add_argument("--require-flat", action="store_true", help="require the changed adapter to load data.txt.pklx")
    args = parser.parse_args()
    if args.require_flat:
        index = args.models / "data.txt.pklx"
        if not index.is_file():
            parser.error("missing data.txt.pklx")
        print(index.name, sha256(index))
    if args.limit is not None and args.limit <= 0:
        parser.error("--limit must be positive")
    for name in ("data.txt", "bigram.bin", "chars.bin", "sentence.bin"):
        if not (args.models / name).is_file():
            parser.error(f"missing model {name}")
        print(name, sha256(args.models / name))
    with (args.models / "sentence.bin").open("rb") as model:
        print("sentence format", model.read(8).decode("ascii", "replace"))
    rows = []
    for path in args.testset:
        check_frozen(path)
        rows.extend(read_tsv(path))
    rows = rows[:args.limit]
    if not rows:
        parser.error("no input rows")
    keys = "".join((r["text_before"] + "\t" if args.context else "") + to_keys(r["zhuyin"]) + "\n"
                   for r in rows).encode()
    with tempfile.TemporaryDirectory() as tmp:
        traces = [Path(tmp) / str(i) for i in range(2)]
        outputs = []
        for binary, trace in zip((args.baseline, args.changed), traces):
            output = replay(binary, args.models, keys, trace, args.candidates, args.require_flat and trace == traces[1])
            if len(output) != len(rows) or any(len(o) != 1 + args.candidates for o in output):
                sys.exit(f"{binary} returned an unexpected number of rows or fields")
            outputs.append(output)
            pairs = [(r["sentence"], o[0]) for r, o in zip(rows, output)]
            strict = sum(x == y for x, y in pairs)
            folded = sum(x.translate(FOLD) == accept_variants(x, y).translate(FOLD) for x, y in pairs)
            print(f"exact {strict}/{len(rows)}, variant-folded {folded}/{len(rows)}", flush=True)
        changes = sum(a != b for a, b in zip(*outputs))
        same_trace = filecmp.cmp(*traces, shallow=False)
        print(f"changed output rows {changes}, identical key trace {same_trace}")
        return int(changes != 0 or not same_trace)


if __name__ == "__main__":
    sys.exit(main())
