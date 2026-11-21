"""List non-ASCII, non-CJK characters in src/ that Microsoft YaHei UI lacks (would trigger font fallback)."""
import glob
import os
import unicodedata

from fontTools.ttLib import TTCollection

cmap = TTCollection(r"C:\Windows\Fonts\msyh.ttc").fonts[1].getBestCmap()
src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")
seen = {}
for p in glob.glob(os.path.join(src, "*.*")):
    with open(p, encoding="utf-8") as f:
        for ln, line in enumerate(f, 1):
            for ch in line:
                o = ord(ch)
                if o > 0x7F and not (0x4E00 <= o <= 0x9FFF) and o not in cmap:
                    seen.setdefault(ch, []).append(f"{os.path.basename(p)}:{ln}")
for ch, locs in seen.items():
    print(hex(ord(ch)), unicodedata.name(ch, "?"), locs[:8])
