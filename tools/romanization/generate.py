#!/usr/bin/env python3
"""Writes core/engine/model/RomanizationTable.inc: each dictionary syllable's spellings in the
romanizations Setting::kKeyboardLayout offers besides the Zhuyin layouts.

Usage: generate.py <McBopomofo data.txt> <out.inc>

The syllables are the toneless readings of data.txt. Each system's spellings come from its
rules below, not from another input method's tables. The initials come first, for typing a
syllable by its initial alone.
"""
import sys

INITIALS = "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ"
MEDIALS = "ㄧㄨㄩ"
RETROFLEX = "ㄓㄔㄕㄖ"
SIBILANT = "ㄗㄘㄙ"
PALATAL = "ㄐㄑㄒ"
LABIAL = "ㄅㄆㄇㄈ"


def initials(spellings):
    return dict(zip(INITIALS, spellings.split()))


# Each system's initials, in SYSTEMS' order; a lone initial stands for a syllable (簡拼) unless two share it.
HANYU_INITIALS = initials("b p m f d t n l g k h j q x zh ch sh r z c s")
SECONDARY_INITIALS = initials("b p m f d t n l g k h j ch sh j ch sh r tz ts s")
YALE_INITIALS = initials("b p m f d t n l g k h j ch sy j ch sh r dz ts s")
HUALUO_INITIALS = initials("b p m f d t n l g k h j ch s jh ch sh r z ts s")
UNIVERSAL_INITIALS = initials("b p m f d t n l g k h j c s jh ch sh r z c s")
WADE_GILES_INITIALS = initials("p p' m f t t' n l k k' h ch ch' hs ch ch' sh j ts ts' s")


def split(syllable):
    i = m = f = ""
    rest = syllable
    if rest and rest[0] in INITIALS:
        i, rest = rest[0], rest[1:]
    if rest and rest[0] in MEDIALS:
        m, rest = rest[0], rest[1:]
    f = rest
    return i, m, f


# Finals after an initial, by medial + final, shared by the systems that spell them alike.
HANYU_FINALS = {
    "ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄝ": "eh", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "ao", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
    "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "er",
    "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄜ": "ie", "ㄧㄝ": "ie", "ㄧㄞ": "iai", "ㄧㄠ": "iao", "ㄧㄡ": "iu", "ㄧㄢ": "ian",
    "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
    "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "uo", "ㄨㄞ": "uai", "ㄨㄟ": "ui", "ㄨㄢ": "uan", "ㄨㄣ": "un", "ㄨㄤ": "uang",
    "ㄨㄥ": "ong",
    "ㄩ": "v", "ㄩㄝ": "ve", "ㄩㄢ": "van", "ㄩㄣ": "vn", "ㄩㄥ": "iong",
}
# Finals with no initial, by medial + final.
HANYU_ALONE = {
    "ㄧ": "yi", "ㄧㄚ": "ya", "ㄧㄛ": "yo", "ㄧㄜ": "ye", "ㄧㄝ": "ye", "ㄧㄞ": "yai", "ㄧㄠ": "yao", "ㄧㄡ": "you",
    "ㄧㄢ": "yan", "ㄧㄣ": "yin", "ㄧㄤ": "yang", "ㄧㄥ": "ying",
    "ㄨ": "wu", "ㄨㄚ": "wa", "ㄨㄛ": "wo", "ㄨㄞ": "wai", "ㄨㄟ": "wei", "ㄨㄢ": "wan", "ㄨㄣ": "wen", "ㄨㄤ": "wang",
    "ㄨㄥ": "weng",
    "ㄩ": "yu", "ㄩㄝ": "yue", "ㄩㄢ": "yuan", "ㄩㄣ": "yun", "ㄩㄥ": "yong",
}


def hanyu(syllable):
    i, m, f = split(syllable)
    initial = HANYU_INITIALS
    if not i:
        if not m:
            return [HANYU_FINALS[f]]
        return [HANYU_ALONE[m + f]]
    if not m and not f:
        return [initial[i] + "i"]  # zhi, zi
    final = HANYU_FINALS[m + f]
    if i in PALATAL and m == "ㄩ":
        return [initial[i] + final.replace("v", "u", 1)]  # ju, xue, qun
    # Not lu for 綠, which is ㄌㄨ's spelling.
    if m + f == "ㄨㄥ" and i in LABIAL:
        return [initial[i] + "eng"]
    return [initial[i] + final]


