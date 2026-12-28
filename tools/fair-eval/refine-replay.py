"""Sample frozen Zhuyin inputs and verify RefineReplay commits match sync."""
import csv
import sys
from pathlib import Path

from run import check_frozen, to_keys


def sample(root, destination):
    keys = []
    for path in sorted((root / "tests/fair").glob("fresh-2026-12-c*-typed.tsv")):
        check_frozen(path)
        with path.open(encoding="utf-8", newline="") as stream:
            rows = csv.DictReader(stream, delimiter="\t", quoting=csv.QUOTE_NONE)
            keys.extend(to_keys(row["zhuyin"]) for row in rows)
    if len(keys) != 5700:
        sys.exit(f"Expected 5700 inputs, got {len(keys)}")
    Path(destination).write_bytes("".join(line + "\n" for line in keys[::19]).encode("ascii"))


def verify(paths):
    if len(paths) < 2:
        sys.exit("Expected sync output followed by candidate outputs")
    reference = None
    for raw in paths:
        path = Path(raw)
        lines = path.read_bytes().splitlines()
        if len(lines) != 300 or any(b"\t" not in line for line in lines):
            sys.exit(f"{path.name}: incomplete replay output ({len(lines)} lines)")
        text = [line.rsplit(b"\t", 1)[0] for line in lines]
        if reference is None:
            reference = text
        elif text != reference:
            mismatches = sum(a != b for a, b in zip(text, reference))
            sys.exit(f"{path.stem}: {mismatches} commits differ from sync")
    print("All 300 commits match sync")


def main():
    root = Path(__file__).resolve().parents[2]
    if len(sys.argv) == 3 and sys.argv[1] == "sample":
        sample(root, sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "verify":
        verify(sys.argv[2:])
    else:
        sys.exit("Usage: refine-replay.py sample <keys-file> | verify <sync.tsv> <other.tsv>...")


if __name__ == "__main__":
    main()
