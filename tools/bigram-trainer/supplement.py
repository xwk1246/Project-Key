"""Words McBopomofo's data.txt lacks, as data.txt lines, and merging them in.

Usage:
  supplement.py chewing <data.txt> <tsi.csv>      libchewing words data.txt lacks
  supplement.py mined <data.txt> <candidates.tsv> words mine.cpp found
  supplement.py places <data.txt> <roads.csv>     road and district names data.txt lacks
  supplement.py listed <data.txt> <words.tsv> <counts.tsv>  dictionary entries and article titles the corpus uses, and
                                                   listed terms (listed_candidates.py, listed_counts.py)
  supplement.py complements <data.txt>            找得到 and its like with the neutral 得
  supplement.py merge <data.txt> <lines>...        data.txt with the lines added
  supplement.py readings <data.txt> <McBopomofo's data.txt> <reading-shares.tsv>
                                                   data.txt with a character's own readings scored by how often it is
                                                   read so, and without the added words' readings it hardly has
  supplement.py curated <data.txt> <reported-terms.tsv> [rejected-terms.tsv]
                                                   apply curated reachability terms and rejection/floor guards
  supplement.py rebase <new> <old> <trained>      trained (old's lines and the words added to it) on new instead

rebase carries McBopomofo's fixes into a published dictionary between training runs: the
added words stay, except those new now has (it keeps its readings); words new dropped stay out.
The context models keep their own word lists, so they need no retraining for it.

Scores are put on data.txt's scale by fitting its scores of the words both
sources have against their counts, separately for 2, 3 and 4 or more characters.
Place names have no counts, so they take the lower quartile of data.txt's scores
for the place names it already has.
"""
import csv
import math
import re
import statistics
import sys

HEADER = "# format org.openvanilla.mcbopomofo.sorted\n"
MIN_COUNT = 50            # mined words seen fewer times are too uncertain
MIN_ASSOCIATION = 2.0     # log10 PMI: the parts occur together 100 times more than by chance
CONTAINED = 0.8           # a candidate seen mostly inside a longer one is a fragment of it
MAX_READING_VARIANTS = 4
LISTED_MIN_COUNT = 20     # a listed word the corpus hardly has would only get in the way
TERM_SCORE = -7.0         # a listed term the corpus lacks: under every common word of its reading
FLOOR = -6.8              # data.txt's score for a character's rare readings (葉 ㄕㄜˋ)
ROAD_SUFFIX = re.compile(r"(大道|路|街|巷|道)$")
COMPLEMENTS = "到上了起出下住見來完好動懂過開著清去成多"  # what follows 得 in 找得到, 聽得懂, 大得多
MIN_SAMPLES = 100         # a character seen alone fewer times keeps the scores it has
UNLIKELY = 2.0            # log10: a reading a hundred times rarer than the likeliest one of the same word


def is_han(text):
    return all(0x3400 <= ord(c) <= 0x9FFF or 0xF900 <= ord(c) <= 0xFAFF or 0x20000 <= ord(c) <= 0x2FFFF for c in text)


def read_data(path):
    """{word: {reading: score}} for the words of data.txt."""
    words = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line[0] in "#_":
                continue
            reading, word, score = line.split()
            words.setdefault(word, {})[reading] = float(score)
    return words


def bucket(word):
    return min(len(word), 4)


def calibrate(points):
    """{bucket: (intercept, slope)} fitting score on log10 count."""
    fits = {}
    for b in (2, 3, 4):
        xs = [x for k, x, _ in points if k == b]
        ys = [y for k, _, y in points if k == b]
        slope, intercept = statistics.linear_regression(xs, ys)
        fits[b] = (intercept, slope)
    return fits


def line(reading, word, score):
    return f"{reading} {word} {score:.6f}"