def secondary(syllable):
    i, m, f = split(syllable)
    initial = SECONDARY_INITIALS
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄝ": "eh", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "au", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "er",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄜ": "ie", "ㄧㄝ": "ie", "ㄧㄞ": "iai", "ㄧㄠ": "iau", "ㄧㄡ": "iou",
        "ㄧㄢ": "ian", "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "uo", "ㄨㄞ": "uai", "ㄨㄟ": "uei", "ㄨㄢ": "uan", "ㄨㄣ": "uen", "ㄨㄤ": "uang",
        "ㄨㄥ": "ung",
        "ㄩ": "iu", "ㄩㄝ": "iue", "ㄩㄢ": "iuan", "ㄩㄣ": "iun", "ㄩㄥ": "iung",
    }
    alone = dict(HANYU_ALONE, **{"ㄧㄠ": "yau", "ㄩㄥ": "yung"})
    if not i:
        return [finals[f]] if not m else [alone[m + f]]
    if not m and not f:
        return [{"ㄓ": "jr", "ㄔ": "chr", "ㄕ": "shr", "ㄖ": "r", "ㄗ": "tz", "ㄘ": "tsz", "ㄙ": "sz"}[i]]
    if m + f == "ㄨㄥ" and i in LABIAL:
        return [initial[i] + "eng"]
    return [initial[i] + finals[m + f]]


def yale(syllable):
    i, m, f = split(syllable)
    initial = YALE_INITIALS
    vowel = {"ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄝ": "e", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "au", "ㄡ": "ou", "ㄢ": "an",
             "ㄣ": "en", "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "er"}
    special = {
        "ㄝ": "eh", "ㄧ": "i", "ㄧㄣ": "in", "ㄧㄥ": "ing", "ㄧㄡ": "you", "ㄨ": "u", "ㄨㄣ": "wun", "ㄨㄥ": "ung",
        "ㄩ": "yu", "ㄩㄝ": "ywe", "ㄩㄢ": "ywan", "ㄩㄣ": "yun", "ㄩㄥ": "yung", "ㄧㄝ": "ye", "ㄧㄜ": "ye",
    }
    alone = dict(HANYU_ALONE, **{"ㄧㄠ": "yau", "ㄩㄝ": "ywe", "ㄩㄢ": "ywan", "ㄩㄥ": "yung"})
    if not i:
        return [special.get(f, vowel.get(f))] if not m else [alone[m + f]]
    if not m and not f:
        return [{"ㄓ": "jr", "ㄔ": "chr", "ㄕ": "shr", "ㄖ": "r", "ㄗ": "dz", "ㄘ": "tsz", "ㄙ": "sz"}[i]]
    if i == "ㄒ" and m in "ㄧㄩ":  # s and the medial's y: syi, syau, syu
        rest = special.get(m + f) or "y" + vowel[f]
        return ["s" + (rest if rest.startswith("y") else "y" + rest)]
    if m + f in special:
        s = special[m + f]
        if m + f == "ㄨㄥ" and i in LABIAL:
            return [initial[i] + "eng"]
        return [initial[i] + s]
    if m == "ㄧ":
        return [initial[i] + "y" + vowel[f]]
    if m == "ㄨ":
        return [initial[i] + "w" + vowel[f]]
    if not m and f == "ㄛ" and i in LABIAL:
        return [initial[i] + "wo"]
    return [initial[i] + vowel[f]]


def universal(syllable, hualuo=False):
    i, m, f = split(syllable)
    initial = HUALUO_INITIALS if hualuo else UNIVERSAL_INITIALS
    finals = dict(HANYU_FINALS, **{"ㄧㄡ": "iou", "ㄨㄟ": "uei", "ㄨㄥ": "ong", "ㄩ": "yu", "ㄩㄝ": "yueh" if hualuo else "yue",
                                   "ㄩㄢ": "yuan", "ㄩㄣ": "yun", "ㄩㄥ": "yong", "ㄧㄝ": "ieh" if hualuo else "ie"})
    alone = dict(HANYU_ALONE, **{"ㄨㄣ": "wun", "ㄨㄥ": "wong", "ㄩㄝ": "yueh" if hualuo else "yue",
                                 "ㄧㄝ": "yeh" if hualuo else "ye"})
    if not i:
        return [finals[f]] if not m else [alone[m + f]]
    if not m and not f:
        return [initial[i] + "ih"]
    if m + f == "ㄨㄥ" and i in LABIAL:
        return [initial[i] + ("eng" if hualuo else "ong")]
    if not m and f == "ㄥ" and i == "ㄈ" and not hualuo:
        return ["fong"]
    return [initial[i] + finals[m + f]]


def wade_giles(syllable):
    i, m, f = split(syllable)
    initial = WADE_GILES_INITIALS
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄝ": "eh", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "ao", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "erh",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄜ": "ieh", "ㄧㄝ": "ieh", "ㄧㄞ": "iai", "ㄧㄠ": "iao", "ㄧㄡ": "iu",
        "ㄧㄢ": "ien", "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "uo", "ㄨㄞ": "uai", "ㄨㄟ": "ui", "ㄨㄢ": "uan", "ㄨㄣ": "un", "ㄨㄤ": "uang",
        "ㄨㄥ": "ung",
        "ㄩ": "v", "ㄩㄝ": "veh", "ㄩㄢ": "van", "ㄩㄣ": "vn", "ㄩㄥ": "iung",
    }
    alone = {
        "ㄧ": "i", "ㄧㄚ": "ya", "ㄧㄛ": "yo", "ㄧㄜ": "yeh", "ㄧㄝ": "yeh", "ㄧㄞ": "yai", "ㄧㄠ": "yao", "ㄧㄡ": "yu",
        "ㄧㄢ": "yen", "ㄧㄣ": "yin", "ㄧㄤ": "yang", "ㄧㄥ": "ying",
        "ㄨ": "wu", "ㄨㄚ": "wa", "ㄨㄛ": "wo", "ㄨㄞ": "wai", "ㄨㄟ": "wei", "ㄨㄢ": "wan", "ㄨㄣ": "wen", "ㄨㄤ": "wang",
        "ㄨㄥ": "weng",
        "ㄩ": "yv", "ㄩㄝ": "yveh", "ㄩㄢ": "yvan", "ㄩㄣ": "yvn", "ㄩㄥ": "yung",
    }
    if not i:
        return [finals[f]] if not m else [alone[m + f]]
    if not m and not f:
        return [{"ㄓ": "chih", "ㄔ": "ch'ih", "ㄕ": "shih", "ㄖ": "jih", "ㄗ": "tzu", "ㄘ": "tz'u", "ㄙ": "ssu"}[i]]
    final = finals[m + f]
    if not m and f == "ㄜ" and i in "ㄍㄎㄏ":
        final = "o"
    if m + f == "ㄨㄛ" and i not in "ㄍㄎㄏㄕ":
        final = "o"
    if m + f == "ㄨㄥ" and i in LABIAL:
        final = "eng"
    if m + f == "ㄨㄟ" and i in "ㄍㄎ":
        final = "uei"
    return [initial[i] + final]


