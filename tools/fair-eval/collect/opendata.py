"""Collect the registers that come from open-data interfaces into <out>/<register>.jsonl ({"url", "body", ...} per line).

usage: opendata.py speech|wiki|travel|health --since=2026-12-14 --out=DIR [--until=2026-12-31]

speech  Legislative Yuan gazette transcripts (v2.ly.govapi.tw), sittings held on or after --since: what members and
        officials said in plenary and committee meetings. The chair's lines and everything that is not a speaker's
        paragraph (bills read out, vote lists) are left out.
wiki    Chinese Wikipedia articles created from --since to --until (CC BY-SA 4.0). Run it at least three days after
        --until, so pages deleted as copies or hoaxes are gone. Articles written in Simplified characters are left out.
travel  Tourism Administration event records (OGDL) whose EventID is not in <out>/travel-baseline.json, the list saved
        by `travel --baseline` on the day the protocol was registered: records that appeared after it.
health  Press releases of the Health Promotion Administration (its news interface) and the Centers for Disease
        Control (its press-release list), published from --since to --until.
"""
import json, os, re, sys, time, zipfile, io, datetime
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.stdout.reconfigure(encoding="utf-8")
import requests
import web

OPT = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
OUT = OPT.get("out", web.FRESH)
web.RAW = os.path.join(OUT, "raw")
SINCE, UNTIL = OPT.get("since", ""), OPT.get("until", "9999")
HAN = re.compile(r"[一-鿿]")
LY = "https://v2.ly.govapi.tw"
SPEAKER = re.compile(r"^([一-鿿]{2,12})：(.+)$")
EVENTS = "https://media.taiwan.net.tw/XMLReleaseAll_public/v2.0/Zh_tw/Event-json.zip"
WIKI = "https://zh.wikipedia.org/w/api.php"
HPA = "https://www.hpa.gov.tw/wf/newsapi.ashx"
CDC = "https://www.cdc.gov.tw"
# robots.txt keeps crawlers out of /w/; api.php is the interface Wikimedia provides for programs (mediawiki.org/wiki/API:Etiquette),
# so it is called directly, one request at a time, with a User-Agent that says what this is.
WIKI_UA = "fair-eval-collector/1.0 (input method benchmark test set; one-off collection)"


def write(name, records):
    path = os.path.join(OUT, name)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for r in records:
            f.write(json.dumps(r, ensure_ascii=False) + "\n")
    print("wrote", len(records), path)


def speech():
    out, docs = [], {}
    page = 1
    while True:  # newest gazettes first; stop at the first page with nothing published since --since
        got = json.loads(web.get(f"{LY}/gazettes?limit=50&page={page}", cache=False))["gazettes"]
        fresh = [g for g in got if g["發布日期"] >= SINCE]
        for g in fresh:
            agendas = json.loads(web.get(f"{LY}/gazettes/{g['公報編號']}/agendas?limit=200"))["gazetteagendas"]
            for a in agendas:
                # 類別代碼 1 = plenary, 3 = committee; the others are written answers, minutes and indexes
                if a["類別代碼"] in (1, 3) and a["會議日期"] and SINCE <= min(a["會議日期"]) and max(a["會議日期"]) <= UNTIL:
                    for d in a["處理後公報網址"]:
                        if d["type"] == "txt":
                            docs.setdefault(d["url"], (a["會議日期"][0], g["發布日期"], a["公報網網址"]))
        if not fresh or len(got) < 50:
            break
        page += 1
    previous = set()
    path = os.path.join(OUT, "speech.jsonl")
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as records:
            previous = {json.loads(row)["url"] for row in records if row.strip()}
    for url, (held, published, gazette) in sorted(docs.items()):
        paras = []
        try:
            text = web.get(url)
        except requests.HTTPError as e:  # the agenda list names some text files the server does not have
            if e.response is None or e.response.status_code != 404 or url in previous:
                raise
            print("no published transcript", url, file=sys.stderr)
            continue
        for line in text.split("\n"):
            m = SPEAKER.match(line.strip())
            if m and m.group(1) != "主席" and len(HAN.findall(m.group(2))) >= 30:
                paras.append(m.group(2))
        if paras:
            out.append(dict(url=url, gazette=gazette, held=held, published=published, body="\n".join(paras)))
    if not out:
        raise SystemExit("No speech records collected. No files replaced.")
    write("speech.jsonl", out)


def simplified(text):
    """Written in Simplified characters: over 1% of the Han characters are outside Big5."""
    han = HAN.findall(text)
    return sum(1 for c in han if not c.encode("big5", "ignore")) > len(han) / 100


def wiki_api(**params):
    for attempt in range(6):
        web._wait("zh.wikipedia.org")
        r = requests.get(WIKI, params=dict(params, format="json", formatversion=2), headers={"User-Agent": WIKI_UA}, timeout=40)
        if r.status_code != 429:
            break
        time.sleep(int(r.headers.get("Retry-After", 0)) or 30 * (attempt + 1))  # rate limited: wait as told, then ask again
    r.raise_for_status()
    return r.json()


