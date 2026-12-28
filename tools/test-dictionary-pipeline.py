#!/usr/bin/env python3
"""Unit tests for the curated dictionary pipeline and split word lists:
- tools/bigram-trainer/supplement.py curated (reported-terms.tsv & rejected-terms.tsv)
- tools/check-dictionary.py (--reported, --rejected)
- tools/bigram-trainer/{reported,rejected}-terms.tsv and split English/mixed-words validation
"""
import contextlib
import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SUPPLEMENT = ROOT / "tools/bigram-trainer/supplement.py"
CHECK_DICT = ROOT / "tools/check-dictionary.py"
REPORTED = ROOT / "tools/bigram-trainer/reported-terms.tsv"
REJECTED = ROOT / "tools/bigram-trainer/rejected-terms.tsv"

SAMPLE_DATA = """\
# format org.openvanilla.mcbopomofo.sorted
ㄅㄠ 包 -4.000000
ㄅㄞˋ 敗 -4.500000
ㄅㄨˋ 不 -2.500000
ㄈㄤˊ 防 -4.200000
ㄐㄧˊ 吃 -4.372608
ㄐㄧˊ 及 -3.119842
ㄐㄩ 狙 -5.500000
ㄌㄚ 拉 -4.300000
ㄇㄤˊ 盲 -4.500000
ㄆㄛˋ 破 -4.300000
ㄆㄛˋ-ㄈㄤˊ 破房 -6.500000
ㄅㄞˋ-ㄌㄚ 敗拉 -5.000000
ㄗㄨㄟˋ 最 -3.000000
"""


