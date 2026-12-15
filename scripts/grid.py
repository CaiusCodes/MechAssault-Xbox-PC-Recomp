# developers' tests: a few screenshots side by side, half size, for a quick look
import sys
from PIL import Image
out, files = sys.argv[1], sys.argv[2:]
ims = [Image.open(f) for f in files]
w, h = ims[0].size
cols = 2 if len(ims) > 1 else 1
rows = (len(ims) + cols - 1) // cols
g = Image.new("RGB", (w * cols, h * rows))
for i, im in enumerate(ims):
    g.paste(im.resize((w, h)), ((i % cols) * w, (i // cols) * h))
scale = min(1.0, 1600 / g.size[0])
g.resize((int(g.size[0] * scale), int(g.size[1] * scale))).save(out)
