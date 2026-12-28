"""japanese.txt, the lexicon 日 mode converts kana with: the words of Mozc's open-source dictionary (BSD 3-Clause,
with IPAdic's and the Okinawa dictionary's notices: its README.txt and LICENSE go where the file goes), each as
likely as text writes it (japanese_counts.py). Mozc's own costs only rank the words no text had: they are meant
to be added to its costs of one part of speech following another, and alone they make every particle free.
Rows are data.txt's: a reading, its kana joined by -, then the word and its log10 probability.
Usage: japanese.py <mozc dictionary_oss dir> <counts.tsv> <japanese-readings.tsv to write> > japanese.txt"""
import collections, math, pathlib, re, sys

MAX_KANA = 8  # the reading grid's longest span
UNSEEN = 0.3  # the count of a word no text had
kana = re.compile(r"[ぁ-ゖー]+")
cost = {}
for path in sorted(pathlib.Path(sys.argv[1]).glob("dictionary0*.txt")):
    for line in path.read_text(encoding="utf-8").splitlines():
        reading, _, _, value, word = line.split("\t")[:5]
        if kana.fullmatch(reading) and len(reading) <= MAX_KANA and " " not in word:
            cost[reading, word] = min(cost.get((reading, word), 1 << 30), int(value))
# Every kana stands for itself, so any reading shows as typed, with its katakana to pick.
for code in list(range(0x3041, 0x3097)) + [0x30FC]:
    cost.setdefault((chr(code), chr(code)), 20000)
    if code != 0x30FC:
        cost.setdefault((chr(code), chr(code + 0x60)), 30000)
counts, total = {}, 0
for line in open(sys.argv[2], encoding="utf-8"):
    reading, word, count = line.rstrip("\n").split("\t")
    total += int(count)
    if (reading, word) in cost:
        counts[reading, word] = counts.get((reading, word), 0) + int(count)  # several files run together add up
# MeCab reads a word one way where it has several (日本 always as にっぽん), so each reading counts for at least
# part of the share of the word's count that Mozc's costs give it (p = e^(-cost/500)): にほん about as much as
# にっぽん, こんにち next to nothing of 今日's.
OTHER_READINGS = 0.3
written, weight = collections.Counter(), collections.Counter()
for (reading, word), count in counts.items():
    written[word] += count
for (reading, word), value in cost.items():
    weight[word] += math.exp(-value / 500)
rows = collections.defaultdict(dict)
for (reading, word), value in cost.items():
    seen = max(counts.get((reading, word), 0), OTHER_READINGS * written[word] * math.exp(-value / 500) / weight[word])
    rows[reading][word] = math.log10(seen / total) if seen else math.log10(UNSEEN / total) - value / 30000
punctuation = {",": "、", ".": "。", "[": "「", "]": "」", "{": "『", "}": "』", "/": "・", "?": "？", "!": "！", "~": "〜",
               "(": "（", ")": "）", ":": "：", ";": "；", "<": "、", ">": "。"}  # < and >: where , and . are Zhuyin's
lines = [f"_punctuation_{key} {mark} 0.0" for key, mark in punctuation.items()]
for reading, words in rows.items():
    lines += [f"{'-'.join(reading)} {word} {score:.4f}" for word, score in sorted(words.items(), key=lambda item: -item[1])]
# How much less likely than its usual reading a common word's other readings are: Lexicon::setJapanese's file.
usual = collections.defaultdict(lambda: -99.0)
for reading, words in rows.items():
    for word, score in words.items():
        usual[word] = max(usual[word], score)
with open(sys.argv[3], "w", encoding="utf-8", newline="\n") as readings:
    for reading, words in rows.items():
        for word, score in words.items():
            if score - usual[word] <= -0.5 and written[word] >= 300:
                readings.write(f"{'-'.join(reading)}\t{word}\t{score - usual[word]:.2f}\n")
best = lambda reading: max(rows[reading], key=rows[reading].get)
if not (best("わたし") == "私" and best("にほん") == "日本" and best("です") == "です"):
    raise AssertionError((best("わたし"), best("にほん"), best("です")))
sys.stdout.reconfigure(encoding="utf-8", newline="\n")
print("# format org.openvanilla.mcbopomofo.sorted")
# By the reading's bytes, as the lookup's binary search needs; a reading's words stay best first.
lines.sort(key=lambda line: line.split(" ", 1)[0].encode())
print("\n".join(lines))
print(len(lines), "rows,", len(counts), "with counts", file=sys.stderr)
