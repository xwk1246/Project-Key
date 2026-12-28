"""Collect press releases of the given dates into <out>/news.jsonl (page cache in <out>/raw).

usage: scrape.py [--dry] [--fresh] [--dates=2026-12-07,2026-12-08] [--out=DIR] [site ...]
"""
import json, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.stdout.reconfigure(encoding="utf-8")
from bs4 import BeautifulSoup
import web, lists, extract

OPT = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
WANT = set(OPT.get("dates", "2026-12-07,2026-12-08").split(","))
OUT = OPT.get("out", web.FRESH)
web.RAW = os.path.join(OUT, "raw")
D = r"(?:20\d\d|1[01]\d)\s*[-/.年]\s*\d{1,2}\s*[-/.月]\s*\d{1,2}日?(?:\s+\d{1,2}:\d{2})?"
LABELS = [r"發[布佈]日期", r"發[布佈]時間", r"建檔日期", r"上版日期", r"建立日期", r"(?<![新版立檔布佈])日期"]
EXCLUDE = {  # sites whose open-data statement does not clearly license the release text
    "文化部": "statement only says openable data is published on data.gov.tw; it does not license the site's text",
    "數位發展部": "declaration page renders client-side; its text could not be read, so the licence is unverified",
}
EYAGG = ["https://www.ey.gov.tw/Page/B31C61707D4FEEEF?page=1&PS=200&", "https://www.ey.gov.tw/Page/5519E969E8931E4E"]
CONTACT = re.compile(r"^[（(]?.{0,12}?(聯絡人|連絡人|聯絡窗口|發言人|聯絡電話|連絡電話|電話|手機|傳真|專線|電子信箱|電子郵件|E-?mail|業務單位|承辦單位|承辦人|聯絡單位|聯繫單位|發布單位|撰稿人|擬稿單位)(\s*[:：]|\s+\S)", re.I)
CAPTION = re.compile(r"^(圖片說明|照片說明|圖說|附圖|(圖|照片)\s*[\d０-９一二三四五六七八九十]+\s*[、.:：）)]|【圖|\[圖)")
STOP = re.compile(r"^(相關附件|附件|相關附檔|相關圖片|相關連結|附件下載|檔案下載|新聞附件|延伸閱讀|其它資訊|【\s*附表\s*】|【\s*附件\s*】)\s*[:：]?\s*$")
META = re.compile(r"^(\d{4}/\d{2}/\d{2}|第\d+號新聞稿|新聞參考資料第\d+號|html|<網址[:：].*|更多.{0,10}新聞請至.*|(下次)?發布日期\s*[:：].*)$")
ATTACH = re.compile(r"[(（](PDF|EXCEL|ODF|ODT|ODS|WORD|DOCX?|XLSX?)[)）]\s*$|^說明會影音$|^(回上一頁|回頁首|友善列印|列印|分享)$", re.I)

