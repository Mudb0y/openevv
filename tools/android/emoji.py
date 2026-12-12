#!/usr/bin/env python3
"""What the Android voice calls each emoji, in every language it speaks.

NVDA names an emoji before the engine sees the text, and so does Speech
Dispatcher where it is asked to; Android hands a voice the character itself.
So the Android voice names them, and what it calls them is what those two
do: the short names in Unicode's CLDR, which has them in every language here.

This writes `android/app/src/main/assets/emoji/<locale>.txt`, one file a
language and one emoji a line: its code points, as Unicode's own emoji-test.txt
writes them, a tab, and the name. `Emoji.kt` is what reads them.

Two things about the code points. The emoji presentation selector, U+FE0F, is
left out of them, because half of what sends an emoji leaves it out too and the
reader steps over it. And where it is there it is wanted: that is an emoji
whose character is ordinary text without the selector, and those are

  - punctuation, an arrow, or a geometric shape, which text uses as bullets and
    pointers -- a list whose every line began "black small square" would be
    worse than one that did not say so; and
  - what the Windows Western set has, which is the copyright, registered and
    trade mark signs, and which the engine reads for itself.

Every other character Unicode calls an emoji is named with the selector or
without, strictly right or not, since the engine has no other way to say it and
a heart out of a messaging app is as likely to come without as with.

The names come from a checkout of Unicode's CLDR, or any directory with its
`LICENSE` and `common/annotations` and `common/annotationsDerived` in it, and
the list of emoji from the emoji-test.txt of the same year:

    git clone --depth 1 -b release-49 https://github.com/unicode-org/cldr
    curl -O https://www.unicode.org/Public/18.0.0/emoji/emoji-test.txt
    tools/android/emoji.py cldr emoji-test.txt

Their licence goes out beside the names, since it has to travel with them.

usage: tools/android/emoji.py <cldr> <emoji-test.txt>
"""

import os
import re
import shutil
import sys
import unicodedata
import xml.etree.ElementTree as ElementTree

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                os.pardir))
import evv  # noqa: E402

OUT = os.path.join(evv.ROOT, "android", "app", "src", "main", "assets",
                   "emoji")

SELECTOR = "️"

# What CLDR writes for a name that is whatever the language's parent has.
INHERITED = "↑↑↑"

# Each language under the name Eci.kt gives it, and the CLDR locales to ask in
# turn. CLDR's Portuguese is Brazil's, and its Mexican Spanish stands on the
# Spanish of Latin America rather than on Spain's.
LOCALES = {
    "eng-USA": ["en"],
    "eng-GBR": ["en_GB", "en_001", "en"],
    "spa-ESP": ["es"],
    "spa-MEX": ["es_MX", "es_419", "es"],
    "fra-FRA": ["fr"],
    "fra-CAN": ["fr_CA", "fr"],
    "deu-DEU": ["de"],
    "ita-ITA": ["it"],
    "por-BRA": ["pt"],
    "jpn-JPN": ["ja"],
    "fin-FIN": ["fi"],
    "pol-POL": ["pl"],
}

HEAD = """\
# What the Android voice calls each emoji in %s: code points, a tab, a name.
# Written by tools/android/emoji.py out of Unicode %s and %s.
# Copyright (c) 1991-2026 Unicode, Inc. SPDX-License-Identifier: Unicode-3.0
# The licence is in LICENSE beside this file.
"""


def emoji(path):
    """The version of the list, and every emoji in it fully spelled."""
    version = None
    out = []
    for line in open(path, encoding="utf-8"):
        said = re.match(r"# Version: (\S+)", line)
        if said:
            version = said.group(1)
        body = line.split("#")[0].strip()
        if not body:
            continue
        points, status = (part.strip() for part in body.split(";"))
        # The others are these with a selector left out.
        if status in ("fully-qualified", "component"):
            out.append("".join(chr(int(p, 16)) for p in points.split()))
    if version is None or not out:
        raise SystemExit("emoji: %s is not an emoji-test.txt" % path)
    return version, out


def names(cldr, locale):
    """One locale's own names, by emoji without its selectors. The derived
    ones, which CLDR builds for skin tones, families and flags, are in a
    directory of their own."""
    out = {}
    for where in ("annotationsDerived", "annotations"):
        path = os.path.join(cldr, "common", where, locale + ".xml")
        if not os.path.exists(path):
            continue
        for one in ElementTree.parse(path).iter("annotation"):
            if one.get("type") == "tts" and one.text != INHERITED:
                out[one.get("cp").replace(SELECTOR, "")] = one.text
    if not out:
        raise SystemExit("emoji: no names for %s in %s" % (locale, cldr))
    return out


def text_without(char):
    """Whether a character is ordinary text unless the selector follows it."""
    if unicodedata.category(char).startswith("P"):
        return True
    if "ARROW" in unicodedata.name(char) or 0x25a0 <= ord(char) <= 0x25ff:
        return True
    try:
        char.encode("cp1252")
    except UnicodeEncodeError:
        return False
    return True


def key(one):
    """An emoji as the file spells it."""
    bare = one.replace(SELECTOR, "")
    return one if len(bare) == 1 and bare != one and text_without(bare) \
        else bare


def main(argv):
    if len(argv) != 2:
        print(__doc__.strip())
        return 2
    cldr, test = argv
    version, every = emoji(test)
    release = re.search(
        r'cldrVersion CDATA #FIXED "([^"]+)"',
        open(os.path.join(cldr, "common", "dtd", "ldml.dtd"),
             encoding="utf-8").read())
    if release is None:
        raise SystemExit("emoji: %s does not say which CLDR it is" % cldr)

    os.makedirs(OUT, exist_ok=True)
    for tag, locales in LOCALES.items():
        asked = [names(cldr, locale) for locale in locales]
        lines = []
        for one in every:
            bare = one.replace(SELECTOR, "")
            name = next((n[bare] for n in asked if bare in n), None)
            if name is None:
                raise SystemExit("emoji: %s has no name for %s" % (
                    tag, " ".join("%04X" % ord(c) for c in one)))
            # French sets a colon off with a space that does not break, and
            # nothing here is ever broken.
            lines.append("%s\t%s\n" % (
                " ".join("%04X" % ord(c) for c in key(one)),
                " ".join(name.split())))
        with open(os.path.join(OUT, tag + ".txt"), "w", encoding="utf-8",
                  newline="\n") as f:
            f.write(HEAD % (tag, "CLDR " + release.group(1),
                            "Emoji " + version))
            f.writelines(lines)
        print("%s: %d emoji" % (tag, len(lines)))
    shutil.copyfile(os.path.join(cldr, "LICENSE"),
                    os.path.join(OUT, "LICENSE"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