def gwoyeu(syllable):
    """國語羅馬字: the spelling carries the tone. Its four spellings, tone 1 first, which also
    stands for the syllable in any tone, as the other systems' spellings do."""
    i, m, f = split(syllable)
    initial = initials("b p m f d t n l g k h j ch sh j ch sh r tz ts s")
    if f == "ㄝ" and not m:
        return None  # è has no ASCII spelling of its own
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "au", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "el",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄝ": "ie", "ㄧㄞ": "iai", "ㄧㄠ": "iau", "ㄧㄡ": "iou", "ㄧㄢ": "ian",
        "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "uo", "ㄨㄞ": "uai", "ㄨㄟ": "uei", "ㄨㄢ": "uan", "ㄨㄣ": "uen", "ㄨㄤ": "uang",
        "ㄨㄥ": "ong",
        "ㄩ": "iu", "ㄩㄝ": "iue", "ㄩㄢ": "iuan", "ㄩㄣ": "iun", "ㄩㄥ": "iong",
    }
    final = "y" if i and not m and not f else finals[m + f]
    if not i and m + f == "ㄨㄥ":
        final = "ueng"
    if i and i in LABIAL and m + f == "ㄨㄥ":
        final = "eng"
    sonorant = bool(i) and i in "ㄇㄋㄌㄖ"
    sole = final in ("i", "in", "ing", "u", "iu", "y")  # the medial is the only vowel
    glide = {"i": "y", "u": "w"}

    def second():
        if final[0] in "iu":
            if final == "iu":
                return "yu"
            if final in ("i", "u"):
                return glide[final] + final
            if final in ("in", "ing"):
                return "y" + final[1:]
            if final.startswith("iu"):
                return "y" + final[1:]  # iue, iuan, iun as yue, yuan, yun
            return glide[final[0]] + final[1:]
        # r after the vowels, before n, ng or l: ar, air, aur, arn, arng, erl, jyr
        for coda in ("ng", "n", "l"):
            if final.endswith(coda):
                return final[: -len(coda)] + "r" + coda
        return final + "r"

    def third():
        if final in ("i", "u", "y") or (final[0] in "aoe" and len(final) == 1):
            return final + final
        if final in ("in", "ing"):
            return "i" + final
        if final == "iu":
            return "eu"
        if final == "ie":
            return "iee"
        if final == "uo":
            return "uoo"
        if final == "ueng":
            return "woeng"
        if final[0] == "i" and final.startswith("iu"):
            return "e" + final[1:]  # iue, iuan, iun, iong: eue, euan, eun
        if final[0] == "i" and len(final) > 1:
            return "e" + final[1:]  # ia, iau, iou, ian, iang
        if final[0] == "u" and len(final) > 1:
            return "o" + final[1:]  # ua, uai, uei, uan, uen, uang
        if final in ("ai", "au"):
            return final[0] + {"i": "e", "u": "o"}[final[1]]
        # ei, ou, an, en, ang, eng, ong, el: the main vowel doubled
        return final[0] + final

    def fourth():
        for end, toned in (("ng", "nq"), ("n", "nn"), ("l", "ll")):
            if final.endswith(end):
                return final[: -len(end)] + toned
        if len(final) > 1 and final[-1] in "iu" and final[-2] in "aoeu" and final not in ("iu",):
            return final[:-1] + glide[final[-1]]  # ay, aw, ey, ow, iaw, iow, uay, uey
        return final + "h"

    def zero(spelling, tone):
        # With no initial, tones 3 and 4 write a medial as y or w: before a vowel left as it is
        # (yii, yinn), before one it became (yea, woa), or in its place (yee, woo, yuh).
        if i or tone < 3 or spelling[0] not in "iueo" or final[0] not in "iu":
            return spelling
        if final in ("i", "u", "in", "ing") or spelling[0] in "eo":
            return ("y" if final[0] == "i" else "w") + spelling
        return ("y" if spelling[0] == "i" else "w") + spelling[1:]

    spellings = [final, second(), third(), fourth()]
    spellings = [zero(spelling, tone + 1) for tone, spelling in enumerate(spellings)]
    if sonorant:
        spellings[0], spellings[1] = "h" + final, final  # mha, ma: a sonorant's first tone takes h
    prefix = initial.get(i, "")
    return ["|".join(prefix + spelling for spelling in spellings)]


