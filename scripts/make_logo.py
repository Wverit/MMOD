"""Cuts MMOD's logo design into the app's icon and images (needs Pillow).

Usage: python scripts/make_logo.py <design.png> <out dir>
Then copy mmod.ico, mmod-icon.png and mmod-logo.png to app/resources/, and mmod-logo.png to
docs/images/. The design is the M mark above the word MMOD, light on black."""
import os, sys
from PIL import Image, ImageDraw, ImageFilter

src = Image.open(sys.argv[1]).convert('RGB')
out = sys.argv[2]
os.makedirs(out, exist_ok=True)
w, h = src.size
gray = src.convert('L')

# Rows/columns with logo pixels (the background is near-black).
def bounds(img, threshold=40):
    px = img.load()
    xs, ys = [], []
    for y in range(0, img.size[1]):
        for x in range(0, img.size[0], 2):
            if px[x, y] > threshold:
                xs.append(x); ys.append(y)
    return min(xs), min(ys), max(xs), max(ys)

x0, y0, x1, y1 = bounds(gray)
print('logo bounds', x0, y0, x1, y1)
# The mark is above the word: find the gap between them (an empty band of rows).
px = gray.load()
rows = [any(px[x, y] > 40 for x in range(x0, x1 + 1, 2)) for y in range(y0, y1 + 1)]
gap = None
for i in range(len(rows)):
    if not rows[i] and i > 50:
        gap = y0 + i
        break
print('gap at', gap)
mark_box = bounds(gray.crop((0, y0, w, gap)))
mx0, my0, mx1, my1 = mark_box[0], y0 + mark_box[1], mark_box[2], y0 + mark_box[3]
print('mark', mx0, my0, mx1, my1)

# The whole logo, with some black around it.
pad = 60
logo = src.crop((x0 - pad, y0 - pad, x1 + pad, y1 + pad))
logo.save(os.path.join(out, 'mmod-logo.png'), optimize=True)

# The mark alone, square, on black.
mark = src.crop((mx0, my0, mx1 + 1, my1 + 1))

def icon(size):
    """The mark on a black rounded square, `size` pixels."""
    scale = 4  # draw big, then shrink, for smooth edges
    big = size * scale
    canvas = Image.new('RGBA', (big, big), (0, 0, 0, 0))
    radius = int(big * 0.22)
    mask = Image.new('L', (big, big), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, big - 1, big - 1), radius=radius, fill=255)
    background = Image.new('RGBA', (big, big), (12, 12, 12, 255))
    canvas.paste(background, (0, 0), mask)
    inner = int(big * (0.74 if size >= 32 else 0.84))  # small icons: the mark fills more of it
    mw, mh = mark.size
    k = inner / max(mw, mh)
    m = mark.resize((max(1, int(mw * k)), max(1, int(mh * k))), Image.LANCZOS)
    # The mark's own black is the background, so paste it with a mask of its light pixels.
    alpha = m.convert('L').point(lambda v: 0 if v < 12 else min(255, (v - 12) * 6))
    canvas.paste(m, ((big - m.size[0]) // 2, (big - m.size[1]) // 2), alpha)
    return canvas.resize((size, size), Image.LANCZOS)

sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
icons = [icon(s) for s in sizes]
icons[-1].save(os.path.join(out, 'mmod-icon.png'), optimize=True)
icon(512).save(os.path.join(out, 'mmod-icon-512.png'), optimize=True)
icons[-1].save(os.path.join(out, 'mmod.ico'), sizes=[(s, s) for s in sizes], append_images=icons[:-1])
for s, im in zip(sizes, icons):
    if s in (16, 32, 48):
        im.save(os.path.join(out, f'preview-{s}.png'))
print('done')
