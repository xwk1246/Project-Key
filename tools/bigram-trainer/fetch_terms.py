"""Taiwan's wording of the terms in Chinese Wikipedia's conversion groups (Module:CGroup/*, Template:CGroup/*;
CC BY-SA 4.0): anime, games, films, computing, medicine and the rest. Usage: fetch_terms.py <out.tsv>
Each row: word, TAB, group page@revision."""
import json
import re
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from https_download import download

API = "https://zh.wikipedia.org/w/api.php"


def get(**params):
    url = API + "?" + urllib.parse.urlencode(dict(params, format="json", formatversion=2))
    for attempt in range(5):
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "lexicon-research/0.1 (generic client)"})
            return json.load(download(request, timeout=60))
        except Exception as error:  # the API asks clients to back off and retry
            print("retry", error, file=sys.stderr)
            time.sleep(5 * (attempt + 1))
    raise SystemExit("the API does not answer")


titles = []
for namespace in (828, 10):
    more = {}
    while True:
        page = get(action="query", list="allpages", apnamespace=namespace, apprefix="CGroup/", aplimit=500, **more)
        titles += [p["title"] for p in page["query"]["allpages"]]
        if "continue" not in page:
            break
        more = page["continue"]
print(len(titles), "group pages", file=sys.stderr)
han = re.compile(r"^[一-鿿]{2,8}$")
term = re.compile(r"zh-tw\s*:\s*([^;'\"|}\]]+)")
other = re.compile(r"zh-hant\s*:\s*([^;'\"|}\]]+)")
rows = set()
for i in range(0, len(titles), 40):
    page = get(action="query", prop="revisions", rvprop="content|ids", rvslots="main", titles="|".join(titles[i:i + 40]))
    for p in page["query"]["pages"]:
        if "revisions" not in p:
            continue
        revision = p["revisions"][0]
        text = revision["slots"]["main"]["content"]
        for rule in re.findall(r"(?:Item\s*\(|\{\{CItem)(.*)", text):
            found = term.findall(rule) or other.findall(rule)
            for word in found:
                if han.match(word.strip()):
                    rows.add((word.strip(), f"{p['title']}@{revision['revid']}"))
    time.sleep(1)
with open(sys.argv[1], "w", encoding="utf-8", newline="\n") as out:
    for word, source in sorted(rows):
        out.write(f"{word}\t{source}\n")
print(len({w for w, _ in rows}), "words", file=sys.stderr)