def chewing(data_path, tsi_path):
    known = read_data(data_path)
    rows = []
    with open(tsi_path, encoding="utf-8") as f:
        for row in csv.reader(f):
            if len(row) < 3 or row[0].startswith("#"):
                continue
            word, count, reading = row[0], int(row[1]), "-".join(row[2].split())
            if len(word) >= 2 and is_han(word) and reading.count("-") + 1 == len(word):
                rows.append((word, math.log10(count + 1), reading))
    fits = calibrate([(bucket(w), x, known[w][r]) for w, x, r in rows if r in known.get(w, {})])
    for word, x, reading in rows:
        if word not in known:  # a word data.txt has under another reading keeps data.txt's readings
            intercept, slope = fits[bucket(word)]
            print(line(reading, word, intercept + slope * x))


def mined(data_path, candidates_path):
    known = read_data(data_path)
    points, candidates = [], {}
    with open(candidates_path, encoding="utf-8") as f:
        for row in f:
            fields = row.rstrip("\n").split("\t")
            if fields[0] == "known":
                _, word, reading, count, score = fields
                if int(count) > 0:
                    points.append((bucket(word), math.log10(int(count)), float(score)))
            elif int(fields[2]) >= MIN_COUNT and float(fields[3]) >= MIN_ASSOCIATION:
                _, word, count, _, parts = fields
                candidates[word] = (int(count), parts.split("|"))
    fits = calibrate(points)
    inside = {}  # the most a word is seen inside a longer candidate
    for other, (count, _) in candidates.items():
        for i in range(len(other)):
            for j in range(i + 2, len(other) + (i > 0)):
                inside[other[i:j]] = max(inside.get(other[i:j], 0), count)
    for word, (count, parts) in sorted(candidates.items()):
        if inside.get(word, 0) >= CONTAINED * count:
            continue
        # Every reading of a one-character part: data.txt's scores for single
        # characters do not say which reading is common (長 ㄓㄤˇ is at its floor).
        # readings() drops the ones the character hardly has.
        readings = [""]
        for part in parts:
            options = list(known[part]) if len(part) == 1 else [max(known[part], key=known[part].get)]
            readings = [f"{r}-{o}" if r else o for r in readings for o in options]
        if len(readings) > MAX_READING_VARIANTS:
            continue
        intercept, slope = fits[bucket(word)]
        for reading in readings:
            print(line(reading, word, intercept + slope * math.log10(count)))


def place_readings(known, name):
    """Readings of a name from its longest dictionary parts; falls back to top-scoring reading per part when > MAX_READING_VARIANTS."""
    parts, i = [], 0
    while i < len(name):
        j = next(j for j in range(min(len(name), i + 4), i, -1) if name[i:j] in known or j == i + 1)
        part = name[i:j]
        if part not in known:
            return []
        if len(part) == 1:  # a character's rare readings sit at the floor; place names use the real ones
            top = max(known[part].values())
            options = [r for r, s in known[part].items() if s > FLOOR or top <= FLOOR]
        else:
            options = [max(known[part], key=known[part].get)]
        parts.append((part, options))
        i = j
    readings = [""]
    for _, options in parts:
        readings = [f"{r}-{o}" if r else o for r in readings for o in options]
        if len(readings) > MAX_READING_VARIANTS:
            # Too many polyphone combinations: emit the single highest-scoring reading per part instead of dropping.
            return ["-".join(max(known[p], key=known[p].get) for p, _ in parts)]
    return readings


def places(data_path, roads_path):
    """Road and district names from 全國路名資料, with and without 路/街/鄉/區, so 福興路口 and 仁和大智路口 both type."""
    known = read_data(data_path)
    with open(roads_path, encoding="utf-8-sig") as f:
        rows = list(csv.DictReader(f))
    roads = {r["road"].strip("　 ") for r in rows}
    roads = {r for r in roads if len(r) >= 3 and is_han(r) and ROAD_SUFFIX.search(r)}
    districts = {r["site_id"][3:] for r in rows}  # site_id is the county followed by the district
    names = roads | {d for d in districts if is_han(d)}
    names |= {ROAD_SUFFIX.sub("", r) for r in roads} | {d[:-1] for d in districts if len(d) >= 3}
    names = {n for n in names if len(n) >= 2 and is_han(n)}
    quartiles = {b: statistics.quantiles([max(known[n].values()) for n in names if n in known and bucket(n) == b], n=4)[0]
                 for b in (2, 3, 4)}
    for name in sorted(names - known.keys()):
        for reading in place_readings(known, name):
            print(line(reading, name, quartiles[bucket(name)]))


