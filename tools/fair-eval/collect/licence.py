"""Find each site's open-data declaration and print the sentences that name the licence."""
import json, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.stdout.reconfigure(encoding="utf-8")
from urllib.parse import urljoin
from bs4 import BeautifulSoup
import web

START = {  # site -> (page to search for the declaration link, or the declaration itself)
    "總統府": "https://www.president.gov.tw/Page/18", "行政院": "https://www.ey.gov.tw/Page/2EADDBFEDDB6357E",
    "衛生福利部": "https://www.mohw.gov.tw/cp-81-155-1.html",
    "交通部": "https://www.motc.gov.tw/ch/app/artwebsite/view?module=artwebsite&id=205&serno=null",
    "經濟部": "https://www.moea.gov.tw/MNS/populace/home/Home.aspx", "教育部": "https://www.edu.tw/",
    "內政部": "https://www.moi.gov.tw/cp.aspx?n=10954", "文化部": "https://www.moc.gov.tw/cp.aspx?n=1078",
    "外交部": "https://www.mofa.gov.tw/cp.aspx?n=292", "行政院主計總處": "https://www.dgbas.gov.tw/cp.aspx?n=3605",
    "農業部": "https://www.moa.gov.tw/", "勞動部": "https://www.mol.gov.tw/",
    "數位發展部": "https://moda.gov.tw/announcement/publicdeclare/951",
    "金融監督管理委員會": "https://www.fsc.gov.tw/ch/main.jsp?websitelink=artsublink.jsp&dataserno=201604250004&mtitle=%E6%9C%AC%E6%9C%83%E7%B6%B2%E7%AB%99%E8%B3%87%E6%96%99%E9%96%8B%E6%94%BE%E5%AE%A3%E5%91%8A",
    "環境部": "https://www.moenv.gov.tw/announcement/publicdeclare/913.html",
    "國家發展委員會": "https://www.ndc.gov.tw/", "財政部": "https://www.mof.gov.tw/",
    "海洋委員會": "https://www.oac.gov.tw/ch/home.jsp?id=145&parentpath=0,13",
    "客家委員會": "https://www.hakka.gov.tw/chhakka/app/artwebsite?module=artwebsite&id=246&serno=null",
    "僑務委員會": "https://www.ocac.gov.tw/OCAC/Pages/List.aspx?nodeid=439",
    "中央銀行": "https://www.cbc.gov.tw/tw/cp-307-36676-DE020-1.html", "司法院": "https://www.judicial.gov.tw/",
    "農業部林業及自然保育署": "https://www.forest.gov.tw/opendata", "考選部": "https://wwwc.moex.gov.tw/main/home/wfrmHome.aspx",
}
KEY = re.compile(r"政府資料開放授權條款|CC授權條款|Open Government Data License|網站資料，\S{0,20}網站上?刊載")


def sentences(soup):
    for s in soup(["script", "style", "noscript"]):
        s.decompose()
    text = re.sub(r"\s+", " ", soup.get_text(""))
    hits = []
    for m in KEY.finditer(text):
        a = max(text.rfind(c, 0, m.start()) for c in "。；") + 1
        b = text.find("為利", max(a, m.start() - 250), m.start())
        a = b if b >= 0 else max(a, m.start() - 120)
        e = min([i for i in (text.find(c, m.end()) for c in "。；") if i >= 0] or [m.end() + 200]) + 1
        hits.append(text[a:e].strip())
    if not hits:  # show where the page talks about licensing at all
        hits = ["CTX: " + text[max(0, m.start() - 120):m.start() + 120] for m in re.finditer(r"授權", text)][:2]
    return hits


res = {}
for name, url in START.items():
    try:
        soup = BeautifulSoup(web.get(url), "html.parser")
        hits = sentences(soup)
        if not hits or hits[0].startswith("CTX"):  # follow the declaration link from this page
            a = next((a for a in soup.find_all("a", href=True) if re.search(r"開放宣告|資料開放宣告", a.get_text(" ") + a.get("title", ""))
                      and not a["href"].startswith("#")), None)
            if a:
                url = urljoin(url, a["href"])
                soup = BeautifulSoup(web.get(url), "html.parser")
                hits = sentences(soup)
        res[name] = (url, hits[:3])
        print(f"== {name}\n   {url}")
        for h in hits[:3]:
            print("   >", h[:300])
        if not hits:
            print("   (no licence sentence found)")
    except Exception as e:
        print(f"== {name} ERR {e}")
if res.keys() != START.keys():
    raise SystemExit("Incomplete licence check. Keeping previous licence.json.")
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "licence.json"), "w", encoding="utf-8") as f:
    json.dump(res, f, ensure_ascii=False, indent=1)
