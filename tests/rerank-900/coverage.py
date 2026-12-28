"""Instrument a temporary decoder copy to check whether the final rerank scored a detached suffix."""
import csv, subprocess, sys, concurrent.futures
from pathlib import Path
here=Path(__file__).resolve().parent
d=Path(sys.argv[1]).resolve(strict=True)
engine=d/'core/engine'
mcb=here.parents[1]/'platforms/linux/build/mcbopomofo'
dec=(engine/'model/LatticeDecoder.cpp').read_text()
probe=(here/'replay.cpp').read_text()
(d/'diag.cpp').write_text('int hits=0;\n'+dec.replace('adjusted -= kDetachedSuffixPenalty;', '{++hits; adjusted -= kDetachedSuffixPenalty;}'))
(d/'diagmain.cpp').write_text('extern int hits;\n'+probe.replace('a.refine();','hits=0; a.refine();').replace('<< a.text() <<','<< a.text() << "\\t" << hits <<'))
exe=d/'coverage'
if not exe.exists():
    subprocess.run(['/usr/bin/c++','-O3','-std=c++20','-pthread','-I'+str(engine),'-I'+str(mcb/'Source/Engine'),'diag.cpp','diagmain.cpp',*[str(p) for p in sorted(d.glob('*.o')) if p.stem not in ('old','LatticeDecoder','replay')],*[str(mcb/p) for p in ('libMcBopomofoLMLib.a','Mandarin/libMandarinLib.a','gramambular2/libgramambular2_lib.a')],'-o',exe],cwd=d,check=True)
rows={}
for name in sys.argv[2:]:
    with (here/(name+'.tsv')).open() as f:
        for r in list(csv.reader(f,delimiter='\t',quoting=csv.QUOTE_NONE))[1:]:
            rows[r[0],r[2]]=r
def replay(chunk):
    result=subprocess.run([exe,'/usr/share/fcitx5/projectkey'],input=''.join(f'{k}\t{rows[k,"拼音"][4]}\n' for k in chunk),text=True,capture_output=True,check=True)
    for line in result.stdout.splitlines():
        k,mode,keys,base,output,hits=line.split('\t')
        r=rows[k,mode]
        if not ((keys,base,output)==(r[6],r[7],r[9])):
            raise AssertionError('Failed check: (keys, base, output) == (r[6], r[7], r[9])')
        r.append(int(hits))
ids=list(dict.fromkeys(k for k,m in rows))
with concurrent.futures.ThreadPoolExecutor(6) as pool:
    list(pool.map(replay,[ids[i::6] for i in range(6)]))
for name in sys.argv[2:]:
    with (here/(name+'-coverage.tsv')).open('w') as f:
        print('編號','輸入法','重排時觸發次數',sep='\t',file=f)
        for (k,m),r in rows.items():
            if k.startswith(name+'-'):
                if not (len(r)==11):
                    raise AssertionError('Failed check: len(r) == 11')
                print(k,m,r[-1],sep='\t',file=f)