def latinxua(syllable):
    """拉丁化新文字, Beifangxua: ㄏ is x, ㄐㄑㄒ are g k x or z c s, ㄩ is y, and ㄓ to ㄙ alone are
    their initials. Mid-word forms with j and w are taken as well."""
    i, m, f = split(syllable)
    initial = {"ㄅ": "b", "ㄆ": "p", "ㄇ": "m", "ㄈ": "f", "ㄉ": "d", "ㄊ": "t", "ㄋ": "n", "ㄌ": "l", "ㄍ": "g", "ㄎ": "k",
               "ㄏ": "x", "ㄓ": "zh", "ㄔ": "ch", "ㄕ": "sh", "ㄖ": "rh", "ㄗ": "z", "ㄘ": "c", "ㄙ": "s"}
    palatal = {"ㄐ": ("g", "z"), "ㄑ": ("k", "c"), "ㄒ": ("x", "s")}
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "e", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "ao", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "r",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄝ": "ie", "ㄧㄞ": "iai", "ㄧㄠ": "iao", "ㄧㄡ": "iu", "ㄧㄢ": "ian",
        "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "uo", "ㄨㄞ": "uai", "ㄨㄟ": "ui", "ㄨㄢ": "uan", "ㄨㄣ": "un", "ㄨㄤ": "uang",
        "ㄨㄥ": "ung",
        "ㄩ": "y", "ㄩㄝ": "ye", "ㄩㄢ": "yan", "ㄩㄣ": "yn", "ㄩㄥ": "yng",
    }
    if m + f == "ㄝ":
        return None
    if not i:
        final = finals[m + f]
        if m == "ㄨ" and f:
            return ["w" + final[1:]]  # wa, wo, wei, wen, weng
        found = [final]
        if m == "ㄧ":
            found.append("j" + final if final in ("i", "in", "ing") else "j" + final[1:])
        elif m == "ㄨ":
            found.append("wu")
        elif m == "ㄩ":
            found.append("j" + final)
        if m + f == "ㄧㄡ":
            found += ["iou", "jou"]
        return found
    if not m and not f:
        return [initial[i]]  # zh, z: the vowel is not written
    final = finals[m + f]
    if i in LABIAL and m + f == "ㄨㄥ":
        final = "eng"
    if i in "ㄍㄎㄏ" and final == "e":
        final = "o"  # gogo for 哥哥
    if i in PALATAL:
        tuan, jian = palatal[i]
        if final.startswith("ye") and tuan in "gkx":
            return [tuan + "yo", jian + "ye"]  # xyosheng for 學生
        return [tuan + final, jian + final]
    return [initial[i] + final]


