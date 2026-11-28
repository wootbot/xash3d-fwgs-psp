#!/usr/bin/env python3
# The menu's TrueType fonts (mainui's stb_truetype backend keeps each one whole in
# memory to draw glyphs as they're needed: 570 KB of the PSP's session heap), cut
# down to the glyphs the game shows. The PSP's extras.pk3 takes them from
# scripts/psp/extras (3rdparty/extras/wscript). Needs fontTools:
#   python3 scripts/psp/subset_fonts.py
# Fira Sans: SIL OFL 1.1 without a Reserved Font Name; Tahoma: Wine's, LGPL 2.1. The
# originals are in 3rdparty/extras/xash-extras/gfx/fonts.
import os
from fontTools import subset

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
SRC = os.path.join(ROOT, '3rdparty', 'extras', 'xash-extras', 'gfx', 'fonts')
DST = os.path.join(ROOT, 'scripts', 'psp', 'extras', 'gfx', 'fonts')

UNICODES = [
	(0x0020, 0x007e),	# ASCII
	(0x00a0, 0x00ff),	# Latin-1 (cp1252)
	(0x0100, 0x017f),	# Latin Extended-A (player and server names)
	(0x0152, 0x0153), (0x0160, 0x0161), (0x0178, 0x0178), (0x017d, 0x017e), (0x0192, 0x0192),
	(0x02c6, 0x02c6), (0x02dc, 0x02dc),	# the rest of cp1252
	(0x0400, 0x045f), (0x0490, 0x0491),	# Cyrillic (cp1251, the Russian menu)
	(0x2013, 0x2014), (0x2018, 0x201e), (0x2020, 0x2022), (0x2026, 0x2026), (0x2030, 0x2030),
	(0x2039, 0x203a), (0x20ac, 0x20ac), (0x2116, 0x2116), (0x2122, 0x2122),
	(0xfffd, 0xfffd),	# the replacement character
]

def main():
	os.makedirs(DST, exist_ok=True)
	options = subset.Options()
	options.hinting = False	# stb_truetype doesn't hint
	options.layout_features = ['kern']
	options.name_IDs = ['*']
	options.notdef_outline = True

	unicodes = [u for lo, hi in UNICODES for u in range(lo, hi + 1)]

	for name in ('FiraSans-Regular.ttf', 'tahoma.ttf'):
		font = subset.load_font(os.path.join(SRC, name), options)
		sub = subset.Subsetter(options)
		sub.populate(unicodes=unicodes)
		sub.subset(font)
		out = os.path.join(DST, name)
		subset.save_font(font, out, options)
		print('%s: %d -> %d bytes' % (name, os.path.getsize(os.path.join(SRC, name)), os.path.getsize(out)))

if __name__ == '__main__':
	main()
