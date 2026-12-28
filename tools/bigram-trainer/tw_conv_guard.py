#!/usr/bin/env python3
"""Taiwan Traditional Chinese corpus conversion guard (tw-conv).

Distinguishes native Taiwan Traditional text (left untouched) from mixed/Simplified
sources (converted without applying TWPhrases to Traditional sentences, and fixing
known OpenCC single-char / phrase regressions). Run directly to execute self-tests.
"""
import argparse
import sys
from pathlib import Path

# Taiwan Traditional characters that OpenCC s2twp / TWVariants over-converts or corrupts.
# Applied after OpenCC conversion on Simplified sentences ONLY.
TW_POST_FIX = {
    "佈": "布",
    "臺": "台",
    "賬": "帳",
    "溼": "濕",
    "牀": "床",
    "祕": "秘",
    "羣": "群",
    "竈": "灶",
    "喫": "吃",
}

# Known Taiwan phrases that OpenCC s2twp corrupts if applied to native Traditional text.
TW_NATIVE_PROTECT_FIXTURES = [
    "管理員權限不足",
    "安裝這個插件",
    "我在床上看程序",
    "今天去台南玩",
    "記得把帳號填好",
    "保濕乳液很好用",
    "排泄物要清理",
    "這間廚房的灶很舊",
    "大家在群組裡討論",
    "這裡面的環境不錯",
    "后里馬場很好玩",
    "于美人主持節目",
    "韋斯咸對戰利物浦",
]

# Simplified sentences -> expected Taiwan Traditional output.
SIMP_CONVERSION_FIXTURES = [
    ("这里面的程序有权限问题", "這裡面的程式有權限問題"),
    ("今天去台南玩，记得把账号填好", "今天去台南玩，記得把帳號填好"),
    ("保湿乳液很好用", "保濕乳液很好用"),
    ("之后他去了十万里外的地方", "之後他去了十萬里外的地方"),
    ("我们把这个软件安装好", "我們把這個軟體安裝好"),
    ("你为什么这么说，这里面干脆弄干净", "你為什麼這麼說，這裡面乾脆弄乾淨"),
]

# Taiwan Traditional phrases containing superficially similar characters must remain untouched.
TW_PROTECT_MORE_FIXTURES = [
    "今天走了五公里路",
    "這件事為什麼會發生，他沒有說什麼",
    "裡面已經整理乾淨，並且於是決定出發",
]

# Big5-encodable Simplified words/compounds that only appear in Mainland Simplified prose
# (never used as standalone words in modern Taiwan Traditional, unlike 后/台/里/于).
EXTRA_SIMP_SIGNALS = (
    "之后", "以后", "最后", "后面", "前后", "万里", "千万", "百万", "十万",
    "什么", "怎么", "那么", "这么", "为什么", "里面", "并且", "于是",
    "干脆", "干净", "干燥", "干嘛", "干部", "干涉", "干扰",
)

MIN_EXPECTED_SIMP_CHARS = 3000


def is_big5_char(ch):
    try:
        ch.encode("big5")
        return True
    except UnicodeEncodeError:
        return False


def load_opencc_simp_only(ts_table_path):
    """Build exact set of unambiguous Simplified-only characters from TSCharacters.txt.

    Excludes Big5-encodable characters (e.g., 管/床/台/玩/家/群/面/后/里/于/咸) which are
    valid Taiwan Traditional characters that also happen to be Simplified targets.
    """
    trad_chars = set()
    simp_targets = set()
    with Path(ts_table_path).open(encoding="utf-8") as table_file:
        for raw_line in table_file:
            line = raw_line.strip()
            if not line or line.startswith("#") or "\t" not in line:
                continue
            trad_char, simp_field = line.split("\t", 1)
            trad_chars.add(trad_char)
            for candidate in simp_field.split():
                if candidate != trad_char:
                    simp_targets.add(candidate)
    return frozenset(ch for ch in (simp_targets - trad_chars) if not is_big5_char(ch))


def classify_sentence(text, simp_only):
    """Classify a sentence as 'simp' or 'trad' based on unambiguous Simplified signals."""
    if any(ch in simp_only for ch in text):
        return "simp"
    if any(signal in text for signal in EXTRA_SIMP_SIGNALS):
        return "simp"
    return "trad"


def apply_tw_post_fix(text):
    return "".join(TW_POST_FIX.get(ch, ch) for ch in text)


def convert_line(text, kind, simp_only, opencc_fn=None):
    """Convert a line according to source kind ('native' or 'mixed').

    - 'native': returned verbatim without touching a single character.
    - 'mixed': Traditional sentences are kept verbatim; Simplified sentences go through
      opencc_fn (if provided) plus TW_POST_FIX.
    """
    if kind == "native":
        return text
    if kind != "mixed":
        raise ValueError(f"unsupported kind: {kind!r}; expected 'native' or 'mixed'")
    if classify_sentence(text, simp_only) == "trad":
        return text
    converted = opencc_fn(text) if opencc_fn else text
    return apply_tw_post_fix(converted)


def run_self_tests(ts_table_path):
    simp_only = load_opencc_simp_only(ts_table_path)
    if not (len(simp_only) > MIN_EXPECTED_SIMP_CHARS):
        raise AssertionError(f"unexpected simp_only size: {len(simp_only)}")
    for sentence in TW_NATIVE_PROTECT_FIXTURES + TW_PROTECT_MORE_FIXTURES:
        if not (convert_line(sentence, "native", simp_only) == sentence):
            raise AssertionError(f"native altered: {sentence}")
        if not (classify_sentence(sentence, simp_only) == "trad"):
            raise AssertionError(f"Taiwan sentence misclassified as simp: {sentence}")
        if not (convert_line(sentence, "mixed", simp_only, lambda _: "CORRUPTED") == sentence):
            raise AssertionError(f"mixed altered trad: {sentence}")
    for simp_sentence, _ in SIMP_CONVERSION_FIXTURES:
        if not (classify_sentence(simp_sentence, simp_only) == "simp"):
            raise AssertionError(f"simp sentence missed: {simp_sentence}")
    if not (apply_tw_post_fix("佈告欄 臺北 賬號 保溼 牀上 祕密 羣組 竈台 喫飯") == (
        "布告欄 台北 帳號 保濕 床上 秘密 群組 灶台 吃飯"
    )):
        raise AssertionError("Failed check: apply_tw_post_fix('佈告欄 臺北 賬號 保溼 牀上 祕密 羣組 竈台 喫飯') == '布告欄 台北 帳號 保濕 床上 秘密 群組 灶台 吃飯'")
    try:
        convert_line("測試", "unknown", simp_only)
        raise AssertionError("expected ValueError for unknown kind")
    except ValueError:
        pass
    print(
        f"tw_conv_guard passed: {len(simp_only)} simp-only chars, "
        f"{len(TW_NATIVE_PROTECT_FIXTURES)} native guards, {len(SIMP_CONVERSION_FIXTURES)} simp checks"
    )


def main():
    parser = argparse.ArgumentParser(description="Taiwan Traditional Chinese corpus conversion guard")
    parser.add_argument("--ts-table", default="core/data/TSCharacters.txt", help="Path to OpenCC TSCharacters.txt")
    parser.add_argument("--test", action="store_true", help="Run guard self-tests")
    args = parser.parse_args()
    if args.test or len(sys.argv) == 1:
        run_self_tests(args.ts_table)


if __name__ == "__main__":
    main()
