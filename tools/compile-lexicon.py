"""Compile a sorted McBopomofo dictionary to a read-only Project Key index."""
import argparse
import math
import os
from pathlib import Path
import struct
import tempfile
import zlib


def compile_dictionary(source):
    lines = iter(source.splitlines())
    if next(lines, None) != b"# format org.openvanilla.mcbopomofo.sorted":
        raise ValueError("missing dictionary pragma")
    readings, words, scores = {}, {}, {}
    syllables = set()
    for line in lines:
        if not line or line.startswith(b"#"):
            continue
        key, word, score = line.split(b" ")
        score = float(score)
        if not key or not math.isfinite(score):
            raise ValueError(f"invalid entry {line!r}")
        syllables.update(key.split(b"-"))
        readings.setdefault(key, []).append((words.setdefault(word, len(words)),
                                             scores.setdefault(score, len(scores))))
    syllables = {s: i for i, s in enumerate(sorted(syllables))}
    if len(syllables) > 65535 or len(scores) > 65536:
        raise ValueError("dictionary exceeds PKLX0001 limits")

    # Each table has an extra end offset, so no string needs a terminator.
    def strings(table):
        offsets, pool = bytearray(), bytearray()
        for text in table:
            offsets.extend(struct.pack("<I", len(pool)))
            pool.extend(text)
        offsets.extend(struct.pack("<I", len(pool)))
        return offsets + pool

    groups, keys, entries = bytearray(), bytearray(), bytearray()
    def key_ids(key):
        return tuple(syllables[s] for s in key.split(b"-"))
    for key in sorted(readings, key=key_ids):
        groups.extend(struct.pack("<II", len(keys), len(entries) // 6))
        for symbol in key_ids(key):
            keys.extend(struct.pack("<H", symbol))
        for word, score in readings[key]:
            entries.extend(struct.pack("<IH", word, score))
    groups.extend(struct.pack("<II", len(keys), len(entries) // 6))
    sections = [strings(syllables), groups, keys, entries, strings(words),
                b"".join(struct.pack("<d", s) for s in scores)]
    body = struct.pack("<8I", len(syllables), len(words), *map(len, sections)) + b"".join(sections)
    return struct.pack("<8sIII", b"PKLX0001", len(source), zlib.adler32(source), zlib.adler32(body)) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("source and output must differ")
    data = compile_dictionary(args.source.read_bytes())
    with tempfile.NamedTemporaryFile(dir=args.output.parent, delete=False) as tmp:
        path = Path(tmp.name)
        tmp.write(data)
    try:
        path.chmod(0o644)
        os.replace(path, args.output)
    finally:
        path.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