SITES = {
    "pres": dict(agency="總統府", lists=["https://www.president.gov.tw/Page/35"], href=r"//www\.president\.gov\.tw/NEWS/\d+",
                 body=["div.article1"], date_sel="div.pageDate1 span.date",
                 licence="https://www.president.gov.tw/Page/20"),
    "ey": dict(agency="行政院", lists=["https://www.ey.gov.tw/Page/6485009ABEC1CB9C"], href=r"/Page/9277F759E41CCD91/",
               body=["div.words_content div.data_left"], title_sel="div.words span.h2",
               licence="https://www.ey.gov.tw/Page/2EADDBFEDDB6357E"),
    "mohw": dict(agency="衛生福利部", lists=["https://www.mohw.gov.tw/lp-16-1.html"], href=r"cp-16-\d+-1\.html",
                 body=["article.cpArticle"], licence="https://www.mohw.gov.tw/cp-81-155-1.html"),
    "motc": dict(agency="交通部", lists=["https://www.motc.gov.tw/ch/app/news_list/list?lang=ch&id=14"], href=r"news_list/view",
                 body=["div.d_sub div.editor"], title_sel="div.d_title",
                 licence="https://www.motc.gov.tw/ch/app/artwebsite/view?module=artwebsite&id=205&serno=null"),
    "moea": dict(agency="經濟部", lists=["https://www.moea.gov.tw/MNS/populace/news/NewsList.aspx?kind=1&menu_id=40",
                                       "https://www.moea.gov.tw/MNS/populace/news/NewsList.aspx?kind=1&menu_id=40&page=2",
                                       "https://www.moea.gov.tw/MNS/populace/news/NewsList.aspx?kind=1&menu_id=40&page=3"],
                 href=r"news_id=\d+", body=["div.div-left-info"], date_sel="div.div-begin-date", licence=None),
    "edu": dict(agency="教育部", lists=["https://www.edu.tw/News.aspx?n=9E7AC85F1954DDA8&sms=169B8E91BB75571F"],
                href=r"www\.edu\.tw/News_Content\.aspx\?n=9E7AC85F1954DDA8", body=["div.data_midlle_news_box02"], licence=None),
    "moi": dict(agency="內政部", lists=["https://www.moi.gov.tw/News.aspx?n=4&sms=9009"], href=r"News_Content\.aspx\?n=4&",
                body=["div.area-essay div.p", "div.essay div.p", "div.p"], licence="https://www.moi.gov.tw/cp.aspx?n=10954"),
    "moc": dict(agency="文化部", lists=["https://www.moc.gov.tw/News.aspx?n=105&sms=10550"], href=r"News_Content\.aspx\?n=105&",
                body=["div.area-essay div.p", "div.essay div.p", "div.p"], licence="https://www.moc.gov.tw/cp.aspx?n=1078"),
    "mofa": dict(agency="外交部", lists=["https://www.mofa.gov.tw/News.aspx?n=96&sms=74", "https://www.mofa.gov.tw/News.aspx?n=98&sms=76",
                                       "https://www.mofa.gov.tw/News.aspx?n=99&sms=77"], href=r"News_Content\.aspx\?n=(96|98|99)&",
                 body=["div.area-essay div.p", "div.essay div.p", "div.p"], licence="https://www.mofa.gov.tw/cp.aspx?n=292"),
    "dgbas": dict(agency="行政院主計總處", lists=["https://www.dgbas.gov.tw/News.aspx?n=3602&sms=10980"], href=r"News_Content\.aspx\?n=3602&",
                  body=["div.area-essay div.p", "div.essay div.p", "div.p"], licence="https://www.dgbas.gov.tw/cp.aspx?n=3605"),
    "moa": dict(agency="農業部", lists=["https://www.moa.gov.tw/theme_list.php?theme=news&sub_theme=agri"], href=r"theme_data\.php\?theme=news",
                body=["div.edit"], licence=None),
    "mol": dict(agency="勞動部", lists=["https://www.mol.gov.tw/1607/1632/1633/lpsimplelist"], href=r"/1633/\d+/post",
                body=["section.cp"], drop=["ul.publish_info_top", "ul.publish_info_down", "div.pic", "h2", "h3.title"], licence=None),
    "moda": dict(agency="數位發展部", lists=["https://moda.gov.tw/press/press-releases/372"], href=r"press-releases/\d{4,}",
                 body=["div.cpArticle"], title_sel="h2.title3", licence="https://moda.gov.tw/announcement/publicdeclare/951"),
    "fsc": dict(agency="金融監督管理委員會", lists=["https://www.fsc.gov.tw/ch/home.jsp?id=96&parentpath=0,2"], href=r"news_view\.jsp",
                body=["div.page-edit"], date_sel="div.maincontent div.date", licence=None),
    "moenv": dict(agency="環境部", lists=["https://www.moenv.gov.tw/press/press-releases/2626.html"] + EYAGG, href=r"enews\.moenv\.gov\.tw/.*/News/\d+",
                  body=["div.article-content"], date_sel="time.article-gallery__date", licence=None),
    "ndc": dict(agency="國家發展委員會", lists=["https://www.ndc.gov.tw/News9.aspx?n=114AAE178CD95D4C&sms=DF717169EA26F1A3"], href=r"nc_27_\d+",
                body=["div.data_midlle_news_box02"], licence=None),
    "mof": dict(agency="財政部", lists=["https://www.mof.gov.tw/multiplehtml/384fb3077bb349ea973e7fc6f13b6974"], href=r"singlehtml/.*cntId=",
                body=["div.article-page article"], title_sel="span.span-page-title", licence=None),
    "oac": dict(agency="海洋委員會", lists=["https://www.oac.gov.tw/ch/home.jsp?id=661&parentpath=0,660"], href=r"news_view\.jsp",
                body=["div.about div.edit"], date_sel="div.datebox span.date", title_sel="div.news div.subject",
                licence="https://www.oac.gov.tw/ch/home.jsp?id=145&parentpath=0,13"),
    "hakka": dict(agency="客家委員會", lists=["https://www.hakka.gov.tw/chhakka/app/data/list?id=25"] + EYAGG, href=r"hakka\.gov\.tw/.*view\?module=hotnews",
                  body=["div.d_sub div.editor"], title_sel="div.d_title",
                  licence="https://www.hakka.gov.tw/chhakka/app/artwebsite?module=artwebsite&id=246&serno=null"),
    "ocac": dict(agency="僑務委員會", lists=EYAGG, href=r"ocac\.gov\.tw/OCAC/Pages/Detail\.aspx", body=["div#h_content"],
                 title_sel="h2.h_title", licence="https://www.ocac.gov.tw/OCAC/Pages/List.aspx?nodeid=439"),
    "cbc": dict(agency="中央銀行", lists=["https://www.cbc.gov.tw/tw/lp-302-1.html"], href=r"cbc\.gov\.tw/tw/cp-302-", body=["section.cp"],
                drop=["ul.info", "div.file_download", "section.poInfo"], licence="https://www.cbc.gov.tw/tw/cp-307-36676-DE020-1.html"),
    "judicial": dict(agency="司法院", lists=["https://www.judicial.gov.tw/tw/lp-1790-1-1-60.html"], href=r"judicial\.gov\.tw/tw/cp-(1790|1887|1888|1693)-",
                     body=["section.cp"], drop=["ul.info", "div.file_download", "h2", "section.poInfo"], licence=None),
    "forest": dict(agency="農業部林業及自然保育署", lists=["https://www.forest.gov.tw/news"], href=r"forest\.gov\.tw/news/\d+",
                   body=["article.page-article"], date_sel="div.page-meta span.date", title_sel="div.page-title h1",
                   licence="https://www.forest.gov.tw/opendata"),
    "moex": dict(agency="考選部", lists=["https://www.exam.gov.tw/News.aspx?n=3438&sms=8956"], href=r"moex\.gov\.tw/.*news_id=",
                 body=["div.news-content"], date_sel="div.news-begdate", title_sel="div.news-title", licence=None),
}