def efeo(syllable):
    """法國遠東學院 (EFEO): ' marks aspiration as in 威妥瑪, ㄐㄑㄒ are k k' h or ts ts' s, and ö is
    typed oe or e."""
    i, m, f = split(syllable)
    initial = {"ㄅ": "p", "ㄆ": "p'", "ㄇ": "m", "ㄈ": "f", "ㄉ": "t", "ㄊ": "t'", "ㄋ": "n", "ㄌ": "l", "ㄍ": "k",
               "ㄎ": "k'", "ㄏ": "h", "ㄓ": "tch", "ㄔ": "tch'", "ㄕ": "ch", "ㄖ": "j", "ㄗ": "ts", "ㄘ": "ts'", "ㄙ": "s"}
    palatal = {"ㄐ": ("k", "ts"), "ㄑ": ("k'", "ts'"), "ㄒ": ("h", "s")}
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "oe,e", "ㄞ": "ai", "ㄟ": "ei", "ㄠ": "ao", "ㄡ": "eou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "eul",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄝ": "ie", "ㄧㄞ": "iai", "ㄧㄠ": "iao", "ㄧㄡ": "ieou", "ㄧㄢ": "ien",
        "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "ou", "ㄨㄚ": "oua", "ㄨㄛ": "ouo", "ㄨㄞ": "ouai", "ㄨㄟ": "ouei", "ㄨㄢ": "ouan", "ㄨㄣ": "ouen",
        "ㄨㄤ": "ouang", "ㄨㄥ": "ong",
        "ㄩ": "iu", "ㄩㄝ": "iue", "ㄩㄢ": "iuan", "ㄩㄣ": "iun", "ㄩㄥ": "iong",
    }
    alone = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "ngo,o", "ㄞ": "ngai,ai", "ㄟ": "ei", "ㄠ": "ngao,ao", "ㄡ": "ngeou,eou", "ㄢ": "ngan,an",
        "ㄣ": "ngen,en", "ㄤ": "ngang,ang", "ㄥ": "ngeng,eng", "ㄦ": "eul",
        "ㄧ": "yi", "ㄧㄚ": "ya", "ㄧㄛ": "yo", "ㄧㄝ": "ye", "ㄧㄞ": "yai", "ㄧㄠ": "yao", "ㄧㄡ": "yeou", "ㄧㄢ": "yen",
        "ㄧㄣ": "yin", "ㄧㄤ": "yang", "ㄧㄥ": "ying",
        "ㄨ": "wou", "ㄨㄚ": "wa", "ㄨㄛ": "wo", "ㄨㄞ": "wai", "ㄨㄟ": "wei", "ㄨㄢ": "wan", "ㄨㄣ": "wen", "ㄨㄤ": "wang",
        "ㄨㄥ": "weng",
        "ㄩ": "yu", "ㄩㄝ": "yue", "ㄩㄢ": "yuan", "ㄩㄣ": "yun", "ㄩㄥ": "yong",
    }
    if m + f == "ㄝ":
        return None
    if not i:
        return alone[m + f].split(",")
    if not m and not f:
        return [{"ㄓ": "tche", "ㄔ": "tch'e", "ㄕ": "che", "ㄖ": "je", "ㄗ": "tseu", "ㄘ": "ts'eu", "ㄙ": "sseu"}[i]]
    final = finals[m + f].split(",")
    if i in LABIAL and m + f == "ㄨㄥ":
        final = ["eng"]
    if m + f == "ㄨㄛ" and i in "ㄉㄊㄋㄗㄘㄙㄖ":
        final = ["o", "ouo"]  # to, ts'o
    if m + f == "ㄨㄣ" and i in "ㄉㄊㄋㄌㄗㄘㄙㄖ":
        final = ["ouen", "oun"]  # loun
    if i == "ㄌ" and m + f in ("ㄧㄚ", "ㄧㄤ"):
        final = [final[0], "e" + final[0][1:]]  # leang
    if i == "ㄋ" and m + f == "ㄩㄝ":
        final = ["iue", "io"]
    starts = palatal[i] if i in PALATAL else (initial[i],)
    return [start + ending for start in starts for ending in final]


