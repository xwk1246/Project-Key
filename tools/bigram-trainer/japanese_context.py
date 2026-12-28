"""Build japanese-context.bin and JapaneseCorrections.inc from a Mozc dictionary_oss directory."""
import pathlib
import struct
import sys
import json

src = pathlib.Path(sys.argv[1])
root = pathlib.Path(__file__).resolve().parents[2]
ids = (src / "id.def").read_text().splitlines()
if not ("人名" in ids[1921] and "地域" in ids[1924] and "地域" in ids[1928]):
    raise AssertionError("Failed check: '人名' in ids[1921] and '地域' in ids[1924] and ('地域' in ids[1928])")
entries = {}
analyses = {}
long_words = {}
files = sorted(src.glob("dictionary0?.txt"))
if not (len(files) == 10):
    raise AssertionError('Failed check: len(files) == 10')
for path in files:
    for line in path.read_text().splitlines():
        kana, left, right, cost, word = line.split("\t")[:5]
        if " " in word or not kana or not word:
            continue
        left, right, cost = int(left), int(right), int(cost)
        if len(kana) > 8:
            long_words[kana, word] = min(cost, long_words.get((kana, word), cost))
        flags = int(1921 <= left <= 1923) | (int(1924 <= left <= 1928) << 1)
        key = "-".join(kana) + " " + word
        options = analyses.setdefault(key, {})
        options[left, right] = min(cost, options.get((left, right), cost))
        old = entries.get(key)
        if old:
            flags |= old[3]
            if old[0] <= cost:
                cost, left, right = old[:3]
        entries[key] = cost, left, right, flags

def fingerprint(key):
    value = 14695981039346656037
    for byte in key.encode():
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return value

with (root / "core/data/japanese-context.bin").open("wb") as out:
    with (src / "connection_single_column.txt").open() as matrix:
        size = int(next(matrix))
        if not (size == len(ids) and size < 4096):
            raise AssertionError('Failed check: size == len(ids) and size < 4096')
        out.write(struct.pack("<4sII", b"JPC2", size, sum(map(len, analyses.values()))))
        costs = bytes(max(0, min(255, (int(x) + 4096) // 64)) for x in matrix)
        if not (len(costs) == size * size):
            raise AssertionError('Failed check: len(costs) == size * size')
        out.write(costs)
    previous = -1
    for key, spelling in sorted((fingerprint(k), k) for k in entries):
        if not (key > previous):
            raise AssertionError('Failed check: key > previous')
        previous = key
        flags = entries[spelling][3]
        for (left, right), cost in sorted(analyses[spelling].items(), key=lambda item: item[1]):
            out.write(struct.pack("<QIh", key, left | (right << 12) | (flags << 24), cost))
    for (kana, word), cost in sorted(long_words.items(), key=lambda item: (item[0][0], item[1], item[0][1])):
        out.write(f"{kana}\t{word}\n".encode())
print(len(entries), "words", len(long_words), "long words")
with (root / "core/engine/model/JapaneseCorrections.inc").open("w", encoding="utf-8", newline="\n") as out:
    out.write("// Mozc dictionary_oss/reading_correction.tsv. See THIRD_PARTY_NOTICES.md.\n")
    for line in (src / "reading_correction.tsv").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        word, error, correct = line.split("\t")[:3]
        out.write("    {" + ", ".join(json.dumps(x, ensure_ascii=False) for x in (error, word, correct)) + "},\n")