def key_(s):
    return re.sub(r"[\W_]+", "", s or "")


def norm(s):
    m = lists.DATE.search(s)
    return lists.norm(m) if m else None


def page_date(soup, cfg):
    if cfg.get("date_sel"):
        el = soup.select_one(cfg["date_sel"])
        if el:
            m = re.search(D, el.get_text(" ", strip=True))
            if m:
                return m.group(0)
    text = soup.get_text(" ")
    for lab in LABELS:
        m = re.search(lab + r"\s*[:：]\s*(" + D + ")", text)
        if m:
            return m.group(1)
    return None


def clean(paras):
    kept, dropped = [], []
    for i, p in enumerate(paras):
        if STOP.match(p):
            dropped.append("STOP " + p)
            break
        # a contact line followed only by short lines is the contact box: drop the rest
        if CONTACT.match(p) and all(len(q) < 100 for q in paras[i:]):
            dropped.extend("TAIL " + q for q in paras[i:])
            break
        if CONTACT.match(p) or CAPTION.match(p) or ATTACH.search(p) or META.match(p):
            dropped.append(p)
            continue
        kept.append(p)
    return kept, dropped


def article(url, cfg):
    soup = BeautifulSoup(web.get(url), "html.parser")
    body = None
    for sel in cfg["body"]:
        body = soup.select_one(sel)
        if body:
            break
    if body is None:
        return None, "no body"
    title = None
    if cfg.get("title_sel"):
        t = soup.select_one(cfg["title_sel"])
        title = t.get_text(" ", strip=True) if t else None
    date = page_date(soup, cfg)
    paras, dropped = clean(extract.paragraphs(body, cfg.get("drop", ())))
    return dict(title=title, published=date, paras=paras, dropped=dropped), None


