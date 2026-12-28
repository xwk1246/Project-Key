#!/usr/bin/env python3
"""Offline regression checks for tools/fetch-contributors.py."""
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

spec = importlib.util.spec_from_file_location("fetch_contributors", Path(__file__).parent / "fetch-contributors.py")
contributors = importlib.util.module_from_spec(spec)
spec.loader.exec_module(contributors)


class ContributorTests(unittest.TestCase):
    def generate(self, logins, count):
        sidebar = {"contributorCount": count,
                   "contributors": [{"login": n, "profileName": n, "avatarUrl": "https://example.org/a"} for n in logins]}

        def fetch(url, headers=None):
            return json.dumps(sidebar).encode() if url.endswith("/_sidebar/contributors") else b"\x89PNG\r\n\x1a\n"

        with tempfile.TemporaryDirectory() as tmp, mock.patch.multiple(
                contributors, fetch_bytes=fetch, fetch_completed_issue_reporters=lambda: [],
                release_credits=lambda tag="": {"issue": [], "extra": []}):
            contributors.generate(Path(tmp))
            return (Path(tmp) / "people.tsv").read_text(encoding="utf-8")

    def test_uncounted_bot(self):
        self.assertEqual(self.generate(["someone", "github-actions[bot]"], 1), "someone.png\tsomeone\tcode\n")

    def test_incomplete_sidebar(self):
        for logins, count in ((["someone"], 2), ([], 0)):
            with self.assertRaises(ValueError):
                self.generate(logins, count)


if __name__ == "__main__":
    unittest.main()
