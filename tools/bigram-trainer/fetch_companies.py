"""Taiwan public company names from FSC/MOPS Open Data (Open Government Data License v1.0).
Outputs word TAB mops:<market>:<code> lines for listed_candidates.py / supplement.py listed.
Usage:
  fetch_companies.py [market...] > companies.tsv   (default: all markets)
  fetch_companies.py --list                        (print available market names)
"""
import argparse
import csv
import io
import re
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from https_download import download

HAN = re.compile(r"[一-鿿]{2,8}")
# Match train.sh: everyday Taiwanese text and McBopomofo's dictionary use 布 台 帳.
TW_NORM = str.maketrans({"佈": "布", "臺": "台", "賬": "帳"})

SHORT_SUFFIX = re.compile(r"(?:\*?-KY\*?|-DR|-創|\*)+$")
FOREIGN_PREFIX = re.compile(r"^(?:(?:英屬)?(?:開曼群島|維京群島|蓋曼群島|百慕達|薩摩亞|新加坡|香港|美|日|韓)商|開曼群島)")
LEGAL_SUFFIX = re.compile(r"(?:[（(]開曼[）)])?(?:股份)?有限公司$|(?:\(股\)|（股）)公司$")

MARKETS = {
    "listed": "https://mopsfin.twse.com.tw/opendata/t187ap03_L.csv",
    "otc": "https://mopsfin.twse.com.tw/opendata/t187ap03_O.csv",
    "emerging": "https://mopsfin.twse.com.tw/opendata/t187ap03_R.csv",
    "public": "https://mopsfin.twse.com.tw/opendata/t187ap03_P.csv",
}


def normalize_short(raw):
    text = SHORT_SUFFIX.sub("", raw.strip()).translate(TW_NORM)
    return text if HAN.fullmatch(text) else ""


def normalize_full(raw):
    text = raw.strip()
    text = FOREIGN_PREFIX.sub("", text)
    text = LEGAL_SUFFIX.sub("", text)
    text = re.sub(r"[（(]開曼[）)]$", "", text)
    text = text.translate(TW_NORM)
    return text if HAN.fullmatch(text) else ""


def extract_terms(rows, market):
    """Yield (word, source_tag) pairs from MOPS CSV rows."""
    seen = set()
    for row in rows:
        code = row.get("公司代號", "").strip()
        for raw, norm in ((row.get("公司簡稱", ""), normalize_short), (row.get("公司名稱", ""), normalize_full)):
            word = norm(raw)
            if word and word not in seen:
                seen.add(word)
                yield word, f"mops:{market}:{code}"


def fetch_csv(url):
    request = urllib.request.Request(url, headers={"User-Agent": "ProjectKey/1.0"})
    raw = download(request, timeout=30).read().decode("utf-8-sig")
    return list(csv.DictReader(io.StringIO(raw)))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="List available market names")
    parser.add_argument("markets", nargs="*", help="Subset of markets to fetch (default: all)")
    args = parser.parse_args(argv)
    if args.list:
        for name in MARKETS:
            print(name)
        return 0
    selected = args.markets or list(MARKETS)
    unknown = [m for m in selected if m not in MARKETS]
    if unknown:
        raise SystemExit(f"unknown market(s): {', '.join(unknown)} (valid: {', '.join(MARKETS)})")

    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    emitted = set()
    for market in selected:
        rows = fetch_csv(MARKETS[market])
        count = 0
        for word, tag in extract_terms(rows, market):
            if word not in emitted:
                emitted.add(word)
                print(f"{word}\t{tag}")
                count += 1
        print(market, count, "from", len(rows), "companies", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