def wiki():
    if not (SINCE and UNTIL != "9999"):
        raise AssertionError("wiki needs --since and --until")
    created, cont = [], {}
    while True:
        d = wiki_api(action="query", list="recentchanges", rctype="new", rcnamespace=0, rcshow="!redirect|!bot", rclimit=500, rcdir="newer",
                     rcstart=f"{SINCE}T00:00:00+08:00", rcend=f"{UNTIL}T23:59:59+08:00", rcprop="title|timestamp|ids|sizes", **cont)
        created += [c for c in d["query"]["recentchanges"] if c["newlen"] >= 1500]  # stubs give no running text
        if "continue" not in d:
            break
        cont = d["continue"]
    out = []
    for c in created:
        # variant=zh keeps the text as written, without the site's script conversion
        d = wiki_api(action="query", prop="extracts|info", explaintext=1, exsectionformat="wiki", pageids=c["pageid"], variant="zh")
        page = d["query"]["pages"][0]
        text = page.get("extract") or ""
        if page.get("missing") or page.get("redirect") or not text or simplified(text):
            continue
        text = re.split(r"\n==+\s*(參考文獻|參考資料|參考來源|注釋|註釋|腳註|外部連結|外部鏈接|參見|延伸閱讀|相關條目)\s*==+", text)[0]
        paras = [p.strip() for p in text.split("\n") if p.strip() and not p.startswith("=")]
        if paras:
            out.append(dict(url=f"https://zh.wikipedia.org/?curid={c['pageid']}", title=page["title"], created=c["timestamp"],
                            revid=page.get("lastrevid"), licence="CC BY-SA 4.0", body="\n".join(paras)))
    write("wiki.jsonl", out)


def travel():
    r = requests.get(EVENTS, headers={"User-Agent": web.UA}, timeout=120)
    r.raise_for_status()
    events = json.loads(zipfile.ZipFile(io.BytesIO(r.content)).read("EventList.json").decode("utf-8-sig"))["Events"]
    base = os.path.join(OUT, "travel-baseline.json")
    if "--baseline" in sys.argv:
        with open(base, "w", encoding="utf-8") as f:
            json.dump({"saved": datetime.date.today().isoformat(), "ids": sorted(e["EventID"] for e in events)}, f)
        print("baseline of", len(events), "events ->", base)
        return
    with open(base, encoding="utf-8") as f:
        known = set(json.load(f)["ids"])
    out = [dict(url=f"https://data.gov.tw/dataset/7778#{e['EventID']}", name=e["EventName"], provider=(e.get("Organizations") or [{}])[0].get("Name"), body=e["Description"])
           for e in events if e["EventID"] not in known and len(HAN.findall(e.get("Description") or "")) >= 30]
    write("travel.jsonl", out)


def health():
    from bs4 import BeautifulSoup
    import extract
    y, m, d = SINCE.split("-")
    r = requests.get(HPA, params={"startdate": f"{y}/{int(m)}/{int(d)}"}, headers={"User-Agent": web.UA}, timeout=60)
    r.raise_for_status()
    # the interface gives links to an internal address; the public pages have the same path
    out = [dict(url=re.sub(r"^https?://[^/]+", "https://www.hpa.gov.tw", e["連結網址"]), title=e["標題"], published=e["發布日期"], agency="衛生福利部國民健康署",
                body="\n".join(extract.paragraphs(BeautifulSoup(e["內容"], "html.parser"))))
           for e in json.loads(r.content.decode("utf-8-sig")) if SINCE <= e["發布日期"] <= UNTIL]
    # the list shows the date as separate year-month and day boxes, so each release's own page gives the date;
    # the list is newest first, and reading stops at the first page with nothing recent enough
    for page in range(1, 30):
        soup = BeautifulSoup(web.get(f"{CDC}/Bulletin/List/MmgtpeidAR5Ooai4-fgHzQ?page={page}", cache=False), "html.parser")
        links = dict.fromkeys(a["href"] for a in soup.find_all("a", href=True) if "/Bulletin/Detail/" in a["href"])
        recent = 0
        for href in links:
            box = BeautifulSoup(web.get(CDC + href), "html.parser").select_one("div.news-v3-in")
            date = re.search(r"發佈日期：(\d{4}-\d\d-\d\d)", box.get_text()).group(1)
            recent += date >= SINCE
            if SINCE <= date <= UNTIL:
                title = box.select_one("h2.con-title").get_text(" ", strip=True)
                paras = extract.paragraphs(box, ["h2.con-title", "style", "script", "div.social-all", "div.text-right"])
                out.append(dict(url=CDC + href, title=title, published=date, agency="衛生福利部疾病管制署", body="\n".join(paras)))
        if not recent:
            break
    write("health.jsonl", out)


if __name__ == "__main__":
    {"speech": speech, "wiki": wiki, "travel": travel, "health": health}[sys.argv[1]]()
