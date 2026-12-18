#!/usr/bin/env python3
"""Contact sheet of a run's frames (needs Pillow): sheet.py <outdir> [cols=4] [skip-first=0]
Writes <outdir>/sheet.png; frames are sorted by frame number and halved."""
import glob, sys
from PIL import Image
d = sys.argv[1]; cols = int(sys.argv[2]) if len(sys.argv) > 2 else 4; skip = int(sys.argv[3]) if len(sys.argv) > 3 else 0
fs = sorted(glob.glob(d + '/f_*.bmp'), key=lambda f: int(f.rsplit('_', 1)[1].split('.')[0]))[skip:]
ims = [Image.open(f).convert('RGB') for f in fs]
w, h = ims[0].size; rows = (len(ims) + cols - 1) // cols
sh = Image.new('RGB', (cols * w // 2, rows * h // 2))
for i, im in enumerate(ims): sh.paste(im.resize((w // 2, h // 2)), ((i % cols) * w // 2, (i // cols) * h // 2))
sh.save(d + '/sheet.png'); print(d + '/sheet.png', len(ims), 'frames')
