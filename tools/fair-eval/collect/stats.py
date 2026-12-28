"""Per-agency release and sentence counts for news.jsonl (sentences split on 。！？)."""
import collections, json, os, re, sys
sys.stdout.reconfigure(encoding="utf-8")
path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "news.jsonl")
rel, sen, chars = collections.Counter(), collections.Counter(), collections.Counter()
for line in open(path, encoding="utf-8"):
    r = json.loads(line)
    if not (r["body"] and r["published"] and r["url"] and r["title"]):
        raise AssertionError(r["url"])
    n = sum(1 for s in re.split(r"[。！？]", r["body"]) if re.search(r"[一-鿿]", s))
    rel[r["agency"]] += 1
    sen[r["agency"]] += n
    chars[r["agency"]] += len(r["body"])
tot = sum(rel.values())
for a, n in rel.most_common():
    print(f"{a}\t{n}\t{sen[a]}\t{chars[a]}\t{100*n/tot:.0f}%")
print(f"TOTAL\t{tot}\t{sum(sen.values())}\t{sum(chars.values())}")
