"""Proper nouns in Traditional Chinese from Wikidata (CC0), as terms for supplement.py listed.
Covers people, fictional characters, Taiwan transit stations, schools, hospitals, organizations,
and anime/manga/video game titles.
Usage:
  fetch_names.py [group...] > names.tsv   (word TAB wikidata:<item>:<group>; default: all groups)
  fetch_names.py --list                   (print available group names)
Needs opencc-python-reimplemented when running queries."""
import argparse
import json
import re
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from https_download import download

HAN = re.compile(r"[一-鿿]{2,8}")
ORDER = ("zh-tw", "zh-hant", "zh-hk", "zh")
TRAD_ONLY = ("zh-tw", "zh-hant", "zh-hk")
TW_HANT_ONLY = ("zh-tw", "zh-hant")
# Match train.sh: everyday Taiwanese text and McBopomofo's dictionary use 布 台 帳.
TW_NORM = str.maketrans({"佈": "布", "臺": "台", "賬": "帳"})

# Each query stays under Wikidata's 60 s limit and 10 MB reply; large classes shard by last QID digit.
GROUPS = {
    "taiwan": ["?p wdt:P27 wd:Q865 ; wdt:P31 wd:Q5 ."],
    "japan": [f'?p wdt:P27 wd:Q17 ; wdt:P31 wd:Q5 ; wdt:P21 wd:{sex} . FILTER(STRENDS(STR(?p), "{digit}"))'
              for sex in ("Q6581097", "Q6581072") for digit in "0123456789"],
    "character": [f"?p wdt:P31 wd:{kind} ." for kind in (
        "Q80447738", "Q87576284", "Q1569167", "Q15632617", "Q15773347",
        "Q1114461", "Q15711870", "Q3658341", "Q25917105",
    )],
    "vtuber": ["{ ?p wdt:P106 wd:Q55155641 } UNION { ?p wdt:P31 wd:Q55155641 }"],
    "character_alias": [
        "?p wdt:P31 ?t . VALUES ?t { wd:Q80447738 wd:Q87576284 wd:Q1569167 wd:Q55155641 }",
        "?p wdt:P106 wd:Q55155641 .",
    ],
    "tw_station": ["?p wdt:P17 wd:Q865 ; wdt:P31 ?t . VALUES ?t { wd:Q55488 wd:Q928830 wd:Q1339195 }"],
    "tw_school": ["?p wdt:P17 wd:Q865 ; wdt:P31 ?t . VALUES ?t { wd:Q3918 wd:Q1365560 wd:Q38723 wd:Q9826 }"],
    "tw_hospital": ["?p wdt:P17 wd:Q865 ; wdt:P31 wd:Q16917 ."],
    "tw_org": ["?p wdt:P17 wd:Q865 ; wdt:P31 ?t . VALUES ?t { wd:Q4830453 wd:Q783794 wd:Q891723 wd:Q327333 }"],
    "work_acg": ["?p wdt:P31 ?t . VALUES ?t { wd:Q1107 wd:Q63952888 wd:Q8274 wd:Q21198342 wd:Q747381 }"],
    "work_game": [f'?p wdt:P31 wd:Q7889 . FILTER(STRENDS(STR(?p), "{digit}"))' for digit in "0123456789"],
}
GROUP_LANGS = {"work_game": TRAD_ONLY, "character_alias": TW_HANT_ONLY}
GROUP_PREDICATE = {"character_alias": "skos:altLabel"}


def normalize_label(label, lang, to_trad=None):
    if lang == "zh" and to_trad is not None:
        label = to_trad.convert(label)
    label = label.translate(TW_NORM)
    return label if HAN.fullmatch(label) else ""


def ask(where, langs=ORDER, predicate="rdfs:label"):
    lang_list = ", ".join(f'"{code}"' for code in langs)
    query = ("SELECT ?p ?lang ?l WHERE { " + where +
             f' ?p {predicate} ?l . BIND(lang(?l) AS ?lang) FILTER(?lang IN ({lang_list})) }}')
    url = "https://query.wikidata.org/sparql?format=json&query=" + urllib.parse.quote(query)
    for attempt in range(4):
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "corpus-fetch/1.0"})
            return json.load(download(request, timeout=120))["results"]["bindings"]
        except Exception as error:
            print(where, error, file=sys.stderr)
            time.sleep(20 * (attempt + 1))
    return []


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="List available Wikidata proper-noun groups")
    parser.add_argument("groups", nargs="*", help="Subset of groups to fetch (default: all)")
    args = parser.parse_args(argv)
    if args.list:
        for name in GROUPS:
            print(name)
        return 0
    selected = args.groups or list(GROUPS)
    unknown = [g for g in selected if g not in GROUPS]
    if unknown:
        raise SystemExit(f"unknown group(s): {', '.join(unknown)} (valid: {', '.join(GROUPS)})")

    import opencc

    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    to_trad = opencc.OpenCC("s2t")
    for group in selected:
        langs = GROUP_LANGS.get(group, ORDER)
        predicate = GROUP_PREDICATE.get(group, "rdfs:label")
        if predicate == "skos:altLabel":
            seen = set()
            for where in GROUPS[group]:
                for row in ask(where, langs=langs, predicate=predicate):
                    item, lang, label = row["p"]["value"].rsplit("/", 1)[1], row["lang"]["value"], row["l"]["value"]
                    clean = normalize_label(label, lang, to_trad=to_trad)
                    if clean and (clean, item) not in seen:
                        seen.add((clean, item))
                        print(f"{clean}\twikidata:{item}:{group}")
            print(group, len(seen), file=sys.stderr)
            continue
        best = {}
        for where in GROUPS[group]:
            for row in ask(where, langs=langs, predicate=predicate):
                item, lang, label = row["p"]["value"].rsplit("/", 1)[1], row["lang"]["value"], row["l"]["value"]
                if item not in best or langs.index(lang) < langs.index(best[item][0]):
                    best[item] = (lang, label)
        count = 0
        for item, (lang, label) in sorted(best.items()):
            clean = normalize_label(label, lang, to_trad=to_trad)
            if clean:  # names with a dot, Latin letters or a bracketed note are left out
                print(f"{clean}\twikidata:{item}:{group}")
                count += 1
        print(group, count, "of", len(best), file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
