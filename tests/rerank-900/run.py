"""python3 tests/rerank-900/run.py /absolute/build/dir opus gemini gpt63"""
from pathlib import Path
import concurrent.futures, csv, re, subprocess, sys
here = Path(__file__).resolve().parent
root = here.parents[1]
sys.path.insert(0,str(root/'tools/corpus-evaluator'))
import annotate
build = Path(sys.argv[1]).resolve(strict=True)
models = Path('/usr/share/fcitx5/projectkey')
if not ((models/'models-version.txt').read_text().strip() == '2026-12-11'):
    raise AssertionError("Failed check: (models / 'models-version.txt').read_text().strip() == '2026-12-11'")
lex = annotate.load_lexicon(root/'platforms/linux/build/mcbopomofo/Source/Data')
# All readings are fixed before either decoder sees them.
rows = {}
for author in sys.argv[2:]:
    texts = (here/f'{author}.txt').read_text().splitlines()
    if not (len(texts)==len(set(texts))==300):
        raise AssertionError('Failed check: len(texts) == len(set(texts)) == 300')
    for i,text in enumerate(texts,1):
        if not (re.fullmatch('[一-鿿]{8,22}',text)):
            raise AssertionError((author,i,text))
        reading, flags = annotate.annotate(text,*lex)
        if not (len(reading.split()) == len(text)):
            raise AssertionError(text)
        rows[f'{author}-{i:03}'] = [text,reading,','.join(flags)]
def run(pair):
    ver, chunk = pair
    data = ''.join(f'{k}\t{rows[k][1]}\n' for k in chunk)
    result = subprocess.run([build/ver,models],input=data,text=True,capture_output=True)
    if result.returncode: raise RuntimeError(result.stderr)
    parsed = {}
    for line in result.stdout.splitlines():
        k,mode,keys,base,output = line.split('\t')
        parsed[k,mode] = keys,base,output
    if not (len(parsed)==2*len(chunk)):
        raise AssertionError('Failed check: len(parsed) == 2 * len(chunk)')
    return ver, parsed
versions = ['806304a','625d6fe']
answers = {ver:{} for ver in versions}
with concurrent.futures.ThreadPoolExecutor(8) as pool:
    jobs = [(ver,list(rows)[i::4]) for i in range(4) for ver in versions]
    for ver,parsed in pool.map(run,jobs):
        answers[ver].update(parsed)
        print(ver,len(answers[ver]),flush=True)
for author in sys.argv[2:]:
    with (here/f'{author}.tsv').open('w') as f:
        w=csv.writer(f,delimiter='\t',lineterminator='\n',quoting=csv.QUOTE_NONE)
        w.writerow(['編號','類型','輸入法','原句','自動注音','多音提示','按鍵','重排前','舊版重排','新版重排'])
        for k,row in rows.items():
            if not k.startswith(author+'-'):continue
            for mode in ['拼音','注音']:
                a,b=[answers[v][k,mode] for v in versions]
                if not (a[:2]==b[:2]):
                    raise AssertionError((k,a,b))
                w.writerow([k,'長詞' if int(k.split('-')[1])<=150 else '日常',mode,*row,*a,b[-1]])
