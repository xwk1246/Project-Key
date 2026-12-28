"""python3 tests/polyphone-300/run.py <replay 執行檔> <修改後的模型資料夾>

以 tests/rerank-900/replay.cpp 回放三組句子，比較正式模型與修改後模型的首選。"""
from pathlib import Path
import collections, concurrent.futures, csv, re, subprocess, sys

here = Path(__file__).resolve().parent
exe, patched = Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2])
models = Path('/usr/share/fcitx5/projectkey')
if not ((models/'models-version.txt').read_text().strip() == '2026-12-11'):
    raise AssertionError("Failed check: (models / 'models-version.txt').read_text().strip() == '2026-12-11'")

score = {}  # (讀音, 字) -> 分數
for line in (models/'data.txt').read_text().splitlines():
    parts = line.split(' ')
    if len(parts) == 3 and len(parts[1]) == 1:
        score[parts[0], parts[1]] = parts[2]

rows = {}
for author in ('gemini', 'gpt63', 'opus'):
    lines = (here/f'{author}.tsv').read_text().splitlines()
    if not ([l[0] for l in lines] == ['A']*50 + ['B']*25 + ['C']*25):
        raise AssertionError(author)
    for i, line in enumerate(lines, 1):
        group, text, target, reading = line.split('\t')
        syllables = reading.split(' ')
        if not (re.fullmatch('[一-鿿]{8,22}', text) and target in text):
            raise AssertionError((author, i, text))
        if not (len(syllables) == len(text)):
            raise AssertionError((author, i, text))
        for syllable, char in zip(syllables, text):
            # 詞典沒有這個單字讀音時照樣回放，列出來供人工核對標音
            if (syllable, char) not in score:
                print('詞典無此單字讀音', f'{author}-{i:03}', text, char, syllable)
        rows[f'{author}-{i:03}'] = [group, target, score.get((syllables[text.index(target)], target), '無'), text, reading]
if not (len({r[3] for r in rows.values()}) == 300):
    raise AssertionError('Failed check: len({r[3] for r in rows.values()}) == 300')


def replay(job):
    directory, chunk = job
    data = ''.join(f'{k}\t{rows[k][4]}\n' for k in chunk)
    result = subprocess.run([exe, directory], input=data, text=True, capture_output=True, check=True)
    return directory, [line.split('\t') for line in result.stdout.splitlines()]


answers = collections.defaultdict(dict)
with concurrent.futures.ThreadPoolExecutor(8) as pool:
    for directory, lines in pool.map(replay, [(d, list(rows)[i::4]) for d in (models, patched) for i in range(4)]):
        for k, mode, keys, _, text in lines:
            answers[directory][k, mode] = keys, text
if not (len(answers[models]) == len(answers[patched]) == 600):
    raise AssertionError('Failed check: len(answers[models]) == len(answers[patched]) == 600')

out = []
for k, (group, target, weight, text, reading) in rows.items():
    for mode in ('拼音', '注音'):
        (keys, before), (_, after) = answers[models][k, mode], answers[patched][k, mode]
        change = '不變' if before == after else '改對' if after == text else '改錯' if before == text else '皆未命中'
        out.append([k, group, target, weight, mode, text, reading, keys, before, after, change])
with (here/'results.tsv').open('w') as f:
    w = csv.writer(f, delimiter='\t', lineterminator='\n', quoting=csv.QUOTE_NONE)
    w.writerow('編號 題組 目標字 目標讀音分數 輸入 原句 注音 按鍵 正式模型 修改後 變化'.split())
    w.writerows(out)

for mode in ('拼音', '注音'):
    print(mode, '題組 句數 正式命中 修改後命中 改對 改錯 其他變動')
    for group in 'ABC全':
        g = [r for r in out if r[4] == mode and group in (r[1], '全')]
        print(' ', group, len(g), sum(r[5] == r[8] for r in g), sum(r[5] == r[9] for r in g),
              *[sum(r[10] == c for r in g) for c in ('改對', '改錯', '皆未命中')])
