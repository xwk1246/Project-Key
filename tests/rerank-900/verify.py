"""Compare a freshly built decoder with the fixed 625d6fe replay. Run build.sh first."""
import concurrent.futures
import csv
import subprocess
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
root = here.parents[1]
build = Path(sys.argv[1]).resolve()
models = Path('/usr/share/fcitx5/projectkey')
mcb = root / 'platforms/linux/build/mcbopomofo'
decoder = root / 'core/engine/model/LatticeDecoder.cpp'
exe = build / 'verify'
subprocess.run(['/usr/bin/sha256sum', '-c', 'models.sha256'], cwd=here, check=True)
objects = ('replay Lexicon Bigram CharModel SentenceModel PersonalModel UserChoices MixedWords '
           'InputMacro Composer GridComposer ZhuyinComposer Reading PinyinIndex PinyinComposer JapaneseComposer').split()
libs = ['libMcBopomofoLMLib.a', 'Mandarin/libMandarinLib.a', 'gramambular2/libgramambular2_lib.a']
subprocess.run(['/usr/bin/c++', '-std=c++20', '-O3', '-pthread', '-Icore/engine', '-I'+str(mcb/'Source/Engine'),
                str(decoder), *[x+'.o' for x in objects], *[str(mcb/x) for x in libs], '-o', exe], cwd=build, check=True)

with (here/'results.tsv').open() as f:
    rows = list(csv.reader(f, delimiter='\t', quoting=csv.QUOTE_NONE))[1:]
if not (len(rows) == 1800 and len({r[3] for r in rows}) == 900):
    raise AssertionError('Failed check: len(rows) == 1800 and len({r[3] for r in rows}) == 900')
inputs = {r[0]: r[4] for r in rows}
if not (len(inputs) == 900):
    raise AssertionError('Failed check: len(inputs) == 900')
inputs['control'] = 'ㄏㄡˋ ㄒㄩㄢˇ ㄗˋ ㄔㄨㄤ ㄎㄡˇ'


def replay(chunk):
    data = ''.join(f'{key}\t{inputs[key]}\n' for key in chunk)
    result = subprocess.run([exe, models], input=data, text=True, capture_output=True, check=True)
    return [line.split('\t') for line in result.stdout.splitlines()]


with concurrent.futures.ThreadPoolExecutor(8) as pool:
    batches = pool.map(replay, [list(inputs)[i::8] for i in range(8)])
    output = {(k,m): (keys,base,text) for batch in batches for k,m,keys,base,text in batch}
if not (len(output) == 1802):
    raise AssertionError('Failed check: len(output) == 1802')
for mode in ('拼音','注音'):
    if not (output['control',mode][-1] == '候選字窗口'):
        raise AssertionError("Failed check: output['control', mode][-1] == '候選字窗口'")
with (here/'verified.tsv').open('w') as f:
    writer = csv.writer(f, delimiter='\t', lineterminator='\n', quoting=csv.QUOTE_NONE)
    writer.writerow('編號 題組 輸入 原句 自動注音 按鍵 重排前 修正前 修正後 變化'.split())
    for k,group,mode,target,reading,_,keys,base,_,prev,*_rest in rows:
        actual, initial, text = output[k,mode]
        if not ((actual,initial) == (keys,base)):
            raise AssertionError((k, mode))
        change = '不變' if prev == text else '改對' if text == target else '退步' if prev == target else '皆未命中'
        writer.writerow([k,group,mode,target,reading,keys,base,prev,text,change])
for mode in ('拼音','注音'):
    sample = [r for r in rows if r[2] == mode]
    print(mode, '修正前', sum(r[3] == r[9] for r in sample),
          '修正後', sum(r[3] == output[r[0],mode][-1] for r in sample))
    for r in sample:
        if r[9] == r[3] and output[r[0], mode][-1] != r[3]:
            raise AssertionError(r[0])
