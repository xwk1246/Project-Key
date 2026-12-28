#!/usr/bin/env python3
"""Turns THIRD_PARTY_NOTICES.md and LICENSE into core/data/licenses.json, which the settings windows
list under 關於 › 授權. The Markdown is read here only, so no window needs a Markdown or HTML view.

  python3 tools/licenses.py [--check]

  ## group               a group of the list
  ### item               a row of the list, and its page
  - **用途**：…          the row's second line; the other FACTS head the page
  paragraph, list        the page's notes
  | table |              a record per row, grouped by its 類別 column
  ```fence```, 授權條文  a license's text, kept line for line

Runs of text are {"text"}, with a "url" for a link or "bold".
"""

import argparse
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NOTICES = ROOT / "THIRD_PARTY_NOTICES.md"
OUTPUT = ROOT / "core/data/licenses.json"
SOURCE = "https://github.com/KoukeNeko/Project-Key/blob/main/"
FACTS = ("用途", "授權條款", "版本", "著作權", "來源", "檔案位置", "授權條文")
INSTALLED = ("隨程式安裝", "詞庫與模型")  # what these hold must carry its license's text
OPEN_LINES = 60  # a page's only license text shows at once up to this long
RUN = re.compile(r"\*\*(?P<bold>.+?)\*\*|\[(?P<label>[^\]]+)\]\((?P<url>[^)\s]+)\)|<(?P<auto>https?://[^>]+)>|`(?P<code>[^`]+)`|\*(?P<italic>[^*]+)\*")


def runs(text):
    out = []

    def add(piece, **style):
        if piece and out and not style and len(out[-1]) == 1:
            out[-1]["text"] += piece
        elif piece:
            out.append({"text": piece, **style})

    at = 0
    for m in RUN.finditer(text):
        add(text[at:m.start()])
        if m["label"]:
            add(m["label"].strip("`"), url=m["url"] if "://" in m["url"] else SOURCE + m["url"])
        elif m["auto"]:
            add(re.sub(r"^https?://(www\.)?|/$", "", m["auto"]), url=m["auto"])
        elif m["bold"]:
            add(m["bold"].replace("`", ""), bold=True)
        else:
            add(m["code"] or m["italic"])
        at = m.end()
    add(text[at:])
    return out


def plain(text):
    return "".join(run["text"] for run in runs(text))


def read_text(path):
    return (ROOT / path).read_text(encoding="utf-8").strip("\n")


def records(rows, fail):
    head, _, *body = [[cell.strip() for cell in row.strip().strip("|").split("|")] for row in rows]

    def column(word):
        return next((i for i, name in enumerate(head) if word in name), None)

    group, license_, source = column("類別"), column("授權"), column("上游來源")
    name = 0 if group is None else 1
    if license_ is None or source is None:
        fail("a table needs 上游來源 and 授權 columns")
    out = []
    for row in body:
        if len(row) != len(head):
            fail(f"a table row has {len(row)} cells, not {len(head)}: {row[0]}")
        # The license, then what else is said of it, the link last.
        lines = [license_, *(i for i in range(len(row)) if i not in (group, name, license_, source)), source]
        out.append({"group": plain(row[group]) if group is not None else "", "name": plain(row[name]),
                    "lines": [runs(row[i]) for i in lines if row[i]]})
    return out


