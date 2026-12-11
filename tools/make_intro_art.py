# Draws the three text pictures used by the start-up animation.
# Fonts: Anton and Poppins (both under the SIL Open Font License).
import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter
import numpy as np
out = sys.argv[1]
G = "/usr/share/fonts/truetype/google-fonts/"
SS = 3  # draw big, shrink for smooth edges

def grad(size, top, bot):
    w, h = size
    t = np.linspace(0, 1, h)[:, None, None]
    a = np.array(top, float)[None, None, :] * (1 - t) + np.array(bot, float)[None, None, :] * t
    return Image.fromarray(np.broadcast_to(a, (h, w, 3)).astype(np.uint8), "RGB")

def logo():
    f = ImageFont.truetype(G + "ofl/anton/Anton-Regular.ttf", 132 * SS)
    parts = [("SLAM", (255, 232, 96), (255, 176, 0)), ("VISION", (255, 255, 255), (200, 208, 228))]
    pad = 40 * SS
    widths = [f.getlength(p[0]) for p in parts]
    asc, desc = f.getmetrics()
    W = int(sum(widths) + 2 * pad + 60 * SS); H = int(asc + desc + 2 * pad)
    mask = Image.new("L", (W, H), 0)
    fillc = Image.new("RGB", (W, H))
    x = pad + 30 * SS
    d = ImageDraw.Draw(mask)
    for (txt, top, bot), w in zip(parts, widths):
        d.text((x, pad), txt, font=f, fill=255)
        box = f.getbbox(txt)
        g = grad((int(w) + 2, box[3] - box[1] + 2), top, bot)
        fillc.paste(g, (int(x), pad + box[1]))
        x += w
    # lean the letters forward
    sh = 0.16
    aff = (1, sh, -sh * H / 2, 0, 1, 0)
    mask = mask.transform((W, H), Image.AFFINE, aff, Image.BICUBIC)
    fillc = fillc.transform((W, H), Image.AFFINE, aff, Image.BICUBIC)
    outline = mask.filter(ImageFilter.MaxFilter(2 * 5 * SS + 1))
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    shadow.paste((0, 0, 0, 170), (7 * SS, 8 * SS), outline)
    img = Image.alpha_composite(img, shadow)
    img.paste((8, 11, 22, 255), (0, 0), outline)
    img.paste(fillc, (0, 0), mask)
    # a light edge along the top of the letters
    hi = Image.new("L", (W, H), 0)
    hi.paste(mask, (0, 2 * SS))
    edge = Image.fromarray(np.clip(np.asarray(mask, int) - np.asarray(hi, int), 0, 255).astype(np.uint8))
    img.paste((255, 255, 255, 255), (0, 0), edge.point(lambda v: v * 0.55))
    bb = img.getbbox()
    img = img.crop((bb[0] - 2 * SS, bb[1] - 2 * SS, bb[2] + 2 * SS, bb[3] + 2 * SS))
    img = img.resize((img.width // SS, img.height // SS), Image.LANCZOS)
    return img

def line(parts, font, size, spacing=0.0):
    f = ImageFont.truetype(G + font, size * SS)
    asc, desc = f.getmetrics()
    def width(t): return sum(f.getlength(ch) + spacing * SS for ch in t)
    W = int(sum(width(t) for t, _ in parts) + 12 * SS); H = asc + desc + 6 * SS
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    x = 6 * SS
    for t, c in parts:
        for ch in t:
            d.text((x, 3 * SS), ch, font=f, fill=c)
            x += f.getlength(ch) + spacing * SS
    bb = img.getbbox()
    img = img.crop((bb[0] - SS, bb[1] - SS, bb[2] + SS, bb[3] + SS))
    return img.resize((max(1, img.width // SS), max(1, img.height // SS)), Image.LANCZOS)

pics = {
    "intro_logo": logo(),
    "intro_tag": line([("24/7 RETRO WRESTLING CABLE", (236, 238, 245, 255))], "Poppins-Medium.ttf", 19, 3.2),
}
# The credit on the ring apron, two lines: whose site this is, and that the app is an unofficial port of it.
c1 = line([("Unofficial PS Vita port of the ", (170, 178, 200, 255)), ("SlamVision", (255, 204, 0, 255)), (" website", (170, 178, 200, 255))], "Poppins-Medium.ttf", 15, 0.4)
c2 = line([("ring-channel-tv.emergent.host", (236, 238, 245, 255)), ("    |    port by ", (150, 158, 182, 255)), ("sycorange", (255, 154, 31, 255))], "Poppins-Medium.ttf", 14, 0.4)
cw = max(c1.width, c2.width)
credit = Image.new("RGBA", (cw, c1.height + 6 + c2.height), (0, 0, 0, 0))
credit.alpha_composite(c1, ((cw - c1.width) // 2, 0))
credit.alpha_composite(c2, ((cw - c2.width) // 2, c1.height + 6))
pics["intro_credit"] = credit
for name, im in pics.items():
    im.save(f"{out}/{name}.png")
    open(f"{out}/{name}.rgba", "wb").write(im.tobytes())
    print(name, im.size)

# ---------- channel-change screen: three text fonts and the TV static ----------
def atlas(name, font, size, width=512):
    f = ImageFont.truetype(G + font, size)
    asc, desc = f.getmetrics()
    pad = 1
    x = y = 0
    rowh = 0
    glyphs = []
    cells = []
    for code in range(32, 127):
        ch = chr(code)
        x0, y0, x1, y1 = f.getbbox(ch, anchor="ls")
        w, h = max(1, x1 - x0) + 2 * pad, max(1, y1 - y0) + 2 * pad
        if x + w > width:
            x = 0; y += rowh; rowh = 0
        cells.append((ch, x, y, x0, y0))
        glyphs.append((x, y, w, h, x0 - pad, y0 - pad, f.getlength(ch)))
        x += w; rowh = max(rowh, h)
    height = y + rowh
    img = Image.new("L", (width, height), 0)
    d = ImageDraw.Draw(img)
    for ch, gx, gy, x0, y0 in cells:
        d.text((gx + pad - x0, gy + pad - y0), ch, font=f, fill=255, anchor="ls")
    rgba = Image.merge("RGBA", (Image.new("L", img.size, 255),) * 3 + (img,))
    return rgba, glyphs, asc + desc

fonts = [("title", "Poppins-Bold.ttf", 30), ("text", "Poppins-Medium.ttf", 18), ("label", "Poppins-Bold.ttf", 15)]
hdr = ["// Made by tools/make_intro_art.py: where each letter sits in the font pictures.", "#ifndef FONT_DATA_H", "#define FONT_DATA_H",
       "typedef struct { short x, y, w, h, xo, yo; float adv; } FontGlyph;"]
for name, font, size in fonts:
    im, glyphs, line = atlas(name, font, size)
    im.save(f"{out}/font_{name}.png")
    open(f"{out}/font_{name}.rgba", "wb").write(im.tobytes())
    print("font_" + name, im.size)
    hdr.append(f"#define FONT_{name.upper()}_W {im.width}")
    hdr.append(f"#define FONT_{name.upper()}_H {im.height}")
    hdr.append(f"#define FONT_{name.upper()}_LINE {line}")
    hdr.append(f"static const FontGlyph font_{name}[95] = {{")
    hdr += ["    {%d, %d, %d, %d, %d, %d, %.3ff}," % g for g in glyphs]
    hdr.append("};")
hdr.append("#endif")
open(sys.argv[2], "w").write("\n".join(hdr) + "\n")

rng = np.random.default_rng(54)
v = rng.random((128, 128))
snow = (np.where(v > 0.55, 255 * (np.clip(v - 0.55, 0, None) / 0.45) ** 0.6, 30 * v)).astype(np.uint8)
im = Image.merge("RGBA", (Image.fromarray(snow),) * 3 + (Image.new("L", (128, 128), 255),))
im.save(f"{out}/tv_static.png")
open(f"{out}/tv_static.rgba", "wb").write(im.tobytes())
print("tv_static", im.size)