def lessing(syllable):
    """Lessing-Othmer: German spellings (dsch, tsch, sch, dj, tj, hs), with ä ö ü typed ae oe ue and
    ë ï as e i."""
    i, m, f = split(syllable)
    initial = initials("b p m f d t n l g k h dj tj hs dsch tsch sch j ds ts s")
    finals = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "oe", "ㄞ": "ai", "ㄟ": "e", "ㄠ": "au", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en",
        "ㄤ": "ang", "ㄥ": "eng", "ㄦ": "oerl",
        "ㄧ": "i", "ㄧㄚ": "ia", "ㄧㄛ": "io", "ㄧㄝ": "iae", "ㄧㄞ": "iai", "ㄧㄠ": "iau", "ㄧㄡ": "iu", "ㄧㄢ": "iaen",
        "ㄧㄣ": "in", "ㄧㄤ": "iang", "ㄧㄥ": "ing",
        "ㄨ": "u", "ㄨㄚ": "ua", "ㄨㄛ": "o", "ㄨㄞ": "uai", "ㄨㄟ": "ui", "ㄨㄢ": "uan", "ㄨㄣ": "un", "ㄨㄤ": "uang",
        "ㄨㄥ": "ung",
        "ㄩ": "ue", "ㄩㄝ": "ueae", "ㄩㄢ": "uean", "ㄩㄣ": "uen", "ㄩㄥ": "iung",
    }
    alone = {
        "ㄚ": "a", "ㄛ": "o", "ㄜ": "o", "ㄞ": "ai", "ㄟ": "e", "ㄠ": "au", "ㄡ": "ou", "ㄢ": "an", "ㄣ": "en", "ㄤ": "ang",
        "ㄥ": "eng", "ㄦ": "oerl",
        "ㄧ": "i", "ㄧㄚ": "ya", "ㄧㄛ": "yo", "ㄧㄝ": "yae", "ㄧㄞ": "yai", "ㄧㄠ": "yau", "ㄧㄡ": "yu", "ㄧㄢ": "yaen,yen",
        "ㄧㄣ": "yin", "ㄧㄤ": "yang", "ㄧㄥ": "ying",
        "ㄨ": "wu", "ㄨㄚ": "wa", "ㄨㄛ": "wo", "ㄨㄞ": "wai", "ㄨㄟ": "we,wei", "ㄨㄢ": "wan", "ㄨㄣ": "wen", "ㄨㄤ": "wang",
        "ㄨㄥ": "weng",
        "ㄩ": "yue", "ㄩㄝ": "yueae", "ㄩㄢ": "yuean", "ㄩㄣ": "yuen", "ㄩㄥ": "yung",
    }
    if m + f == "ㄝ":
        return None
    if not i:
        return alone[m + f].split(",")
    if not m and not f:
        return [initial[i] + "i"]  # dschï, sï
    final = finals[m + f]
    if i in LABIAL and m + f == "ㄨㄥ":
        final = "eng"
    if m + f == "ㄨㄛ" and i in "ㄍㄎㄏ":
        final = "uo"
    found = [initial[i] + final]
    if m + f == "ㄨㄟ":
        found.append(initial[i] + "ue")  # kue, dsue: no ü follows these initials
    if i == "ㄏ" and m + f == "ㄜ":
        found.append("ho")
    return found


