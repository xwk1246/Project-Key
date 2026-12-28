#!/usr/bin/env python3
"""Downloads the plain text of Japanese Wikipedia articles created in a period.

Usage: collect_wiki.py <from ISO time> <to ISO time> > articles.jsonl

One JSON object per article: url, title, created, text (the plain text of the current
revision's lead section, from the TextExtracts API, which gives whole articles only one at a time). Redirects and pages that are gone are skipped.
"""
import json
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from https_download import download

API = "https://ja.wikipedia.org/w/api.php"
AGENT = "fair-eval-collector/1.0"


def get(params):
    url = API + "?" + urllib.parse.urlencode({**params, "format": "json", "formatversion": 2})
    for attempt in range(6):
        try:
            with download(urllib.request.Request(url, headers={"User-Agent": AGENT}), timeout=60) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            if error.code != 429 or attempt == 5:
                raise
            time.sleep(int(error.headers.get("Retry-After") or 30))


def created(start, end):
    params = {"action": "query", "list": "logevents", "letype": "create", "lenamespace": 0,
              "lestart": end, "leend": start, "lelimit": 500}
    while True:
        reply = get(params)
        for event in reply["query"]["logevents"]:
            yield event["pageid"], event["timestamp"]
        if "continue" not in reply:
            return
        params.update(reply["continue"])
        time.sleep(1)


def main():
    start, end = sys.argv[1], sys.argv[2]
    pages = dict(created(start, end))
    ids = sorted(pages)
    for at in range(0, len(ids), 20):
        reply = get({"action": "query", "prop": "extracts|info", "explaintext": 1, "exintro": 1, "exlimit": 20, "inprop": "url",
                     "pageids": "|".join(map(str, ids[at:at + 20])), "redirects": 0})
        for page in reply["query"]["pages"]:
            if page.get("missing") or page.get("redirect") or page.get("pageid") not in pages or not page.get("extract"):
                continue
            print(json.dumps({"url": page["fullurl"], "title": page["title"], "created": pages[page["pageid"]],
                              "text": page["extract"]}, ensure_ascii=False), flush=True)
        time.sleep(3)


if __name__ == "__main__":
    main()