def load_check_dictionary():
    spec = importlib.util.spec_from_file_location("check_dictionary", CHECK_DICT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class DictionaryPipelineTests(unittest.TestCase):
    def run_curated(self, data_text, reported_text, rejected_text=None):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            data_file = tmp_path / "data.txt"
            rep_file = tmp_path / "reported.tsv"
            data_file.write_text(data_text, encoding="utf-8")
            rep_file.write_text(reported_text, encoding="utf-8")
            cmd = [sys.executable, str(SUPPLEMENT), "curated", str(data_file), str(rep_file)]
            if rejected_text is not None:
                rej_file = tmp_path / "rejected.tsv"
                rej_file.write_text(rejected_text, encoding="utf-8")
                cmd.append(str(rej_file))
            proc = subprocess.run(cmd, capture_output=True, text=True, check=True)
            return proc.stdout

    def test_curated_adds_derived_and_explicit_terms(self):
        reported = "# comment\n\n盲狙\tauto-derived\n破防\tㄆㄛˋ-ㄈㄤˊ\texplicit\n"
        out = self.run_curated(SAMPLE_DATA, reported)
        self.assertIn("ㄇㄤˊ-ㄐㄩ 盲狙 -7.000000", out)
        self.assertIn("ㄆㄛˋ-ㄈㄤˊ 破防 -7.000000", out)

    def test_curated_keeps_existing_score(self):
        data = SAMPLE_DATA + "ㄇㄤˊ-ㄐㄩ 盲狙 -5.123456\n"
        out = self.run_curated(data, "盲狙\texisting\n")
        self.assertIn("ㄇㄤˊ-ㄐㄩ 盲狙 -5.123456", out)
        self.assertNotIn("ㄇㄤˊ-ㄐㄩ 盲狙 -7.000000", out)

    def test_curated_drop_and_floor_and_sole_char_guard(self):
        rejected = (
            "# guard rules\n"
            "ㄐㄧˊ\t吃\tfloor\t#60 rare reading\n"
            "ㄅㄞˋ-ㄌㄚ\t敗拉\tdrop\tbad phrase\n"
            "ㄗㄨㄟˋ\t最\tdrop\tsole char must survive\n"
        )
        out = self.run_curated(SAMPLE_DATA, "# empty\n", rejected)
        self.assertIn("ㄐㄧˊ 吃 -6.800000", out)
        self.assertNotIn("敗拉", out)
        # Dropping the sole character of a syllable would cause typing it to beep; must be kept.
        self.assertIn("ㄗㄨㄟˋ 最 -3.000000", out)

    def test_check_dictionary_reported_and_rejected_guards(self):
        cd = load_check_dictionary()
        rows = {
            "ㄐㄧˊ": [(-3.12, "及"), (-4.37, "吃")],
            "ㄅㄞˋ-ㄌㄚ": [(-5.0, "敗拉")],
        }
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            rep = tmp_path / "reported.tsv"
            rej = tmp_path / "rejected.tsv"
            rep.write_text("盲狙\tmissing\n吃\tㄔ\texplicit missing\n", encoding="utf-8")
            rej.write_text("ㄐㄧˊ\t吃\tfloor\ttoo high\nㄅㄞˋ-ㄌㄚ\t敗拉\tdrop\tstill present\n", encoding="utf-8")
            rep_faults = cd.check_reported(rep, rows)
            rej_faults = cd.check_rejected(rej, rows)
            self.assertEqual(len(rep_faults), 2)
            self.assertEqual(len(rej_faults), 2)

    def test_check_dictionary_punctuation_order(self):
        sys.path.insert(0, str(ROOT / "tools/bigram-trainer"))
        import supplement
        cd = load_check_dictionary()
        upstream = "_punctuation_Standard_< ， 0.0\n_punctuation_Standard_< ︿ 0.0\n"
        with tempfile.TemporaryDirectory() as tmp:
            marks, base = Path(tmp) / "marks.txt", Path(tmp) / "base.txt"
            marks.write_text("# order\n_punctuation_Standard_< ， 0.0\n_punctuation_Standard_< \u3000 0.0\n", encoding="utf-8")
            base.write_text(SAMPLE_DATA + upstream, encoding="utf-8")
            for order, faults in (((marks, base), 0), ((base, marks), 1)):
                merged = Path(tmp) / "merged.txt"
                with merged.open("w", encoding="utf-8", newline="\n") as out, contextlib.redirect_stdout(out):
                    supplement.merge(order[0], order[1:])
                self.assertEqual(len(cd.check_punctuation(marks, merged)), faults)
            marks.write_text("# empty\n", encoding="utf-8")
            self.assertEqual(len(cd.check_punctuation(marks, merged)), 1)

    def test_real_curated_tables(self):
        cd = load_check_dictionary()
        # Locate a trained data.txt if present locally (otherwise fall back to McBopomofo build output).
        candidates = [
            ROOT / "tools/bigram-trainer/.cache/data.txt",
            Path.home() / ".local/share/projectkey/models",
            ROOT / "platforms/linux/build/mcbopomofo/Source/Data/data.txt",
        ]
        data_file = None
        for c in candidates:
            if c.is_file():
                data_file = c
                break
            if c.is_dir():
                found = sorted(c.glob("*/data.txt"))
                if found:
                    data_file = found[-1]
                    break
        if data_file is None:
            self.skipTest("no local data.txt available")

        # Verify supplement.py curated can derive readings for every reported term and that the
        # resulting dictionary passes all check-dictionary.py invariants without warnings.
        with tempfile.TemporaryDirectory() as tmp:
            curated_file = Path(tmp) / "data-curated.txt"
            proc = subprocess.run(
                [sys.executable, str(SUPPLEMENT), "curated", str(data_file), str(REPORTED), str(REJECTED)],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertNotIn("cannot derive reading", proc.stderr, proc.stderr)
            curated_file.write_text(proc.stdout, encoding="utf-8")
            faults = cd.check(str(curated_file), str(REPORTED), str(REJECTED))
            self.assertEqual(faults, [], f"curated dictionary faults: {faults}")

    def test_fetch_names_groups_and_normalization(self):
        fn_path = ROOT / "tools/bigram-trainer/fetch_names.py"
        spec = importlib.util.spec_from_file_location("fetch_names", fn_path)
        fn = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(fn)

        for required in (
            "taiwan", "japan", "character", "vtuber", "character_alias",
            "tw_station", "tw_school", "tw_hospital", "tw_org", "work_acg", "work_game",
        ):
            self.assertIn(required, fn.GROUPS)
            self.assertTrue(fn.GROUPS[required])
        # place_readings fallback: > MAX_READING_VARIANTS emits top-scoring reading instead of [].
        sys.path.insert(0, str(ROOT / "tools/bigram-trainer"))
        import supplement
        known = {
            "長": {"ㄔㄤˊ": -3.0, "ㄓㄤˇ": -3.5},
            "重": {"ㄓㄨㄥˋ": -3.1, "ㄔㄨㄥˊ": -3.6},
            "樂": {"ㄌㄜˋ": -3.2, "ㄩㄝˋ": -3.7},
        }
        self.assertEqual(supplement.place_readings(known, "長重樂"), ["ㄔㄤˊ-ㄓㄨㄥˋ-ㄌㄜˋ"])
        # Taiwan variant normalization (臺->台, 佈->布, 賬->帳) and 2..8 Han char window.
        self.assertEqual(fn.normalize_label("國立臺灣大學", "zh-tw"), "國立台灣大學")
        self.assertEqual(fn.normalize_label("國立虎尾科技大學", "zh-tw"), "國立虎尾科技大學")
        self.assertEqual(fn.normalize_label("南港軟體園區站", "zh-tw"), "南港軟體園區站")
        self.assertEqual(fn.normalize_label("A", "zh-tw"), "")
        self.assertEqual(fn.normalize_label("太長了九個字的名字啊", "zh-tw"), "")
        self.assertEqual(fn.normalize_label("機動戰士高達SEED", "zh-tw"), "")

        proc = subprocess.run([sys.executable, str(fn_path), "--list"], capture_output=True, text=True, check=True)
        listed = proc.stdout.strip().splitlines()
        self.assertIn("tw_station", listed)
        self.assertIn("work_game", listed)

    def test_fetch_companies_normalization_and_extraction(self):
        fc_path = ROOT / "tools/bigram-trainer/fetch_companies.py"
        spec = importlib.util.spec_from_file_location("fetch_companies", fc_path)
        fc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(fc)

        self.assertEqual(fc.normalize_short("鮮活果汁-KY"), "鮮活果汁")
        self.assertEqual(fc.normalize_short("仁新*"), "仁新")
        self.assertEqual(fc.normalize_short("倚天酷碁-創"), "倚天酷碁")
        self.assertEqual(fc.normalize_short("臺銀證券"), "台銀證券")
        self.assertEqual(fc.normalize_short("91APP*-KY"), "")

        self.assertEqual(fc.normalize_full("臺灣水泥股份有限公司"), "台灣水泥")
        self.assertEqual(fc.normalize_full("英屬開曼群島商駿吉控股(股)公司"), "駿吉控股")
        self.assertEqual(fc.normalize_full("晉鋒科技(開曼)股份有限公司"), "晉鋒科技")
        self.assertEqual(fc.normalize_full("廣華控股有限公司"), "廣華控股")
        self.assertEqual(fc.normalize_full("中國石油化學工業開發(股)公司"), "")  # > 8 Han chars

        rows = [
            {"公司代號": "1101", "公司簡稱": "台泥", "公司名稱": "臺灣水泥股份有限公司"},
            {"公司代號": "1101", "公司簡稱": "台泥", "公司名稱": "台泥股份有限公司"},
            {"公司代號": "9999", "公司簡稱": "ABC-KY", "公司名稱": "美商測試科技股份有限公司"},
        ]
        terms = list(fc.extract_terms(rows, "listed"))
        self.assertEqual(
            terms,
            [
                ("台泥", "mops:listed:1101"),
                ("台灣水泥", "mops:listed:1101"),
                ("測試科技", "mops:listed:9999"),
            ],
        )

        proc = subprocess.run([sys.executable, str(fc_path), "--list"], capture_output=True, text=True, check=True)
        self.assertEqual(proc.stdout.strip().splitlines(), ["listed", "otc", "emerging", "public"])

    def test_split_english_extra_and_mixed_words_dirs(self):
        # 1. build-english-words.py merges every *.txt inside an --extra directory.
        builder = ROOT / "tools/english-words/build-english-words.py"
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base = tmp_path / "base.txt"
            extra_dir = tmp_path / "extra"
            extra_dir.mkdir()
            base.write_text("# base\nalpha\n", encoding="utf-8")
            (extra_dir / "a.txt").write_text("# a\nnavbar\n", encoding="utf-8")
            (extra_dir / "b.txt").write_text("# b\nramen\n", encoding="utf-8")
            out = tmp_path / "out.txt"
            subprocess.run(
                [sys.executable, str(builder), "--merge", str(base), "--extra", str(extra_dir), "--output", str(out)],
                check=True,
                capture_output=True,
            )
            words = [l for l in out.read_text(encoding="utf-8").splitlines() if l and not l.startswith("#")]
            self.assertEqual(words, ["alpha", "navbar", "ramen"])

        # 2. core/data/mixed-words/*.txt has valid M/C rows and no duplicate C keys across files.
        mixed_dir = ROOT / "core/data/mixed-words"
        files = sorted(mixed_dir.glob("*.txt"))
        self.assertGreaterEqual(len(files), 2)
        seen_c = {}
        total_rows = 0
        for path in files:
            for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                line = raw.strip()
                if not line or line.startswith("#"):
                    continue
                parts = line.split("\t")
                if parts[0] == "C":
                    self.assertEqual(len(parts), 3, f"{path.name}:{lineno}: {line}")
                    key = parts[1].lower()
                    self.assertNotIn(key, seen_c, f"duplicate C key '{key}' in {path.name}:{lineno} and {seen_c.get(key)}")
                    seen_c[key] = f"{path.name}:{lineno}"
                elif parts[0] == "M":
                    self.assertEqual(len(parts), 4, f"{path.name}:{lineno}: {line}")
                else:
                    self.fail(f"{path.name}:{lineno}: unexpected row kind {parts[0]!r}")
                total_rows += 1
        self.assertGreater(total_rows, 500)


if __name__ == "__main__":
    unittest.main()
