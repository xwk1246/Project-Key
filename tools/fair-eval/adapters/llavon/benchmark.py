"""Run the three frozen batch C sets through the Llavon engine and score them together."""
import argparse
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FAIR = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(FAIR))
from run import check_frozen, sha256, to_keys
from score import read_tsv


def inputs():
    root = FAIR.parents[1] / "tests/fair"
    rows, hashes = [], {}
    for suffix in ("-wiki", "-written", ""):
        path = root / f"fresh-2026-12-c{suffix}.tsv"
        hashes[path.name] = check_frozen(path)
        rows.extend(read_tsv(path))
    return rows, hashes


def save_results(rows, raw, directory):
    lines = raw.read_text(encoding="utf-8").splitlines()
    if len(lines) != len(rows):
        raise ValueError(f"Expected {len(rows)} outputs, got {len(lines)}")
    results = []
    for row, line in zip(rows, lines):
        ms, text = line.split("\t")
        if not text:
            raise ValueError(f"Empty output for {row['id']}")
        results.append(f"{row['id']}\t{text}\t{float(ms):.3f}\n")
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "llavon.tsv").write_text("id\toutput\tms\n" + "".join(results), encoding="utf-8")


def score(rows, directory, variants):
    with tempfile.TemporaryDirectory() as tmp:
        combined = Path(tmp) / "batch-c.tsv"
        with combined.open("w", encoding="utf-8", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0]), delimiter="\t", quoting=csv.QUOTE_NONE, quotechar=None)
            writer.writeheader()
            writer.writerows(rows)
        subprocess.run([sys.executable, "-I", FAIR / "score.py", combined, directory,
                        "--variants", variants], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", type=Path)
    parser.add_argument("release", type=Path, help="Extracted Library/Application Support/llavon-ime")
    parser.add_argument("variants", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    rows, hashes = inputs()
    tables = args.release / "payload/share/llavon-ime/tables"
    service = args.release / "payload/bin/llavon-ime-unix-service"
    model = args.release / "models/llavon-ime-v2-250m-Q4_K_M.gguf"
    for path in (args.driver, service, model, tables / "bopomofo_char.json", tables / "tokenizer-v2.json", args.variants):
        hashes[path.name] = sha256(path)
    args.out.mkdir(parents=True, exist_ok=False)
    (args.out / "sha256.json").write_text(json.dumps(hashes, indent=2) + "\n", encoding="utf-8")
    keys = "".join(to_keys(r["zhuyin"]) + "\n" for r in rows)
    raw = args.out / "commits.txt"
    # Keep the socket path short enough for sockaddr_un on macOS.
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp, raw.open("wb") as out, (args.out / "service.log").open("wb") as log:
        subprocess.run([args.driver.resolve(), tables.resolve(), service.resolve(), model.resolve(), Path(tmp) / "ime.sock"],
                       input=keys.encode("ascii"), stdout=out, stderr=log, check=True)
    save_results(rows, raw, args.out)
    score(rows, args.out, args.variants)


if __name__ == "__main__":
    main()