def complements(data_path):
    """V得C words (找得到, 聽得懂) data.txt has only with ㄉㄜˊ, also with the neutral tone people say and type."""
    with open(data_path, encoding="utf-8") as f:
        rows = [l.split() for l in f]
    have = {(r[0], r[1]) for r in rows if len(r) == 3}
    for reading, word, score in (r for r in rows if len(r) == 3):
        syllables = reading.split("-")
        # 不得了, 所得稅 and names (彼得潘) keep ㄉㄜˊ: only a complement after 得, and no adverb before it.
        if len(word) != 3 or len(syllables) != 3 or word[1] != "得" or syllables[1] != "ㄉㄜˊ" or word[0] in "不只才已一所" or word[2] not in COMPLEMENTS:
            continue
        neutral = f"{syllables[0]}-ㄉㄜ˙-{syllables[2]}"
        if (neutral, word) not in have:
            print(line(neutral, word, float(score)))


def listed(data_path, candidates_path, counts_path):
    """Words of a list (word, a reading or none, its source; tabs) that the corpus has LISTED_MIN_COUNT times.

    The counts (word, count; tabs) cover the list and data.txt's own words, which the scores are fitted on.
    A reading the list gives is taken when each syllable is one data.txt has for that character.
    """
    known = read_data(data_path)
    with open(counts_path, encoding="utf-8") as f:
        counts = {word: int(count) for word, count in (row.rstrip("\n").split("\t") for row in f)}
    fits = calibrate([(bucket(w), math.log10(counts[w]), max(known[w].values())) for w in known if len(w) >= 2 and counts.get(w, 0) > 0])
    inside = {}  # how often a string is part of a longer counted word: 公室 in 辦公室
    for other, count in counts.items():
        for i in range(len(other)):
            for j in range(i + 2, len(other) + (i > 0)):
                inside[other[i:j]] = inside.get(other[i:j], 0) + count
    counts = {word: 0 if inside.get(word, 0) >= count else count for word, count in counts.items()}
    given, terms = {}, set()
    with open(candidates_path, encoding="utf-8") as f:
        for row in f:
            word, reading, source = row.rstrip("\n").split("\t")
            given.setdefault(word, set()).add(reading)
            if source == "term":
                terms.add(word)
    for word in sorted(given.keys() - known.keys()):
        count = counts.get(word, 0)
        # A term someone listed as one (a character's name, a film) is a word however rare: it types, at the floor.
        if count < LISTED_MIN_COUNT and word not in terms:
            continue
        readings = [r for r in given[word] if r and all(s in known.get(c, {}) for s, c in zip(r.split("-"), word))]
        if not readings and len(word) < 3 and word not in terms:
            continue  # two characters with no reading of their own: often two words' neighbours (想花 in 想花錢)
        intercept, slope = fits[bucket(word)]
        score = intercept + slope * math.log10(count) if count >= LISTED_MIN_COUNT else TERM_SCORE
        for reading in readings or place_readings(known, word):
            print(line(reading, word, score))


