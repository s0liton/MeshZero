#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Makes assets/fonts/NotoSansKR-Hangul.ttf from the variable Noto Sans KR.

    pip install fonttools
    curl -LO 'https://raw.githubusercontent.com/google/fonts/main/ofl/notosanskr/NotoSansKR%5Bwght%5D.ttf'
    python3 tools/gen_hangul_font.py 'NotoSansKR[wght].ttf' assets/fonts/NotoSansKR-Hangul.ttf

The result is a fixed-weight copy (weight 500, to sit next to Montserrat
Medium) that keeps only what Korean text needs: the 11,172 Hangul syllables
and the compatibility jamo people type on their own. The renderer does no text
shaping, so the layout tables and hinting are dropped as well.
"""
import sys

from fontTools.subset import Options, Subsetter
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

WEIGHT = 500
RANGES = [
    (0xAC00, 0xD7A3),  # Hangul syllables
    (0x3131, 0x318E),  # Hangul compatibility jamo
]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    source, target = sys.argv[1], sys.argv[2]

    font = TTFont(source)
    font = instantiateVariableFont(font, {"wght": WEIGHT}, updateFontNames=True)

    options = Options()
    options.layout_features = []
    options.hinting = False
    options.name_IDs = ["*"]
    options.notdef_outline = True
    options.drop_tables += ["BASE", "STAT", "GSUB", "GPOS", "vhea", "vmtx", "VORG", "DSIG"]
    subsetter = Subsetter(options)
    subsetter.populate(unicodes=[cp for first, last in RANGES for cp in range(first, last + 1)])
    subsetter.subset(font)

    font.save(target)
    wanted = sum(last - first + 1 for first, last in RANGES)
    have = len(TTFont(target).getBestCmap())
    print(f"{target}: {have} of {wanted} characters")
    if have != wanted:
        sys.exit("the source font lacks some of the characters")


if __name__ == "__main__":
    main()
