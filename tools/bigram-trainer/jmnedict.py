# /// script
# dependencies = ["lxml>=6.1"]
# ///
"""Build a sorted IME index from EDRDG JMnedict.xml.gz (CC BY-SA 4.0)."""
import gzip
import pathlib
import sys
import unicodedata

from lxml import etree as ET


def hiragana(text):
    return "".join(chr(ord(c) - 96) if "ァ" <= c <= "ヶ" else c
                   for c in unicodedata.normalize("NFKC", text))

def entries(stream):
    events = ET.iterparse(stream, resolve_entities="internal", no_network=True, events=("start", "end"))
    _, root = next(events)
    for event, node in events:
        if event != "end" or node.tag != "entry":
            continue
        spellings = [e.text for e in node.findall("k_ele/keb")]
        types = sorted({e.text for e in node.findall("trans/name_type")})
        for reading in node.findall("r_ele"):
            kana = reading.findtext("reb")
            allowed = [e.text for e in reading.findall("re_restr")]
            for word in allowed or spellings or [kana]:
                yield hiragana(kana), word, types
        root.clear()

if __name__ == "__main__":
    rows = {}
    with gzip.open(sys.argv[1]) as stream:
        for kana, word, types in entries(stream):
            rows.setdefault((kana, word), set()).update(types)
    output = pathlib.Path(__file__).resolve().parents[2] / "core/data/jmnedict.tsv"
    with output.open("w", encoding="utf-8", newline="\n") as f:
        for (kana, word), types in sorted(rows.items()):
            print(kana, word, "|".join(sorted(types)) or "unclassified name", sep="\t", file=f)
    print(len(rows), "unique reading/spelling pairs")