def write(lines):
    """data.txt of the lines, sorted, where each syllable a word has is typed alone too.

    A syllable only words have, as 鬧嚷嚷's ㄖㄤ, is rejected as it is typed (McBopomofo #601):
    the word's own character gets it at the floor, or, with no character to give it (㏍), the row goes.
    """
    singles = {l.split(" ", 1)[0] for l in lines if "-" not in l.split(" ", 1)[0]}
    kept, added = [], set()
    for l in lines:
        reading, word = l.split()[:2]
        syllables = reading.split("-")
        lone = [i for i, s in enumerate(syllables) if s not in singles]
        if reading[0] != "_" and lone:
            if len(syllables) != len(word) or not is_han(word):
                print(f"dropped {l}: {syllables[lone[0]]} has no character", file=sys.stderr)
                continue
            added |= {line(syllables[i], word[i], FLOOR) for i in lone}
        kept.append(l)
    if added:
        print(f"added {len(added)} characters for syllables only words had", file=sys.stderr)
    lines = kept + sorted(added)
    # ParselessPhraseDB binary-searches lines sorted by the bytes of their key.
    lines.sort(key=lambda l: l.split(" ", 1)[0].encode())
    sys.stdout.write(HEADER + "\n".join(lines) + "\n")


def merge(data_path, extra_paths):
    lines = []
    for path in [data_path, *extra_paths]:
        with open(path, encoding="utf-8") as f:
            lines += [l.rstrip("\n") for l in f if not l.startswith("#") and l.strip()]
    write(lines)


def read_counts(path):
    """{character: {reading: samples}} from reading-shares.tsv, for the characters sampled MIN_SAMPLES times."""
    counts = {}
    with open(path, encoding="utf-8") as f:
        for row in f:
            if not row.startswith("#"):
                character, reading, count = row.split()
                counts.setdefault(character, {})[reading] = int(count)
    return {c: by_reading for c, by_reading in counts.items() if sum(by_reading.values()) >= MIN_SAMPLES}


def spellings(base_rows, own):
    """{character: {reading: the readings typed for the same word, itself included}}.

    The samples say which word a character is, not how its typist says it: 這個 is tagged ㄓㄜˋ ㄍㄜ˙ and typed
    ㄓㄜˋ ㄍㄜˋ as well. Two readings are spellings of one word where McBopomofo lists a word under both (法國,
    角色), and where one is the other said lightly (啊 ㄚ˙ and ㄚ). 口吃 and 吃飯 share no row, so 吃's ㄐㄧˊ and
    ㄔ stay apart. own is {character: its readings}.
    """
    groups = {}

    def join(character, a, b):
        group = groups.setdefault(character, {})
        merged = group.get(a, {a}) | group.get(b, {b})
        for reading in merged:
            group[reading] = merged

    rows_of = {}
    for reading, word in base_rows:
        if reading.count("-") + 1 == len(word) > 1:
            rows_of.setdefault(word, []).append(reading.split("-"))
    for word, rows in rows_of.items():
        for a in rows:
            for b in rows:
                differing = [i for i in range(len(word)) if a[i] != b[i]]
                if len(differing) == 1:
                    join(word[differing[0]], a[differing[0]], b[differing[0]])
    for character, readings_ in own.items():
        for light in (r for r in readings_ if r.endswith("˙")):
            for toned in (r for r in readings_ if r.rstrip("ˊˇˋ") == light[:-1]):
                join(character, light, toned)
    return groups