def postal(syllable):
    """郵政式: the place names' spellings, which mark no aspiration and no ü, so a spelling may stand
    for several syllables (king for ㄐㄧㄥ and ㄑㄧㄥ, as in Peking and Chungking). Built on 威妥瑪
    with the Nanking syllabary's differences: ㄐㄑㄒ as k or ts and h, hs or s before i and ü,
    w after ㄍㄎㄏ and ㄓㄔㄕ (Kwangtung, Szechwan), ow for ㄡ (Hangchow, Hankow), and sze for ㄙ."""
    i, m, f = split(syllable)
    found = []
    for spelling in wade_giles(syllable):
        plain = spelling.replace("'", "").replace("v", "u")
        found.append(plain)
        if i and i in "ㄐㄑ" and m and m in "ㄧㄩ":
            found += ["k" + plain[2:], "ts" + plain[2:]]  # chi as ki or tsi
        if i == "ㄒ" and m and m in "ㄧㄩ":
            found += ["h" + plain[2:], "s" + plain[2:]]  # hsi as hi or si
        if m == "ㄨ" and f in ("ㄚ", "ㄞ", "ㄟ", "ㄢ", "ㄤ") and i and i in "ㄍㄎㄏㄓㄔㄕ":
            found.append(plain.replace("u", "w", 1))  # kwang, hwei, chwan
        if f == "ㄡ" and not m and i:
            found.append(plain[:-1] + "w")  # chow, kow
    if syllable == "ㄙ":
        found.append("sze")
    if syllable in ("ㄗ", "ㄘ"):
        found.append("tze")
    if syllable == "ㄙㄨ":
        found.append("soo")
    if not i and f in ("ㄢ", "ㄞ", "ㄠ", "ㄡ") and not m:
        found.append("ng" + found[0])  # ngan
    return list(dict.fromkeys(found))


# 雙拼: two keys a syllable, the initial's and the final's, built on 漢語拼音. Each scheme: its keys
# for zh ch sh, each final's key (ü as v), and how a syllable with no initial (a o e …) is typed.
SHUANGPIN = {
    "微軟": ("v i u", "iu q ia w ua w e e er r uan r van r ue t ve t,v uai y v y u u i i o o uo o un p vn p a a iong s "
                      "ong s iang d uang d en f eng g ang h an j ao k ai l ing ; ei z ie x iao c ui v ou b in n ian m", "o"),
    "搜狗": ("v i u", "iu q ia w ua w e e er r uan r van r ue t ve t uai y v y u u i i o o uo o un p vn p a a iong s "
                      "ong s iang d uang d en f eng g ang h an j ao k ai l ing ; ei z ie x iao c ui v ou b in n ian m", "o"),
    "小鶴": ("v i u", "iu q ei w uan r van r ue t ve t un y vn y u u i i uo o o o ie p a a iong s ong s ai d en f eng g "
                      "ang h an j ing k uai k iang l uang l ou z ia x ua x ao c ui v v v in b iao n ian m e e er er", "double"),
    "自然碼": ("v i u", "iu q ia w ua w uan r van r ue t ve t ing y uai y u u i i uo o o o un p vn p a a iong s ong s "
                       "iang d uang d en f eng g ang h an j ao k ai l ei z ie x iao c ui v v v ou b in n ian m e e er er", "double"),
    "紫光": ("u a i", "ao q en w e e an r eng t in y uai y u u i i o o uo o ai p a a ang s ie d ian f iang g uang g "
                      "iong h ong h er j iu j ei k uan l van l ing ; ou z ia x ua x v v iao b ue n ve n ui n un m vn m", "o"),
    "智能ABC": ("a e v", "ei q ian w er r iu r iang t uang t ing y u u i i o o uo o uan p van p a a iong s ong s ia d ua d "
                        "en f eng g ang h an j ao k ai l iao z ie x in c uai c v v ou b un n vn n ue m ve m ui m e e", "o"),
    "拼音加加": ("v u i", "iu n ia b ua b er q ing q uan c van c ue x ve x uai x uo o o o un z vn z iong y ong y iang h "
                         "uang h en r eng t ang g ian j an f iao k ao d ai s ei w ie m ui v v v ou p in l a a e e u u i i",
                 "first"),
    "國標": ("v i u", "ia q ua q uan w van w e e en r ie t iu y uai y u u i i o o uo o ou p a a iong s ong s ian d an f "
                      "ang g eng h ing j ai k er l in l un z vn z ue x ve x ao c v v ui v ei b iang n uang n iao m", "a"),
}


