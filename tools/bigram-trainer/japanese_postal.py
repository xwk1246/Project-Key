"""Convert Japan Post's utf_ken_all.zip to sorted UTF-8 postal-code/address rows."""
import csv
import io
import pathlib
import sys
import zipfile

rows = set()
with zipfile.ZipFile(sys.argv[1]) as archive:
    with archive.open("utf_ken_all.csv") as data:
        for row in csv.reader(io.TextIOWrapper(data, encoding="utf-8-sig")):
            code = row[2]
            if not (len(code) == 7 and code.isdigit()):
                raise AssertionError('Failed check: len(code) == 7 and code.isdigit()')
            town = row[8].split("（", 1)[0]
            if town == "以下に掲載がない場合" or town.endswith("の次に番地がくる場合") or "一円" in town:
                town = ""
            rows.add(code + " " + row[6] + row[7] + town)
out = pathlib.Path(__file__).resolve().parents[2] / "core/data/japanese-postal.txt"
out.write_text("\n".join(sorted(rows)) + "\n", encoding="utf-8", newline="\n")