def readings(data_path, base_path, shares_path):
    """data.txt with the reading shares measured on text (standalone.cpp, reading_shares.py) put to use.

    McBopomofo gives a character's first reading its whole frequency, the second and third a fixed part of it, and
    the rest the floor, whatever people read it as: 吃 ㄐㄧˊ outranks 寄 and 長 ㄓㄤˇ is at the floor. Here a
    character keeps its highest-scoring readings unchanged. For each other reading, use the larger of its
    measured share and the share of all its spellings together, discounted by its original score gap from
    the best spelling. A reading outside the tagger's inventory keeps its score.
    The words added to base_path's got every reading of such a character for want of these shares (mined,
    place_readings); the readings a hundred times rarer than another of the same word go, as 喜歡吃 with ㄐㄧˊ.
    """
    counts = read_counts(shares_path)
    with open(base_path, encoding="utf-8") as f:
        base = {tuple(l.split()[:2]) for l in f if l[0] not in "#_" and l.strip()}
    with open(data_path, encoding="utf-8") as f:
        rows = [l.rstrip("\n") for l in f if not l.startswith("#") and l.strip()]
    own, variants = {}, {}
    for reading, word, score in (r.split() for r in rows if r[0] != "_"):
        if "-" not in reading and word in counts:
            own.setdefault(word, {})[reading] = max(float(score), own.get(word, {}).get(reading, -math.inf))
        elif reading.count("-") + 1 == len(word):
            variants.setdefault(word, []).append(reading.split("-"))

    groups = spellings(base, own)
    relative = {}  # character: {reading: log10 of how much rarer than the character it is}
    for character, scores in own.items():
        sampled = counts[character]
        total = sum(sampled.values())
        # Half a sample for each reading: one no sample had is rare, not impossible.
        share = lambda n: math.log10((n + 0.5) / (total + 0.5 * len(sampled)))
        relative[character] = {}
        for reading, score in scores.items():
            group = groups.get(character, {}).get(reading, {reading})
            measured = [r for r in group if r in sampled]
            if not measured:
                continue
            together = share(sum(sampled[r] for r in measured)) + score - max(scores.get(r, -math.inf) for r in group)
            relative[character][reading] = max(together, share(sampled[reading]) if sampled.get(reading) else -math.inf)
            if not any(sampled[r] for r in measured):  # no sample is no reason to put it above McBopomofo's score
                relative[character][reading] = min(relative[character][reading], score - max(scores.values()))

    def likelihood(word, syllables, differing):
        return sum(relative.get(word[i], {}).get(syllables[i], 0.0) for i in differing)

    lines, rescored, dropped = [], 0, 0
    for row in rows:
        if row[0] == "_":  # punctuation and macros
            lines.append(row)
            continue
        reading, word, score = row.split()
        if reading in relative.get(word, {}):
            # The tagger can miss colloquial readings in Taiwan. Keep every top-scoring
            # row verbatim so rounding cannot break a tie (e.g. 這 ㄓㄜˋ and ㄓㄟˋ).
            best = max(own[word].values())
            if float(score) == best or best <= FLOOR:
                lines.append(row)
                continue
            new = max(FLOOR, best + relative[word][reading])
            rescored += abs(new - float(score)) > 1e-6
            lines.append(line(reading, word, new))
            continue
        others = variants.get(word, [])
        if len(others) > 1 and (reading, word) not in base:
            syllables = reading.split("-")
            differing = [i for i in range(len(word)) if len({o[i] for o in others}) > 1]
            if likelihood(word, syllables, differing) < max(likelihood(word, o, differing) for o in others) - UNLIKELY:
                dropped += 1
                continue
        lines.append(row)
    if not ({l.split()[1] for l in lines} == {r.split()[1] for r in rows}):
        raise AssertionError("a word lost all its readings")
    print(f"{rescored} readings rescored, {dropped} unlikely readings of added words dropped", file=sys.stderr)
    write(lines)


ZHUYIN_READING = re.compile(r"^[ㄅ-ㄩˊˇˋ˙]+(?:-[ㄅ-ㄩˊˇˋ˙]+)*$")


def parse_reported(path):
    """[(word, reading_or_empty)] from reported-terms.tsv."""
    entries = []
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            word = cols[0].strip()
            reading = cols[1].strip() if len(cols) >= 3 and ZHUYIN_READING.match(cols[1].strip()) else ""
            if word:
                entries.append((word, reading))
    return entries


def parse_rejected(path):
    """[(reading, word, action)] from rejected-terms.tsv."""
    entries = []
    with open(path, encoding="utf-8") as f:
        for number, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            if len(cols) < 3 or cols[2].strip() not in ("drop", "floor"):
                raise SystemExit(f"{path}:{number}: expected reading<TAB>word<TAB>drop|floor")
            entries.append((cols[0].strip(), cols[1].strip(), cols[2].strip()))
    return entries


