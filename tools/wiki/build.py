#!/usr/bin/env python3
"""Build the wiki site from docs/wiki into the wiki/ folder of a gh-pages checkout.

docs/wiki/wiki.json gives the page tree and the commit the pages describe. A page cites source as
[path:10-20]() or [path](): the link goes to that commit on GitHub, and the build fails when the
file or the lines do not exist there, or when a link to another page or heading is broken.
licenses.md is only the opening of its page: THIRD_PARTY_NOTICES.md, which the settings windows show too,
follows it as it is in this checkout, not at that commit.
The palette and theme switch are gh-pages' own theme.css and theme.js, one level up.

Usage:
  pip install markdown-it-py==4.4.0
  python3 tools/wiki/build.py ../site/wiki
"""

import functools
import html
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

from markdown_it import MarkdownIt

ROOT = Path(__file__).resolve().parents[2]
PAGES = ROOT / "docs/wiki"
ASSETS = Path(__file__).resolve().parent / "assets"
REPO = "https://github.com/KoukeNeko/Project-Key"
SITE = "https://koukeneko.github.io/Project-Key/wiki/"
CITE = re.compile(r"(?P<path>[^:]+?)(?::(?P<start>\d+)(?:-(?P<end>\d+))?)?")

errors: list[str] = []


def notices() -> str:
    """The groups of THIRD_PARTY_NOTICES.md, without its opening and the rules for maintainers."""
    text = (ROOT / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    text = text[text.index("\n## "):].partition("\n## 維護規則")[0]
    return re.sub(r"\]\((?!https?://)", f"]({REPO}/blob/main/", text)


def git(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, check=False)


@functools.cache
def line_count(commit: str, path: str) -> int | None:
    """Lines of a file at the commit, 0 for a folder, None when there is no such path."""
    kind = git("cat-file", "-t", f"{commit}:{path}").stdout.strip()
    if kind == b"tree":
        return 0
    if kind != b"blob":
        return None
    return len(git("show", f"{commit}:{path}").stdout.splitlines())


def source_url(commit: str, cite: str, page: str) -> str:
    m = CITE.fullmatch(cite)
    lines = line_count(commit, m["path"]) if m else None
    if lines is None:
        errors.append(f"{page}: no such file: {cite}")
        return REPO
    url = f"{REPO}/{'blob' if lines else 'tree'}/{commit}/{m['path']}"
    if not m["start"]:
        return url
    start, end = int(m["start"]), int(m["end"] or m["start"])
    if not 1 <= start <= end <= lines:
        errors.append(f"{page}: lines out of range: {cite} ({lines} lines)")
    return f"{url}#L{start}" + (f"-L{end}" if end != start else "")


def cite_html(cite: str) -> str:
    """Long paths wrap after a slash; the line numbers stay in one piece."""
    path, colon, lines = html.escape(cite).partition(":")
    return path.replace("/", "/<wbr>") + (f"<wbr><span>:{lines}</span>" if colon else "")


def anchor(title: str, seen: set[str]) -> str:
    base = slug = re.sub(r"[^\w-]+", "-", title.lower()).strip("-")
    n = 1
    while slug in seen:
        n += 1
        slug = f"{base}-{n}"
    seen.add(slug)
    return slug


def plain(inline) -> str:
    return "".join(t.content if t.type in ("text", "code_inline") else " " if t.type == "softbreak" else "" for t in inline.children)


class Page:
    def __init__(self, slug: str, commit: str):
        self.slug = slug
        self.href = "./" if slug == "overview" else f"{slug}.html"
        self.title, self.description = "", ""
        self.headings: list[tuple[str, str, str]] = []  # tag, id, text
        self.cited: dict[str, str] = {}  # path -> url
        self.sections: list[list[str]] = []  # id, heading, text
        self.links: list[str] = []
        self.files = [f"docs/wiki/{slug}.md"]  # what the page is made from
        source = (PAGES / f"{slug}.md").read_text(encoding="utf-8")
        if slug == "licenses":
            source += notices()
            self.files.append("THIRD_PARTY_NOTICES.md")
            self.cited["THIRD_PARTY_NOTICES.md"] = f"{REPO}/blob/main/THIRD_PARTY_NOTICES.md"
        md = MarkdownIt("commonmark", {"html": False}).enable("table")
        tokens = md.parse(source)
        seen: set[str] = set()
        for i, token in enumerate(tokens):
            if token.type == "heading_open":
                text = plain(tokens[i + 1])
                if token.tag == "h1":
                    self.title = text
                    self.sections.append(["", text, ""])
                else:
                    ident = anchor(text, seen)
                    token.attrSet("id", ident)
                    self.headings.append((token.tag, ident, text))
                    self.sections.append([ident, text, ""])
            elif token.type == "inline":
                if tokens[i - 1].type != "heading_open":
                    text = plain(token)
                    if not token.content.startswith("來源："):
                        self.sections[-1][2] += text + " "
                        self.description = self.description or text
                    elif tokens[i - 1].type == "paragraph_open":
                        tokens[i - 1].attrSet("class", "src")
                self.resolve_links(token, commit)
        if not self.title:
            sys.exit(f"{slug}.md has no # title")

        def fence(tokens, i, options, env):
            code = html.escape(tokens[i].content)
            if tokens[i].info.strip() == "mermaid":
                return f'<figure class="dia"><button type="button" class="zoom" hidden>放大</button><pre class="mermaid">{code}</pre></figure>\n'
            return f"<pre><code>{code}</code></pre>\n"

        md.renderer.rules["fence"] = fence
        md.renderer.rules["table_open"] = lambda *a: '<div class="table"><table>\n'
        md.renderer.rules["table_close"] = lambda *a: "</table></div>\n"
        self.body = md.renderer.render(tokens, md.options, {})

    def resolve_links(self, inline, commit: str) -> None:
        for j, child in enumerate(inline.children):
            if child.type != "link_open":
                continue
            href = unquote(child.attrGet("href"))  # markdown-it percent-encodes Chinese headings
            if not href:
                label = inline.children[j + 1]
                cite = label.content
                label.type, label.content = "html_inline", cite_html(cite)
                url = source_url(commit, cite, self.slug)
                child.attrSet("href", url)
                child.attrSet("class", "cite")
                self.cited.setdefault(cite.split(":")[0], url.split("#")[0])
            elif m := re.fullmatch(r"([\w-]*)(?:\.md)?(?:#(.*))?", href):
                target = m[1] or self.slug
                self.links.append(target + (f"#{m[2]}" if m[2] else ""))
                page = "./" if target == "overview" else f"{target}.html"
                child.attrSet("href", (page if m[1] else "") + (f"#{m[2]}" if m[2] else ""))


def tree_html(tree: list[tuple[Page, list[Page]]], current: Page) -> str:
    def item(p: Page) -> str:
        here = ' aria-current="page"' if p is current else ""
        return f'<a href="{p.href}"{here}>{html.escape(p.title)}</a>'

    rows = []
    for parent, children in tree:
        sub = "".join(f"<li>{item(c)}</li>" for c in children)
        rows.append(f"<li>{item(parent)}{f'<ul>{sub}</ul>' if sub else ''}</li>")
    return f"<ul>{''.join(rows)}</ul>"


def main() -> None:
    out = Path(sys.argv[1])
    config = json.loads((PAGES / "wiki.json").read_text(encoding="utf-8"))
    commit = config["commit"]
    dated = git("show", "-s", "--format=%cs", commit)
    if dated.returncode:
        sys.exit(f"commit {commit} is not in this clone")
    tree = [
        (Page(slug, commit), [Page(child, commit) for child in children])
        for slug, children in config["pages"]
    ]
    pages = [p for parent, children in tree for p in (parent, *children)]

    unlisted = {f.stem for f in PAGES.glob("*.md")} - {p.slug for p in pages}
    errors.extend(f"{slug}.md is not in wiki.json" for slug in sorted(unlisted))
    targets = {p.slug for p in pages} | {f"{p.slug}#{ident}" for p in pages for _, ident, _ in p.headings}
    errors.extend(f"{p.slug}: broken link: {link}" for p in pages for link in p.links if link not in targets)
    if errors:
        sys.exit("\n".join(errors))

    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(ASSETS, out, ignore=shutil.ignore_patterns("page.html"))
    template = (ASSETS / "page.html").read_text(encoding="utf-8")
    for i, page in enumerate(pages):
        toc = "".join(f'<li class="{tag}"><a href="#{ident}">{html.escape(text)}</a></li>' for tag, ident, text in page.headings if tag in ("h2", "h3"))
        near = [(pages[i - 1], "prev", "上一頁") if i else None, (pages[i + 1], "next", "下一頁") if i + 1 < len(pages) else None]
        values = {
            "title": html.escape(page.title),
            "description": html.escape(page.description),
            "url": SITE + page.href.removeprefix("./"),
            "tree": tree_html(tree, page),
            "body": page.body.replace("</h1>", f'</h1>\n<details class="files here"><summary>本頁目錄</summary><ul>{toc}</ul></details>', 1),
            "files": "".join(f'<li><a class="cite" href="{url}">{cite_html(path)}</a></li>' for path, url in sorted(page.cited.items())),
            "count": str(len(page.cited)),
            "toc": toc,
            "near": "".join(f'<a class="{rel}" rel="{rel}" href="{p.href}"><small>{label}</small>{html.escape(p.title)}</a>' for p, rel, label in filter(None, near)),
            "commit": commit,
            "short": commit[:7],
            "date": dated.stdout.decode().strip(),
        }
        name = "index.html" if page.slug == "overview" else page.href
        (out / name).write_text(re.sub(r"\{\{(\w+)\}\}", lambda m, values=values: values[m[1]], template), encoding="utf-8")

    index = [[p.href + (f"#{ident}" if ident else ""), p.title, heading, text.strip()] for p in pages for ident, heading, text in p.sections]
    (out / "search.json").write_text(json.dumps(index, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    urls = ""
    for page in pages:
        changed = git("log", "-1", "--format=%cs", "--", *page.files).stdout.decode().strip()
        lastmod = f"<lastmod>{changed}</lastmod>" if changed else ""  # a page not committed yet has no date
        urls += f"  <url><loc>{SITE}{page.href.removeprefix('./')}</loc>{lastmod}</url>\n"
    (out / "sitemap.xml").write_text(f'<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n{urls}</urlset>\n', encoding="utf-8")
    print(f"{len(pages)} pages, {len(index)} sections -> {out}")


if __name__ == "__main__":
    main()
