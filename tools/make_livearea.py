# Makes the bubble icon, the LiveArea background and start panel, and the launch
# picture, in the same art as the start-up animation. The Vita wants all of
# them as 8-bit indexed PNGs.
# usage: make_livearea.py <settled frame .ppm> <dark first frame .ppm> <assets dir> <sce_sys dir>
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter
import numpy as np
settled, dark, assets, sce = sys.argv[1:5]
G = "/usr/share/fonts/truetype/google-fonts/"
ANTON = G + "ofl/anton/Anton-Regular.ttf"

def save_p(im, path):
    im = im.convert("RGB").quantize(colors=256, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG)
    pal = im.getpalette()[:768]
    im.putpalette(pal + [0] * (768 - len(pal)))
    im.save(path, bits=8)
    print(path, im.size, im.mode)

def vgrad(size, top, bot):
    w, h = size
    t = np.linspace(0, 1, h)[:, None, None]
    a = np.array(top, float)[None, None, :] * (1 - t) + np.array(bot, float)[None, None, :] * t
    return Image.fromarray(np.broadcast_to(a, (h, w, 3)).astype(np.uint8), "RGB")

def leaning_text(txt, size, top, bot, ss=4, outline=4, shear=0.16):
    """Anton, leaning forward, with a dark outline and a colour running top to bottom."""
    f = ImageFont.truetype(ANTON, size * ss)
    pad = (outline + 6) * ss
    box = f.getbbox(txt)
    W, H = box[2] - box[0] + 2 * pad + int(shear * size * ss), box[3] - box[1] + 2 * pad
    mask = Image.new("L", (W, H), 0)
    ImageDraw.Draw(mask).text((pad - box[0] + int(shear * size * ss / 2), pad - box[1]), txt, font=f, fill=255)
    aff = (1, shear, -shear * H / 2, 0, 1, 0)
    mask = mask.transform((W, H), Image.AFFINE, aff, Image.BICUBIC)
    fill = vgrad((W, H), top, bot)
    out = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    edge = mask.filter(ImageFilter.MaxFilter(2 * outline * ss + 1))
    sh = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    sh.paste((0, 0, 0, 150), (2 * ss, 3 * ss), edge)
    out = Image.alpha_composite(out, sh)
    out.paste((8, 11, 22, 255), (0, 0), edge)
    out.paste(fill, (0, 0), mask)
    bb = out.getbbox()
    out = out.crop(bb)
    return out.resize((max(1, out.width // ss), max(1, out.height // ss)), Image.LANCZOS)

# ---- LiveArea background, 840x500: the settled arena with the title over the ring ----
fr = Image.open(settled).convert("RGB")
bg = fr.resize((round(960 * 500 / 544), 500), Image.LANCZOS)
x0 = (bg.width - 840) // 2
save_p(bg.crop((x0, 0, x0 + 840, 500)), f"{sce}/livearea/contents/bg.png")

# ---- launch picture, 960x544: the animation's own first frame, lights down ----
save_p(Image.open(dark).convert("RGB"), f"{sce}/pic0.png")

# ---- start panel, 280x158: a board like the one over the ring ----
SS = 4
W, H = 280 * SS, 158 * SS
p = Image.new("RGB", (W, H), (28, 33, 54))
p.paste(vgrad((W - 12 * SS, H - 12 * SS), (16, 23, 48), (8, 12, 26)), (6 * SS, 6 * SS))
d = ImageDraw.Draw(p)
d.rectangle([6 * SS, 6 * SS, W - 6 * SS - 1, 11 * SS], fill=(255, 204, 0))
# LIVE
d.rectangle([22 * SS, 24 * SS, 78 * SS, 44 * SS], fill=(226, 48, 56))
d.ellipse([28 * SS, 30 * SS, 36 * SS, 38 * SS], fill=(255, 255, 255))
fl = ImageFont.truetype(G + "Poppins-Bold.ttf", 13 * SS)
d.text((41 * SS, 34 * SS), "LIVE", font=fl, fill=(255, 255, 255), anchor="lm")
fs = ImageFont.truetype(G + "Poppins-Medium.ttf", 10 * SS)
tag = "24/7 RETRO WRESTLING CABLE"
x = 22 * SS
for ch in tag:
    d.text((x, 134 * SS), ch, font=fs, fill=(170, 178, 200), anchor="ls")
    x += fs.getlength(ch) + 1.6 * SS
p = p.resize((280, 158), Image.LANCZOS).convert("RGBA")
t = leaning_text("TUNE IN", 58, (255, 232, 96), (255, 176, 0), outline=4)
p.alpha_composite(t, (18, 50))
# a small "play" mark at the right, so it reads as the thing to press
d2 = ImageDraw.Draw(p)
big = Image.new("RGBA", (64 * 4, 64 * 4), (0, 0, 0, 0))
db = ImageDraw.Draw(big)
db.ellipse([4, 4, 251, 251], fill=(255, 204, 0, 255))
db.polygon([(100, 70), (100, 186), (190, 128)], fill=(10, 14, 30, 255))
p.alpha_composite(big.resize((46, 46), Image.LANCZOS), (212, 62))
save_p(p, f"{sce}/livearea/contents/startup.png")

# ---- bubble icon, 128x128 (the Vita shows it as a circle) ----
S = 4
N = 128 * S
ic = vgrad((N, N), (16, 24, 52), (5, 7, 14)).convert("RGBA")
glow = Image.new("RGBA", (N, N), (0, 0, 0, 0))
dg = ImageDraw.Draw(glow)
# two spotlights crossing behind the name
dg.polygon([(18 * S, -4 * S), (30 * S, -4 * S), (104 * S, 130 * S), (52 * S, 130 * S)], fill=(255, 244, 205, 50))
dg.polygon([(98 * S, -4 * S), (110 * S, -4 * S), (76 * S, 130 * S), (24 * S, 130 * S)], fill=(170, 200, 255, 46))
ic = Image.alpha_composite(ic, glow.filter(ImageFilter.GaussianBlur(3 * S)))
di = ImageDraw.Draw(ic)
# the ring: mat, posts, three ropes
di.polygon([(34 * S, 88 * S), (94 * S, 88 * S), (108 * S, 104 * S), (20 * S, 104 * S)], fill=(200, 208, 226))
di.rectangle([20 * S, 104 * S, 108 * S, 128 * S], fill=(18, 26, 50))
di.rectangle([20 * S, 104 * S, 108 * S, 106 * S], fill=(255, 204, 0))
for (y, c) in ((79, (226, 48, 56)), (87, (240, 242, 248)), (95, (52, 110, 230))):
    di.line([(21 * S, y * S), (107 * S, y * S)], fill=c, width=int(2.6 * S))
for xx in (20, 108):
    di.rectangle([(xx - 2.5) * S, 72 * S, (xx + 2.5) * S, 106 * S], fill=(130, 138, 160))
    for y in (79, 87, 95):
        di.rectangle([(xx - 4) * S, (y - 2.5) * S, (xx + 4) * S, (y + 2.5) * S], fill=(255, 204, 0))
ic = ic.resize((128, 128), Image.LANCZOS)
# kept inside the circle the Vita cuts the icon to
a = leaning_text("SLAM", 32, (255, 232, 96), (255, 176, 0), outline=3)
b = leaning_text("VISION", 25, (255, 255, 255), (200, 208, 228), outline=3)
ic.alpha_composite(a, ((128 - a.width) // 2 + 1, 19))
ic.alpha_composite(b, ((128 - b.width) // 2 + 1, 47))
save_p(ic, f"{sce}/icon0.png")