def curated(data_path, reported_path, rejected_path=None):
    """Apply curated reachability terms (reported-terms.tsv) and rejection/floor rules (rejected-terms.tsv)."""
    with open(data_path, encoding="utf-8") as f:
        rows = [l.rstrip("\n") for l in f if not l.startswith("#") and l.strip()]

    rejected = {}
    if rejected_path:
        for reading, word, action in parse_rejected(rejected_path):
            rejected[(reading, word)] = action

    # Count single-char entries per syllable so 'drop' never leaves a syllable empty.
    single_counts = {}
    for row in rows:
        if row[0] == "_":
            continue
        reading = row.split()[0]
        if "-" not in reading:
            single_counts[reading] = single_counts.get(reading, 0) + 1

    lines, dropped, floored = [], 0, 0
    for row in rows:
        if row[0] == "_":
            lines.append(row)
            continue
        reading, word, score_s = row.split()
        action = rejected.get((reading, word))
        if action == "drop":
            if "-" not in reading and single_counts.get(reading, 0) <= 1:
                print(f"kept {reading} {word}: sole character for syllable", file=sys.stderr)
                lines.append(row)
            else:
                if "-" not in reading:
                    single_counts[reading] -= 1
                dropped += 1
            continue
        if action == "floor":
            score = float(score_s)
            if score > FLOOR:
                lines.append(line(reading, word, FLOOR))
                floored += 1
                continue
        lines.append(row)

    known = {}
    for row in lines:
        if row[0] == "_":
            continue
        reading, word, score_s = row.split()
        known.setdefault(word, {})[reading] = float(score_s)

    added = 0
    for word, explicit in parse_reported(reported_path):
        if explicit:
            if explicit not in known.get(word, {}):
                lines.append(line(explicit, word, TERM_SCORE))
                known.setdefault(word, {})[explicit] = TERM_SCORE
                added += 1
            continue
        if word in known:
            continue
        derived = place_readings(known, word)
        if not derived:
            print(f"curated: cannot derive reading for {word}", file=sys.stderr)
            continue
        for reading in derived:
            lines.append(line(reading, word, TERM_SCORE))
            known.setdefault(word, {})[reading] = TERM_SCORE
            added += 1

    print(f"curated: {added} added, {floored} floored, {dropped} dropped", file=sys.stderr)
    write(lines)


def rebase(new_path, old_path, trained_path):
    new_words = read_data(new_path).keys()
    with open(old_path, encoding="utf-8") as f:
        old_keys = {tuple(l.split()[:2]) for l in f}
    added = []
    with open(trained_path, encoding="utf-8") as f:
        for l in f:
            l = l.rstrip("\n")
            if l.startswith("#") or not l.strip() or tuple(l.split()[:2]) in old_keys:
                continue
            if l.split()[1] not in new_words:
                added.append(l)
    if not (added):
        raise AssertionError("the trained dictionary adds nothing to the old one: wrong files?")
    print(f"{len(added)} added lines kept", file=sys.stderr)
    with open(new_path, encoding="utf-8") as f:
        lines = [l.rstrip("\n") for l in f if not l.startswith("#") and l.strip()]
    write(lines + added)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")  # the engine reads LF lines, also from Windows
    sys.stderr.reconfigure(encoding="utf-8")
    command, data, *rest = sys.argv[1:]
    if command == "chewing":
        chewing(data, *rest)
    elif command == "mined":
        mined(data, *rest)
    elif command == "places":
        places(data, *rest)
    elif command == "listed":
        listed(data, *rest)
    elif command == "complements":
        complements(data)
    elif command == "merge":
        merge(data, rest)
    elif command == "readings":
        readings(data, *rest)
    elif command == "curated":
        curated(data, *rest)
    elif command == "rebase":
        rebase(data, *rest)
    else:
        sys.exit(__doc__)