def sentences(paras):
    return sum(1 for s in re.split(r"[。！？]", "\n".join(paras)) if re.search(r"[一-鿿]", s))


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    dry = "--dry" in sys.argv
    out, seen = [], set()
    failures = 0
    for key in args or SITES:
        cfg = SITES[key]
        cand = {}
        for lu in cfg["lists"]:
            try:
                html = web.get(lu, cache="--fresh" not in sys.argv)  # --fresh: re-read lists to catch late releases
                for u, t, d in lists.rows(lu, html=html, href_re=cfg["href"]):
                    u = re.sub(r"(?<!:)//+", "/", u).replace("http://www.ocac", "https://www.ocac")
                    if d in WANT and u not in cand and not re.search(r"停機|系統維護|徵才|招標", t):
                        cand[u] = re.sub(r"\s*[(（-]?另開新?視窗[)）]?$", "", t).removeprefix("移至")
            except Exception as e:
                failures += 1
                print(f"[{key}] list error {lu}: {e}")
        n_ok = 0
        for u, lt in cand.items():
            try:
                a, err = article(u, cfg)
            except Exception as e:
                a, err = None, f"{type(e).__name__}: {e}"
            if err:
                failures += 1
                print(f"[{key}] SKIP {u}: {err}")
                continue
            nd = norm(a["published"] or "")
            if nd not in WANT:
                print(f"[{key}] SKIP date {a['published']!r} {u}")
                continue
            rec = dict(agency=cfg["agency"], url=u, title=a["title"] or lt, published=a["published"],
                       licence_url=cfg["licence"], body="\n".join(a["paras"]))
            if not a["paras"]:
                print(f"[{key}] SKIP empty body {u}")
                continue
            ks = {"t" + key_(rec["title"]), "b" + key_(rec["body"])[:80]}
            if ks & seen:
                print(f"[{key}] SKIP duplicate {rec['title'][:40]} {u}")
                continue
            seen |= ks
            out.append(rec)
            n_ok += 1
            if dry:
                print(f"[{key}] {a['published']} | {rec['title'][:50]} | paras={len(a['paras'])} sents={sentences(a['paras'])}")
                print("     first:", a["paras"][0][:70])
                print("     last :", a["paras"][-1][:70])
                for d in a["dropped"]:
                    print("     DROP :", d[:70])
        print(f"[{key}] kept {n_ok}/{len(cand)}")
    if not dry:
        if failures or not out:
            raise SystemExit(f"News collection incomplete ({failures} errors, {len(out)} records). No files replaced.")
        with open(os.path.join(HERE, "licence.json"), encoding="utf-8") as f:
            lic = json.load(f)
        keep, excl = [], []
        for r in out:
            r["licence_url"] = lic[r["agency"]][0]
            if r["agency"] in EXCLUDE:
                excl.append(dict(r, excluded_reason=EXCLUDE[r["agency"]]))
            else:
                keep.append(r)
        for name, rows in (("news.jsonl", keep), ("news-excluded.jsonl", excl)):
            path = os.path.join(OUT, name)
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                for r in rows:
                    f.write(json.dumps(r, ensure_ascii=False) + "\n")
            print("wrote", len(rows), path)
    return out


if __name__ == "__main__":
    main()