def parse():
    texts, groups, trademarks = {}, [], ""
    lines = NOTICES.read_text(encoding="utf-8").splitlines()
    item = None
    i = 0

    def fail(why):
        raise SystemExit(f"{NOTICES.name}:{i}: {why}")

    def add_text(title, identifier, text):
        texts[identifier] = text
        item["texts"].append({"title": title, "id": identifier})

    while i < len(lines):
        line = lines[i]
        i += 1
        if line.startswith("## "):
            groups.append({"title": line[3:].strip(), "items": []})
            item = None
        elif line.startswith("### "):
            item = {"name": line[4:].strip(), "use": "", "license": "", "facts": [], "texts": [], "notes": [], "records": []}
            groups[-1]["items"].append(item)
        elif not groups or not line.strip():
            continue
        elif item is None:  # 商標聲明 and 維護規則, which have no items
            if groups[-1]["title"] == "商標聲明":
                trademarks += plain(line)
        elif line.startswith("```"):
            end = next((n for n in range(i, len(lines)) if lines[n].startswith("```")), None)
            if end is None:
                fail("this fence does not end")
            add_text(item["license"], item["name"], "\n".join(lines[i:end]).strip("\n"))
            i = end + 1
        elif line.startswith("|"):
            end = next((n for n in range(i, len(lines)) if not lines[n].startswith("|")), len(lines))
            item["records"] += records(lines[i - 1:end], fail)
            i = end
        elif (m := re.match(r"- \*\*(.+?)\*\*：(.+)", line)) and m[1] in FACTS:
            if m[1] == "授權條文":
                for title, path in re.findall(r"\[`([^`]+)`\]\(([^)]+)\)", m[2]):
                    add_text(title, path, read_text(path))
            elif m[1] == "用途":
                item["use"] = plain(m[2])
            else:
                if m[1] == "授權條款":
                    item["license"] = plain(m[2])
                elif m[1] == "版本" and (pin := re.search(r"\[`(\w+)`\]\((\w+)\)", m[2])) and not read_text(pin[2]).startswith(pin[1]):
                    fail(f"{pin[2]} has another version")
                item["facts"].append({"label": m[1], "value": runs(m[2])})
        elif m := re.match(r"(?:-|\d+\.)\s+(.+)", line):
            item["notes"].append({"bullet": True, "value": runs(m[1])})
        elif re.match(r"[#>*]|\s", line) and not line.startswith("**"):
            fail(f"no rule turns this into UI: {line[:60]}")
        else:
            item["notes"].append({"bullet": False, "value": runs(line)})

    groups = [group for group in groups if group["items"]]
    for group in groups:
        for item in group["items"]:
            missing = [name for name, value in (("用途", item["use"]), ("授權條款", item["license"]), ("授權條文", item["texts"]))
                       if not value and (name == "用途" or group["title"] in INSTALLED)]
            if missing:
                raise SystemExit(f"{NOTICES.name}: {item['name']} has no {'、'.join(missing)}")
    item = {"name": "Project Key", "use": "本程式", "license": "MITNC-1.0", "facts": [
        {"label": "授權條款", "value": runs("MIT + NO CLAUDE License（MITNC-1.0）")},
        {"label": "著作權", "value": runs(re.search(r"^Copyright .+", read_text("LICENSE"), re.M)[0])},
        {"label": "來源", "value": runs("<https://github.com/KoukeNeko/Project-Key>")},
    ], "texts": [], "notes": [], "records": []}
    add_text("MITNC-1.0", "LICENSE", read_text("LICENSE"))
    groups.insert(0, {"title": "", "items": [item]})

    messages = {line.split("|")[0] for line in (ROOT / "tools/ui/messages.txt").read_text(encoding="utf-8").splitlines()}
    for group in groups:
        labels = [group["title"], *(fact["label"] for item in group["items"] for fact in item["facts"])]
        if unknown := {label for label in labels if label} - messages:
            raise SystemExit(f"tools/ui/messages.txt has no {'、'.join(sorted(unknown))}")
        for item in group["items"]:
            for text in item["texts"]:
                text["open"] = len(item["texts"]) == 1 and texts[text["id"]].count("\n") < OPEN_LINES
    return {"groups": groups, "texts": texts, "trademarks": trademarks}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    made = json.dumps(parse(), ensure_ascii=False, indent=1) + "\n"
    if not parser.parse_args().check:
        OUTPUT.write_text(made, encoding="utf-8", newline="\n")
    elif not OUTPUT.exists() or OUTPUT.read_text(encoding="utf-8") != made:
        raise SystemExit(f"Run python3 tools/licenses.py to update {OUTPUT.relative_to(ROOT)}")