def shuangpin(scheme):
    retroflex, keys, zero = SHUANGPIN[scheme]
    zh, ch, sh = retroflex.split()
    pairs = keys.split()
    final_keys = {}
    for final, key in zip(pairs[::2], pairs[1::2]):
        final_keys[final] = key.split(",")

    def spell(syllable):
        found = []
        for pinyin in hanyu(syllable):
            if pinyin == "eh":
                return None  # ê
            for prefix, key in (("zh", zh), ("ch", ch), ("sh", sh)):
                if pinyin.startswith(prefix):
                    head, rest = key, pinyin[2:]
                    break
            else:
                if pinyin[0] in "aoe":
                    head, rest = "", pinyin
                else:
                    head, rest = pinyin[0], pinyin[1:]
            if head and head in "jqxy" and rest.startswith("u"):
                rests = [rest, "v" + rest[1:]]  # ju for jü: the u key, or the ü key as RIME takes it
            else:
                rests = [rest]
            for rest in rests:
                if head:
                    if rest == "i" and head in (zh, ch, sh, "r", "z", "c", "s"):
                        found += [head + k for k in final_keys["i"]]
                        continue
                    found += [head + k for k in final_keys.get(rest, [])]
                    continue
                # no initial: a o e and the finals that begin with them
                if zero == "o":
                    found += ["o" + k for k in final_keys[rest]]
                    if scheme == "微軟" and rest[0] in "ae":
                        found += [rest[0] + k for k in final_keys[rest]]  # aa, al, ee as RIME also takes them
                elif zero == "a":
                    found += ["a" + k for k in final_keys[rest]]
                elif zero == "first":
                    found += [rest[0] + k for k in final_keys[rest]] + ["o" + k for k in final_keys[rest]]
                else:  # double: aa ee oo, two letters as they are, ang and eng by their key
                    if len(rest) == 1:
                        found.append(rest + rest)
                    elif len(rest) == 2:
                        found.append(rest)
                        if rest != "er":
                            found += [rest[0] + k for k in final_keys[rest]]
                    else:
                        found += [rest[0] + k for k in final_keys[rest]]
        return list(dict.fromkeys(found))

    spell.initials = dict(HANYU_INITIALS, ㄓ=zh, ㄔ=ch, ㄕ=sh)
    return spell


# Romanization's order after kNone: the label each has in the settings, its spellings, its initials.
SYSTEMS = [
    ("漢語拼音", hanyu, HANYU_INITIALS),
    ("注音二式", secondary, SECONDARY_INITIALS),
    ("耶魯拼音", yale, YALE_INITIALS),
    ("華羅拼音", lambda s: universal(s, hualuo=True), HUALUO_INITIALS),
    ("通用拼音", universal, UNIVERSAL_INITIALS),
    ("威妥瑪拼音", wade_giles, WADE_GILES_INITIALS),
    ("國語羅馬字", gwoyeu, initials("b p m f d t n l g k h j ch sh j ch sh r tz ts s")),
    ("拉丁化新文字", latinxua, initials("b p m f d t n l g k x g,z k,c x,s zh ch sh rh z c s")),
    ("郵政式拼音", postal, initials("p p m f t t n l k k h k,ts,ch k,ts,ch hs,h,s ch ch sh j ts,tz ts,tz s")),
    ("法式拼音", efeo, initials("p p' m f t t' n l k k' h k,ts k',ts' h,s tch tch' ch j ts ts' s")),
    ("德式拼音", lessing, initials("b p m f d t n l g k h dj tj hs dsch tsch sch j ds ts s")),
] + [(scheme + "雙拼", shuangpin(scheme), None) for scheme in SHUANGPIN]


def syllables(data):
    found = set()
    for line in open(data, encoding="utf-8"):
        fields = line.split()
        if len(fields) < 2 or fields[0][0] in "_#":
            continue
        for reading in fields[0].split("-"):
            base = reading.rstrip("ˊˇˋ˙")
            # A lone initial is no syllable but for ㄓ to ㄙ (之, 資); ㄧㄜ spells as ㄧㄝ does, which has its words.
            if base and all("ㄅ" <= c <= "ㄩ" for c in base) and (base not in INITIALS or base in RETROFLEX + SIBILANT) and base != "ㄧㄜ":
                found.add(base)
    return sorted(found)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    columns = [initial or spell.initials for _, spell, initial in SYSTEMS]
    rows = ["*" + i + " " + " ".join(column[i] for column in columns) for i in INITIALS]
    for syllable in syllables(sys.argv[1]):
        cells = []
        for _, spell, _ in SYSTEMS:
            found = spell(syllable)
            cells.append(",".join(found) if found else "-")
        rows.append(syllable + " " + " ".join(cells))
    with open(sys.argv[2], "w", encoding="utf-8") as out:
        out.write("// Generated by tools/romanization/generate.py. Each line: a syllable, or * and an initial, then its\n")
        out.write("// spellings in " + ", ".join(name for name, _, _ in SYSTEMS) + " (Romanization's order):\n")
        out.write("// alternatives split by commas, - for none, and | between 國語羅馬字's spellings of tones 1 to 4.\n")
        out.write('R"(' + "\n".join(rows) + '\n)"\n')


if __name__ == "__main__":
    main()
