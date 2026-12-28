#!/usr/bin/env python3
"""Fetch repository contributors and their avatars from GitHub into core/data/contributors/.

Uses only Python standard library so it runs on macOS, Windows, and Linux CI runners
without installing extra packages. Uses GITHUB_TOKEN / GH_TOKEN when present to avoid
unauthenticated rate limits. Fail the build if the contributor list or avatars cannot be downloaded.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import tempfile
import urllib.request
from https_download import download
from pathlib import Path

REPO = os.environ.get("GITHUB_REPOSITORY", "KoukeNeko/Project-Key")
OUT_DIR = Path(__file__).resolve().parent.parent / "core" / "data" / "contributors"


def api_headers() -> dict[str, str]:
    headers = {
        "User-Agent": "ProjectKey",
        "Accept": "application/vnd.github+json",
    }
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    return headers


def fetch_bytes(url: str, headers: dict[str, str] | None = None) -> bytes:
    req = urllib.request.Request(url, headers=headers or {"User-Agent": "ProjectKey"})
    with download(req, timeout=20) as resp:
        return resp.read()


def fetch_json(url: str):
    return json.loads(fetch_bytes(url, api_headers()).decode("utf-8"))


def image_extension(data: bytes) -> str:
    if data.startswith(b"\x89PNG\r\n\x1a\n"):
        return ".png"
    if data.startswith(b"\xff\xd8\xff"):
        return ".jpg"
    raise ValueError("Invalid contributor avatar")


def fetch_completed_issue_reporters() -> list[dict]:
    """Return unique users who opened an issue closed as 'completed', ordered by count desc then login."""
    counts: dict[str, int] = {}
    users: dict[str, dict] = {}
    page = 1
    while page <= 10:
        items = fetch_json(f"https://api.github.com/repos/{REPO}/issues?state=closed&per_page=100&page={page}")
        if not isinstance(items, list) or not items:
            break
        for item in items:
            if not isinstance(item, dict) or "pull_request" in item:
                continue
            if item.get("state_reason") != "completed":
                continue
            user = item.get("user")
            if not isinstance(user, dict) or user.get("type") != "User":
                continue
            login = (user.get("login") or "").strip()
            if not login:
                continue
            counts[login] = counts.get(login, 0) + 1
            users.setdefault(login, user)
        if len(items) < 100:
            break
        page += 1
    return [users[login] for login in sorted(users, key=lambda l: (-counts[l], l.lower()))]


def release_credits(tag: str = "") -> dict[str, list[dict]]:
    """Include extra helpers and reporters of still-open issues."""
    groups = {"功能建議與問題回報": "issue", "額外協助": "extra"}
    credits = {role: [] for role in groups.values()}
    notes = Path(__file__).resolve().parents[1] / "distribution" / "release-notes"
    for path in sorted(notes.glob("v*.md")):
        if tag and path.stem != tag:
            continue
        role = None
        for line in path.read_text(encoding="utf-8").splitlines():
            if line.startswith("#"):
                role = groups.get(line[4:].split(" · ")[0]) if line.startswith("### ") else None
            match = re.match(r"^- @([A-Za-z0-9-]{1,39})(?: |$)", line)
            if role and match:
                login = match.group(1)
                credits[role].append({"type": "User", "login": login,
                                      "avatar_url": f"https://github.com/{login}.png"})
    return credits


def generate(output: Path) -> None:
    # The repository sidebar includes bots omitted by the REST contributors API.
    sidebar = json.loads(fetch_bytes(
        f"https://github.com/{REPO}/_sidebar/contributors",
        {"User-Agent": "ProjectKey", "Accept": "application/json"},
    ))
    contributors = [
        {"login": p["login"], "avatar_url": p["avatarUrl"],
         "name": p.get("profileName") or p["login"]}
        for p in sidebar["contributors"]
    ]
    # The count can leave out a listed bot; only a shorter list means people are missing.
    if not contributors or len(contributors) < sidebar["contributorCount"]:
        raise ValueError("incomplete GitHub sidebar")
    people: list[tuple[dict, str]] = [(p, "code") for p in contributors]
    credits = release_credits()
    people.extend((p, "extra") for p in credits["extra"])
    # The release is published after packaging. Read its credits from the tag.
    tag = os.environ.get("TAG")
    if tag:
        current = release_credits(tag)
        people.extend((p, "issue") for p in current["issue"])
    people.extend((p, "issue") for p in fetch_completed_issue_reporters())
    people.extend((p, "issue") for p in credits["issue"])
    rows: list[str] = []
    seen_logins: set[str] = set()

    for person, role in people:
        if not isinstance(person, dict):
            continue
        login = (person.get("login") or "").strip()
        avatar_url = (person.get("avatar_url") or "").strip()
        if not login or not avatar_url or "/" in login or ".." in login:
            continue
        if login.lower().endswith("[bot]") or login.lower() in seen_logins:
            continue
        seen_logins.add(login.lower())

        display_name = person.get("name")
        if not display_name:
            profile = fetch_json(f"https://api.github.com/users/{login}")
            avatar_url = profile.get("avatar_url") or avatar_url
            display_name = (profile.get("name") or "").strip()
        if not display_name:
            display_name = login
        display_name = display_name.replace("\t", " ").replace("\n", " ").strip()

        avatar_url = re.sub(r"([?&])s=\d+", r"\g<1>s=96", avatar_url)
        sep = "&" if "?" in avatar_url else "?"
        img_data = fetch_bytes(avatar_url if "s=96" in avatar_url else f"{avatar_url}{sep}s=96")
        filename = login + image_extension(img_data)
        (output / filename).write_bytes(img_data)
        rows.append(f"{filename}\t{display_name}\t{role}")

    if not any(row.endswith("\tcode") for row in rows):
        raise ValueError("No human contributors found")
    (output / "people.tsv").write_text("\n".join(rows) + "\n", encoding="utf-8")
    print(f"Generated {len(rows)} contributors")


def main() -> int:
    with tempfile.TemporaryDirectory(dir=OUT_DIR.parent) as tmp:
        output = Path(tmp) / "contributors"
        output.mkdir()
        generate(output)
        if OUT_DIR.exists():
            shutil.rmtree(OUT_DIR)
        output.rename(OUT_DIR)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
