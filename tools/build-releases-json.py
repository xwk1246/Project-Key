#!/usr/bin/env python3
"""Build Traditional Chinese changelog.json (bundled) and releases.json (GitHub Pages manifest)
from distribution/release-notes/v*.md.

Usage:
  # Generate bundled core/data/changelog.json from distribution/release-notes/
  python3 tools/build-releases-json.py --output core/data/changelog.json

  # Generate GitHub Pages releases.json with latest release assets & SHA-256 digests
  python3 tools/build-releases-json.py --tag v0.18.0 --checksums SHA256SUMS --assets-dir . --output site/releases.json
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

REPO = "KoukeNeko/Project-Key"
REPO_URL = f"https://github.com/{REPO}"


def version_key(ver: str) -> tuple[int, ...]:
    nums = [int(x) for x in re.findall(r"\d+", ver.split("-")[0])]
    return tuple(nums)


def is_prerelease(ver: str) -> bool:
    return "-" in ver


def git_tag_dates(repo_root: Path) -> dict[str, str]:
    dates: dict[str, str] = {}
    try:
        out = subprocess.check_output(
            ["git", "for-each-ref", "--format=%(refname:short)\t%(creatordate:short)", "refs/tags/v*"],
            cwd=repo_root,
            encoding="utf-8",
            stderr=subprocess.DEVNULL,
        )
        for line in out.splitlines():
            if "\t" in line:
                tag, date = line.split("\t", 1)
                dates[tag] = date.strip()
    except (OSError, UnicodeDecodeError, subprocess.CalledProcessError) as error:
        print(f"Cannot read Git tag dates: {error}", file=sys.stderr)
    return dates


def clean_inline(text: str) -> str:
    # Remove trailing commit/PR badge clusters like [`abc1234`](...) · [`def5678`](...)
    text = re.sub(r"\[`[0-9a-f]{7,40}`\]\([^)]+\)", "", text)
    # Convert markdown links [label](url) -> label
    text = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", text)
    # Remove bold/italic/code markers
    text = re.sub(r"\*\*([^*]+)\*\*", r"\1", text)
    text = re.sub(r"`([^`]+)`", r"\1", text)
    # Collapse leftover separators and whitespace
    text = re.sub(r"(\s*·\s*)+$", "", text)
    text = re.sub(r"^(\s*·\s*)+", "", text)
    text = re.sub(r"\s{2,}", " ", text)
    return text.strip()


def strip_leading_emoji(title: str) -> str:
    # Keep title clean and native-looking in desktop settings UI
    cleaned = re.sub(r"^[\W_]+", "", title, flags=re.UNICODE)
    return cleaned.strip() or title.strip()


def extract_zh_hant_block(md: str) -> str:
    lines = md.splitlines()
    start = None
    for i, line in enumerate(lines):
        if re.match(r"^##\s+繁體中文\s*$", line.strip()):
            start = i + 1
            break
    if start is None:
        return ""
    out: list[str] = []
    for line in lines[start:]:
        s = line.strip()
        if s == "---":
            break
        if re.match(r"^##\s+(English|❤️|貢獻者|Files)", s):
            break
        out.append(line)
    return "\n".join(out).strip()


def parse_release_note(path: Path, date: str) -> dict | None:
    tag = path.stem  # e.g. v0.18.0
    version = tag[1:] if tag.startswith("v") else tag
    block = extract_zh_hant_block(path.read_text(encoding="utf-8"))
    if not block:
        return None

    intro_lines: list[str] = []
    sections: list[dict] = []
    cur_section: dict | None = None
    sub_heading = ""
    in_table = False

    def ensure_section(title: str) -> dict:
        nonlocal cur_section
        title = strip_leading_emoji(clean_inline(title))
        if cur_section and cur_section["title"] == title:
            return cur_section
        cur_section = {"title": title, "items": []}
        sections.append(cur_section)
        return cur_section

    for raw in block.splitlines():
        s = raw.strip()
        if not s:
            in_table = False
            continue
        if s.startswith("|") or re.match(r"^\|?[-:|\s]+\|?$", s):
            in_table = True
            continue
        if in_table:
            in_table = False
        if s.startswith(">"):
            continue
        if s.startswith("**完整變更紀錄**") or s.startswith("完整變更紀錄"):
            continue

        # Top section heading: ## or ###
        m_sec = re.match(r"^#{2,3}\s+(.+)$", s)
        if m_sec:
            ensure_section(m_sec.group(1))
            sub_heading = ""
            continue

        # Sub-heading: #### or #####
        m_sub = re.match(r"^#{4,5}\s+(.+)$", s)
        if m_sub:
            sub_heading = strip_leading_emoji(clean_inline(m_sub.group(1)))
            continue

        # Bullet item
        m_bullet = re.match(r"^[-*]\s+(.+)$", s)
        if m_bullet:
            text = clean_inline(m_bullet.group(1))
            if not text:
                continue
            sec = cur_section or ensure_section("更新內容")
            if sub_heading and not text.startswith(sub_heading):
                text = f"{sub_heading}：{text}"
            sec["items"].append(text)
            continue

        # Plain paragraph
        text = clean_inline(s)
        if not text:
            continue
        if cur_section is None:
            intro_lines.append(text)
        else:
            if sub_heading:
                text = f"{sub_heading} — {text}"
                sub_heading = ""
            cur_section["items"].append(text)

    # Drop empty sections (e.g., table-only benchmark sections)
    sections = [s for s in sections if s["items"]]
    if not sections and intro_lines:
        sections = [{"title": "更新內容", "items": intro_lines}]
    if not sections:
        return None

    # Concise one-line summary for collapsed row subtitle
    if intro_lines:
        summary = intro_lines[0]
    else:
        first_item = sections[0]["items"][0]
        summary = first_item.split("。")[0]
    if len(summary) > 72:
        summary = summary[:71].rstrip("，、：； ") + "…"

    return {
        "version": version,
        "tag": tag,
        "date": date,
        "summary": summary,
        "url": f"{REPO_URL}/releases/tag/{tag}",
        "sections": sections,
    }


def load_assets(tag: str, checksums_path: Path | None, assets_dir: Path | None, install_sh: Path | None) -> list[dict]:
    assets: list[dict] = []
    if checksums_path and checksums_path.is_file():
        for line in checksums_path.read_text(encoding="utf-8").splitlines():
            parts = line.strip().split(None, 1)
            if len(parts) != 2:
                continue
            digest, filename = parts[0].strip(), parts[1].strip().lstrip("*")
            size = 0
            if assets_dir:
                candidate = assets_dir / filename
                if candidate.is_file():
                    size = candidate.stat().st_size
            assets.append({
                "name": filename,
                "size": size,
                "digest": f"sha256:{digest}",
                "browser_download_url": f"{REPO_URL}/releases/download/{tag}/{filename}",
            })
    if install_sh and install_sh.is_file():
        data = install_sh.read_bytes()
        assets.append({
            "name": install_sh.name,
            "size": len(data),
            "digest": f"sha256:{hashlib.sha256(data).hexdigest()}",
            "browser_download_url": f"{REPO_URL}/releases/download/{tag}/{install_sh.name}",
        })
    return assets


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--notes-dir", default="distribution/release-notes")
    parser.add_argument("--output", required=True)
    parser.add_argument("--tag", default="", help="Release tag for latest manifest (e.g. v0.18.0)")
    parser.add_argument("--checksums", default="", help="Path to SHA256SUMS for latest release assets")
    parser.add_argument("--assets-dir", default="", help="Directory containing release files for byte sizes")
    parser.add_argument("--install-sh", default="", help="Path to platforms/linux/install.sh to include with SHA-256")
    parser.add_argument("--max-releases", type=int, default=20)
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    notes_dir = (repo_root / args.notes_dir) if not os.path.isabs(args.notes_dir) else Path(args.notes_dir)
    dates = git_tag_dates(repo_root)

    entries: list[dict] = []
    for path in sorted(notes_dir.glob("v*.md")):
        tag = path.stem
        ver = tag[1:] if tag.startswith("v") else tag
        if is_prerelease(ver):
            continue
        parsed = parse_release_note(path, dates.get(tag, ""))
        if parsed:
            entries.append(parsed)

    entries.sort(key=lambda r: version_key(r["version"]), reverse=True)
    if args.max_releases > 0:
        entries = entries[: args.max_releases]

    latest_entry = entries[0] if entries else None
    tag = args.tag or (latest_entry["tag"] if latest_entry else "")
    latest_ver = tag[1:] if tag.startswith("v") else tag

    manifest = {
        "latest": latest_ver,
        "tag_name": tag,
        "html_url": f"{REPO_URL}/releases/tag/{tag}" if tag else f"{REPO_URL}/releases/latest",
        "published_at": dates.get(tag, latest_entry["date"] if latest_entry else ""),
        "assets": load_assets(
            tag,
            Path(args.checksums) if args.checksums else None,
            Path(args.assets_dir) if args.assets_dir else None,
            Path(args.install_sh) if args.install_sh else None,
        ),
        "releases": entries,
    }

    out_path = (repo_root / args.output) if not os.path.isabs(args.output) else Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out_path} ({len(entries)} releases, latest={latest_ver}, assets={len(manifest['assets'])})")


if __name__ == "__main__":
    main()
