#!/usr/bin/env python3
"""Point the gh-pages download links (<a data-asset="regex">) and version labels (data-version) at a release.

The page's script does the same from the GitHub API at load time; this keeps what is written in
the HTML current for when the API can't be reached, and fails when a link matches no file, so a
renamed release file can't leave the site pointing at an old one.

Usage:
  gh release view v1.2.3 --json tagName,assets > assets.json
  python3 tools/update-site-downloads.py site/index.html assets.json
"""

import json
import re
import sys

LINK = re.compile(
    r'(<a data-asset="(?P<pattern>[^"]+)"(?P<named> data-name)? href=")[^"]*(">)(?P<text>[^<]*)(</a>)'
    r'(?:(（<span class="sz">)[^<]*(</span>）))?'
)
VERSION = re.compile(r"(<small data-version>)[^<]*(</small>)")


def update(html: str, tag: str, assets: list[dict]) -> str:
    missing = []

    def replace(m: re.Match) -> str:
        asset = next((a for a in assets if re.search(m["pattern"], a["name"])), None)
        if asset is None:
            missing.append(m["pattern"])
            return m[0]
        text = asset["name"] if m["named"] else m["text"]
        out = f'{m[1]}{asset["url"]}{m[4]}{text}{m[6]}'
        if m[7]:
            out += f'{m[7]}{round(asset["size"] / 1e6)} MB{m[8]}'
        return out

    html, count = LINK.subn(replace, html)
    if count == 0:
        sys.exit("no download links (data-asset) found")
    if count != html.count("data-asset="):
        sys.exit("a data-asset link is not in the form this script rewrites")
    if missing:
        sys.exit("no release file matches: " + ", ".join(missing))
    html, count = VERSION.subn(lambda m: m[1] + tag + m[2], html)
    if count == 0:
        sys.exit("no version label (data-version) found")
    return html


def main() -> None:
    path, assets_path = sys.argv[1:]
    with open(assets_path, encoding="utf-8") as f:
        release = json.load(f)
    with open(path, encoding="utf-8") as f:
        html = update(f.read(), release["tagName"], release["assets"])
    with open(path, "w", encoding="utf-8") as f:
        f.write(html)


if __name__ == "__main__":
    main()
