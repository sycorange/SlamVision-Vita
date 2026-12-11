#include "intro.h"
#include "font_data.h"
#include <math.h>
#include <string.h>

#define W 960.0f
#define H 544.0f
#define PI 3.14159265f
#define T_FALL 0.90f
#define T_HIT 1.30f

#define MAXV 15000
static IntroVtx vb[MAXV];
static int vn;
static const IntroOut *out;
static float g_fade, g_dx, g_dy;

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float ramp(float t, float a, float b) { return clamp01((t - a) / (b - a)); }
static float smooth(float u) { return u * u * (3 - 2 * u); }
static float hash(int i, int k) {
    unsigned x = (unsigned)i * 2654435761u ^ (unsigned)k * 40503u;
    x ^= x >> 13; x *= 1274126177u; x ^= x >> 16;
    return (x & 0xFFFF) / 65535.0f;
}
static uint32_t col(int r, int g, int b, float a) {
    a = clamp01(a * g_fade);
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)(a * 255.0f + 0.5f) << 24);
}
static void flush(void) { if (vn) out->tris(vb, vn); vn = 0; }
static void tri(float x0, float y0, uint32_t c0, float x1, float y1, uint32_t c1, float x2, float y2, uint32_t c2) {
    if (vn + 3 > MAXV) flush();
    vb[vn].x = x0 + g_dx; vb[vn].y = y0 + g_dy; vb[vn++].rgba = c0;
    vb[vn].x = x1 + g_dx; vb[vn].y = y1 + g_dy; vb[vn++].rgba = c1;
    vb[vn].x = x2 + g_dx; vb[vn].y = y2 + g_dy; vb[vn++].rgba = c2;
}
static void quad(float x0, float y0, uint32_t c0, float x1, float y1, uint32_t c1,
                 float x2, float y2, uint32_t c2, float x3, float y3, uint32_t c3) {
    tri(x0, y0, c0, x1, y1, c1, x2, y2, c2);
    tri(x0, y0, c0, x2, y2, c2, x3, y3, c3);
}
static void rect(float x, float y, float w, float h, uint32_t top, uint32_t bot) {
    quad(x, y, top, x + w, y, top, x + w, y + h, bot, x, y + h, bot);
}
// A line with soft edges (the Vita draws without edge smoothing).
static void line(float x0, float y0, float x1, float y1, float width, int r, int g, int b, float a) {
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) return;
    float nx = -dy / len, ny = dx / len, hw = width * 0.5f, f = 1.0f;
    uint32_t c = col(r, g, b, a), z = col(r, g, b, 0);
    quad(x0 + nx * hw, y0 + ny * hw, c, x1 + nx * hw, y1 + ny * hw, c, x1 - nx * hw, y1 - ny * hw, c, x0 - nx * hw, y0 - ny * hw, c);
    quad(x0 + nx * (hw + f), y0 + ny * (hw + f), z, x1 + nx * (hw + f), y1 + ny * (hw + f), z, x1 + nx * hw, y1 + ny * hw, c, x0 + nx * hw, y0 + ny * hw, c);
    quad(x0 - nx * hw, y0 - ny * hw, c, x1 - nx * hw, y1 - ny * hw, c, x1 - nx * (hw + f), y1 - ny * (hw + f), z, x0 - nx * (hw + f), y0 - ny * (hw + f), z);
}
static void disc(float cx, float cy, float rx, float ry, int segs, uint32_t cc, uint32_t ce) {
    for (int i = 0; i < segs; i++) {
        float a0 = 2 * PI * i / segs, a1 = 2 * PI * (i + 1) / segs;
        tri(cx, cy, cc, cx + cosf(a0) * rx, cy + sinf(a0) * ry, ce, cx + cosf(a1) * rx, cy + sinf(a1) * ry, ce);
    }
}
// A rope between two posts: sags a little, swings after the slam.
static void rope(float ax, float ay, float bx, float by, float width, int r, int g, int b, float wob) {
    enum { N = 14 };
    float px = ax, py = ay;
    for (int i = 1; i <= N; i++) {
        float u = (float)i / N;
        float x = ax + (bx - ax) * u, y = ay + (by - ay) * u + 4 * u * (1 - u) * 3.0f + sinf(PI * u) * wob;
        line(px, py, x, y, width, r, g, b, 1);
        px = x; py = y;
    }
    // a thin light line on top gives the rope some roundness
    px = ax; py = ay;
    for (int i = 1; i <= N; i++) {
        float u = (float)i / N;
        float x = ax + (bx - ax) * u, y = ay + (by - ay) * u + 4 * u * (1 - u) * 3.0f + sinf(PI * u) * wob;
        line(px, py - width * 0.28f, x, y - width * 0.28f, width * 0.3f, 255, 255, 255, 0.35f);
        px = x; py = y;
    }
}
static void post(float x, float mat_y, float height, float w) {
    rect(x - w / 2, mat_y - height, w, height, col(150, 158, 178, 1), col(86, 94, 116, 1));
    rect(x - w / 2, mat_y - height, w * 0.35f, height, col(205, 212, 228, 0.8f), col(120, 128, 150, 0.8f));
    rect(x - w / 2 - 2, mat_y - height - 4, w + 4, 5, col(60, 66, 84, 1), col(40, 44, 60, 1));
}
static void pad(float x, float y, float w, float h, float dim) {
    rect(x - w / 2, y - h / 2, w, h, col((int)(255 * dim), (int)(204 * dim), 0, 1), col((int)(200 * dim), (int)(140 * dim), 0, 1));
}

// The hall, the crowd, the ring and the lights. th: seconds since the slam (negative: none yet).
static void arena(float t, float th, float lit, float wob, float credit_alpha) {
    // the hall
    rect(-30, -30, W + 60, H + 60, col(5, 7, 13, 1), col(9, 12, 22, 1));
    disc(W / 2, 210, 620, 330, 28, col(24, 32, 60, 0.55f), col(24, 32, 60, 0));

    // the crowd: three rows of heads, each a little lighter and bigger than the one behind
    static const float row_y[3] = {338, 356, 378};
    for (int row = 0; row < 3; row++) {
        int n = 44 - row * 4;
        int g0 = 19 + row * 8;
        for (int i = 0; i <= n; i++) {
            float x = (i + hash(i, row) * 0.7f - 0.2f) * (W + 40) / n - 20;
            float r = 12 + row * 2.5f + hash(i, row + 7) * 5;
            float y = row_y[row] + hash(i, row + 3) * 9;
            uint32_t c = col(g0, g0 + 5, g0 + 18, 1);
            disc(x, y, r, r * 1.12f, 10, c, c);
            rect(x - r * 1.35f, y + r * 0.8f, r * 2.7f, 60, c, c);  // shoulders
        }
    }
    rect(-30, 392, W + 60, H - 392 + 30, col(7, 9, 17, 1), col(4, 5, 10, 1));  // the floor

    // the ring, back to front
    const float nlx = 140, nrx = 820, ny = 478, flx = 258, frx = 702, fy = 400;
    const float fh = 152, bh = 106;  // post heights, front and back
    static const float rope_at[3] = {0.86f, 0.58f, 0.30f};
    static const int rope_col[3][3] = {{226, 48, 56}, {240, 242, 248}, {52, 110, 230}};
    post(flx, fy, bh, 8);
    post(frx, fy, bh, 8);
    for (int i = 0; i < 3; i++) {
        float y = fy - bh * rope_at[i];
        rope(flx, y, frx, y, 3.0f, rope_col[i][0] * 3 / 4, rope_col[i][1] * 3 / 4, rope_col[i][2] * 3 / 4, wob * 0.6f);
        pad(flx, y, 12, 9, 0.75f);
        pad(frx, y, 12, 9, 0.75f);
    }
    // the mat, with the pool of light on it
    quad(flx - 6, fy, col(150, 160, 186, 1), frx + 6, fy, col(150, 160, 186, 1), nrx, ny, col(214, 221, 236, 1), nlx, ny, col(214, 221, 236, 1));
    disc(W / 2, (fy + ny) / 2 + 2, 250, 30, 24, col(255, 252, 235, 0.55f), col(255, 252, 235, 0));
    for (int i = 0; i < 3; i++) {  // side ropes
        float ya = ny - fh * rope_at[i], yb = fy - bh * rope_at[i];
        rope(nlx, ya, flx, yb, 3.5f, rope_col[i][0] * 7 / 8, rope_col[i][1] * 7 / 8, rope_col[i][2] * 7 / 8, wob * 0.5f);
        rope(nrx, ya, frx, yb, 3.5f, rope_col[i][0] * 7 / 8, rope_col[i][1] * 7 / 8, rope_col[i][2] * 7 / 8, wob * 0.5f);
    }
    // the apron
    rect(nlx, ny, nrx - nlx, H - ny + 30, col(22, 31, 58, 1), col(12, 17, 34, 1));
    rect(nlx, ny, nrx - nlx, 5, col(255, 204, 0, 1), col(230, 170, 0, 1));
    post(nlx, ny + 3, fh + 3, 13);
    post(nrx, ny + 3, fh + 3, 13);
    for (int i = 0; i < 3; i++) {
        float y = ny - fh * rope_at[i];
        rope(nlx, y, nrx, y, 4.5f, rope_col[i][0], rope_col[i][1], rope_col[i][2], wob);
        pad(nlx, y, 19, 13, 1);
        pad(nrx, y, 19, 13, 1);
    }
    flush();
    out->sprite(INTRO_CREDIT, W / 2 + g_dx, 515 + g_dy, 1, 1, g_fade * credit_alpha);

    // the lights are down at first
    if (lit < 1) rect(-30, -30, W + 60, H + 60, col(2, 3, 6, 0.9f * (1 - lit)), col(2, 3, 6, 0.9f * (1 - lit)));

    // camera flashes in the crowd; a burst of them at the slam
    for (int i = 0; i < 54; i++) {
        float period = 1.7f + hash(i, 11) * 3.0f, phase = hash(i, 12) * period;
        float dur = 0.11f, k;
        if (th >= 0 && th < 1.0f && hash(i, 13) < 0.8f) {
            float p2 = 0.22f + hash(i, 14) * 0.35f;
            k = fmodf(th + hash(i, 15) * p2, p2);
        } else {
            k = fmodf(t + phase, period);
        }
        if (k > dur) continue;
        float e = 1 - fabsf(k / dur * 2 - 1);
        float x = 15 + hash(i, 16) * (W - 30), yy = hash(i, 17);
        float y = 60 + (1 - yy * yy) * 325;
        float s = 0.6f + hash(i, 18) * 0.7f;
        disc(x, y, 17 * s, 17 * s, 12, col(255, 255, 255, 0.55f * e), col(210, 225, 255, 0));
        line(x - 10 * s, y, x + 10 * s, y, 1.2f, 255, 255, 255, 0.9f * e);
        line(x, y - 10 * s, x, y + 10 * s, 1.2f, 255, 255, 255, 0.9f * e);
        disc(x, y, 2.6f * s, 2.6f * s, 8, col(255, 255, 255, e), col(255, 255, 255, e));
    }

    // spotlights sweeping from the rig
    static const float beam_x[4] = {110, 370, 590, 850};
    static const float beam_base[4] = {0.42f, 0.14f, -0.14f, -0.42f};
    for (int i = 0; i < 4; i++) {
        float on = smooth(ramp(t, 0.15f + i * 0.12f, 0.75f + i * 0.12f));
        float ang = beam_base[i] + 0.30f * sinf(0.85f * t + i * 1.7f) + (th >= 0 ? 0.10f * expf(-3 * th) * sinf(30 * th + i) : 0);
        float len = 640, hw0 = 7, hw1 = 78;
        float dx = sinf(ang), dy = cosf(ang), px = dy, py = -dx;
        float ox = beam_x[i], oy = -24, ex = ox + dx * len, ey = oy + dy * len;
        int warm = i == 1 || i == 2;
        uint32_t c0 = warm ? col(255, 244, 205, 0.30f * on) : col(170, 200, 255, 0.26f * on);
        uint32_t c1 = warm ? col(255, 244, 205, 0) : col(170, 200, 255, 0);
        uint32_t cm = warm ? col(255, 244, 205, 0.16f * on) : col(170, 200, 255, 0.13f * on);
        // bright core fading to the sides and to the far end
        quad(ox, oy, c0, ex, ey, cm, ex + px * hw1, ey + py * hw1, c1, ox + px * hw0, oy + py * hw0, c1);
        quad(ox, oy, c0, ox - px * hw0, oy - py * hw0, c1, ex - px * hw1, ey - py * hw1, c1, ex, ey, cm);
        disc(ox, 2, 16, 9, 10, col(255, 255, 255, 0.8f * on), col(255, 255, 255, 0));
    }
}

void intro_draw(float t, float fade, const IntroOut *o) {
    out = o;
    vn = 0;
    g_fade = clamp01(fade);
    float th = t - T_HIT;  // time since the slam
    float shake = th >= 0 ? 11.0f * expf(-7.5f * th) : 0;
    g_dx = shake * sinf(61 * th);
    g_dy = shake * cosf(49 * th);
    float lit = smooth(ramp(t, 0.05f, 0.9f));
    float wob = th >= 0 ? 10.0f * expf(-2.4f * th) * sinf(21 * th) : 0;
    arena(t, th, lit, wob, smooth(ramp(t, 2.2f, 2.8f)));

    // the title: falls, slams, settles
    const float lx = W / 2, ly = 186;
    if (t >= T_FALL) {
        float y, sx = 1, sy = 1;
        if (th < 0) {
            float u = (t - T_FALL) / (T_HIT - T_FALL);
            y = -110 + (ly + 110) * u * u;
            sy = 1.10f; sx = 0.96f;  // stretched while falling
        } else {
            float sq = expf(-8.5f * th) * cosf(24 * th);
            sy = 1 - 0.24f * sq;
            sx = 1 + 0.13f * sq;
            y = ly + 14 * sq + sinf(t * 1.3f) * 1.5f * ramp(th, 1, 2);
            // rays thrown out by the slam
            float ra = 0.7f * expf(-th / 0.26f);
            if (ra > 0.01f) {
                float r1 = 150 + 620 * (1 - expf(-5 * th));
                for (int i = 0; i < 16; i++) {
                    float a = 2 * PI * i / 16 + 0.2f, wdt = 0.07f + hash(i, 31) * 0.06f;
                    float r0 = 40;
                    tri(lx + cosf(a - wdt) * r0, ly + sinf(a - wdt) * r0 * 0.6f, col(255, 214, 40, ra),
                        lx + cosf(a + wdt) * r0, ly + sinf(a + wdt) * r0 * 0.6f, col(255, 214, 40, ra),
                        lx + cosf(a) * r1, ly + sinf(a) * r1 * 0.6f, col(255, 214, 40, 0));
                }
            }
        }
        flush();
        out->sprite(INTRO_LOGO, lx + g_dx, y + g_dy, sx, sy, g_fade);
    }
    {
        float a = smooth(ramp(t, 1.75f, 2.2f));
        if (a > 0) {
            float y = 276 + (1 - a) * 12;
            // a yellow rule opening from the middle, with the tagline under it
            float half = 190 * a;
            rect(lx - half, y - 20, half * 2, 3, col(255, 204, 0, a), col(255, 204, 0, a));
            flush();
            out->sprite(INTRO_TAG, lx + g_dx, y + g_dy, 1, 1, g_fade * a);
        }
    }
    // the flash of the slam itself (not shaken)
    if (th >= 0 && th < 0.5f) {
        float a = 0.6f * expf(-th / 0.07f);
        g_dx = g_dy = 0;
        rect(0, 0, W, H, col(255, 255, 255, a), col(255, 255, 255, a));
    }
    flush();
}

/* ---------- channel change: TV static, then the arena with a board showing what is on ---------- */

typedef struct { const FontGlyph *g; int tex; } Font;
static const Font F_TITLE = {font_title, INTRO_FONT_TITLE}, F_TEXT = {font_text, INTRO_FONT_TEXT}, F_LABEL = {font_label, INTRO_FONT_LABEL};

// Next character as plain ASCII: the fonts hold 32..126, so accents are dropped and curly quotes straightened.
static int next_char(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp;
    unsigned c = *p++;
    if (c >= 0x80) {
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= 0x3F >> extra;
        while (extra-- && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
        static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
        if (c >= 0xC0 && c <= 0xFF) c = (unsigned char)latin[c - 0xC0];
        else if (c == 0x2018 || c == 0x2019) c = 39;
        else if (c == 0x201C || c == 0x201D) c = 34;
        else if (c == 0x2013 || c == 0x2014) c = 45;
        else if (c == 0x2026) c = 46;
        else if (c == 0xA0) c = 32;
        else c = 63;
    }
    *pp = (const char *)p;
    return (c < 32 || c > 126) ? 63 : (int)c;
}

static float text_w(const Font *f, const char *s, float scale) {
    float w = 0;
    while (*s) w += f->g[next_char(&s) - 32].adv * scale;
    return w;
}

// Draws one line with its baseline at y; a line too long for maxw ends in three dots. Returns the width used.
static float text_draw(const Font *f, float x, float y, const char *s, uint32_t rgba, float scale, float maxw) {
    float full = text_w(f, s, scale), dots = f->g[46 - 32].adv * scale * 3, pen = 0;
    int cut = maxw > 0 && full > maxw;
    flush();
    while (*s) {
        const char *before = s;
        const FontGlyph *g = &f->g[next_char(&s) - 32];
        if (cut && pen + g->adv * scale + dots > maxw) { s = before; break; }
        if (g->w > 2) out->part(f->tex, g->x, g->y, g->w, g->h, x + pen + g->xo * scale + g_dx, y + g->yo * scale + g_dy, g->w * scale, g->h * scale, rgba);
        pen += g->adv * scale;
    }
    if (cut) {
        const FontGlyph *g = &f->g[46 - 32];
        for (int i = 0; i < 3; i++) {
            out->part(f->tex, g->x, g->y, g->w, g->h, x + pen + g->xo * scale + g_dx, y + g->yo * scale + g_dy, g->w * scale, g->h * scale, rgba);
            pen += g->adv * scale;
        }
    }
    return pen;
}

static unsigned tv_rand(unsigned *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

// Snow over the whole screen: pieces of the small noise picture, a different piece in each place every frame.
static void tv_static(float t, float alpha) {
    if (alpha <= 0.004f) return;
    flush();
    unsigned seed = (unsigned)(t * 60.0f) * 2654435761u + 77u;
    uint32_t tint = col(255, 255, 255, alpha);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            float sx = (float)(tv_rand(&seed) % 8), sy = (float)(tv_rand(&seed) % 60);
            out->part(INTRO_NOISE, sx, sy, 120, 68, i * 240.0f, j * 136.0f, 240, 136, tint);
        }
    // two brighter bands rolling down, as on a set that has lost its signal
    for (int k = 0; k < 2; k++) {
        float y = fmodf(t * (210 + k * 130) + k * 300, H + 120) - 60;
        rect(0, y, W, 34, col(255, 255, 255, 0), col(255, 255, 255, 0.16f * alpha));
        rect(0, y + 34, W, 26, col(255, 255, 255, 0.16f * alpha), col(255, 255, 255, 0));
    }
}

// The channel number as a cable box shows it: green segments, top right.
static void seg(float x, float y, float w, float h, float slant_ref, int on, float a) {
    float s0 = (slant_ref - y) * 0.09f, s1 = (slant_ref - (y + h)) * 0.09f;
    if (on) {
        uint32_t g0 = col(60, 255, 120, 0.22f * a), g1 = col(60, 255, 120, 0);
        float e = 5;  // glow
        quad(x - e + s0, y - e, g1, x + w + e + s0, y - e, g1, x + w + e + s1, y + h + e, g1, x - e + s1, y + h + e, g1);
        quad(x - 2 + s0, y - 2, g0, x + w + 2 + s0, y - 2, g0, x + w + 2 + s1, y + h + 2, g0, x - 2 + s1, y + h + 2, g0);
    }
    uint32_t c = on ? col(92, 255, 140, a) : col(30, 80, 46, 0.35f * a);
    quad(x + s0, y, c, x + w + s0, y, c, x + w + s1, y + h, c, x + s1, y + h, c);
}

#define DIGIT_W 21.0f
#define DIGIT_H 38.0f
static void digit7(float x, float y, int d, float a) {
    static const unsigned char map[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};  // bits: a b c d e f g
    const float w = DIGIT_W, h = DIGIT_H, t = 5, mid = y + h / 2;
    unsigned m = map[d % 10];
    seg(x + t, y, w - 2 * t, t, mid, m & 1, a);                         // a
    seg(x + w - t, y + t, t, h / 2 - t * 1.5f, mid, m & 2, a);          // b
    seg(x + w - t, y + h / 2 + t / 2, t, h / 2 - t * 1.5f, mid, m & 4, a);  // c
    seg(x + t, y + h - t, w - 2 * t, t, mid, m & 8, a);                 // d
    seg(x, y + h / 2 + t / 2, t, h / 2 - t * 1.5f, mid, m & 16, a);     // e
    seg(x, y + t, t, h / 2 - t * 1.5f, mid, m & 32, a);                 // f
    seg(x + t, y + h / 2 - t / 2, w - 2 * t, t, mid, m & 64, a);        // g
}

void tune_digits(int number, float alpha, const IntroOut *o) {
    out = o;
    g_fade = 1;
    g_dx = g_dy = 0;
    if (alpha <= 0.004f) return;
    if (number < 0) number = 0;
    if (number > 999) number = 999;
    int nd = number >= 100 ? 3 : number >= 10 ? 2 : 1;
    const float dw = DIGIT_W, gap = 8, right = W - 30, top = 24;
    float total = nd * dw + (nd - 1) * gap, x0 = right - total;
    rect(x0 - 50, top - 11, total + 50 + 14, DIGIT_H + 22, col(4, 8, 6, 0.74f * alpha), col(4, 8, 6, 0.74f * alpha));
    rect(x0 - 50, top - 11, total + 50 + 14, 2, col(92, 255, 140, 0.35f * alpha), col(92, 255, 140, 0.35f * alpha));
    for (int i = 0; i < nd; i++) {
        int div = i == 0 ? (nd == 3 ? 100 : nd == 2 ? 10 : 1) : (i == 1 ? (nd == 3 ? 10 : 1) : 1);
        digit7(x0 + i * (dw + gap), top, (number / div) % 10, alpha);
    }
    text_draw(&F_LABEL, x0 - 38, top + DIGIT_H - 2, "CH", col(92, 255, 140, 0.9f * alpha), 1.0f, 0);
    flush();
}

static void fmt_mins(char *b, int n, int mins) {
    // "1 h 12 min" / "38 min"
    int p = 0, h = mins / 60, m = mins % 60;
    char tmp[16];
    int k = 0;
    if (h > 0) { tmp[k++] = (char)('0' + h % 10); tmp[k++] = ' '; tmp[k++] = 'h'; tmp[k++] = ' '; }
    if (m >= 10) tmp[k++] = (char)('0' + m / 10);
    tmp[k++] = (char)('0' + m % 10);
    tmp[k++] = ' '; tmp[k++] = 'm'; tmp[k++] = 'i'; tmp[k++] = 'n';
    for (int i = 0; i < k && p < n - 1; i++) b[p++] = tmp[i];
    b[p] = 0;
}

void tune_draw(float t, const TuneCard *c, const IntroOut *o) {
    out = o;
    vn = 0;
    g_fade = 1;
    g_dx = g_dy = 0;
    float snow = t < 0.42f ? 1.0f : 1.0f - smooth(ramp(t, 0.42f, 0.80f));
    if (snow < 1) {
        arena(t + 20, -1, 1, 0, 1);

        // the board over the ring: it comes down on its cables as the snow clears
        float drop = (1 - smooth(ramp(t, 0.40f, 0.95f))) * -230;
        const float bx = 178, by = 64 + drop, bw = 604, bh = 212;
        line(bx + 70, -10, bx + 70, by + 4, 3, 70, 78, 100, 1);
        line(bx + bw - 70, -10, bx + bw - 70, by + 4, 3, 70, 78, 100, 1);
        rect(bx - 6, by - 6, bw + 12, bh + 12, col(34, 40, 62, 1), col(20, 24, 40, 1));          // frame
        rect(bx, by, bw, bh, col(13, 19, 40, 1), col(8, 12, 26, 1));                               // screen
        rect(bx, by, bw, 5, col(255, 204, 0, 1), col(240, 180, 0, 1));                             // the app's yellow
        disc(bx + bw / 2, by + bh + 40, 330, 46, 20, col(90, 130, 255, 0.10f), col(90, 130, 255, 0));  // its glow on the hall
        g_dy = 0;
        float x = bx + 28, right = bx + bw - 28, y = by;
        // LIVE, the channel
        float pulse = 0.65f + 0.35f * sinf(t * 5.0f);
        rect(x, y + 24, 66, 24, col(226, 48, 56, 1), col(190, 30, 40, 1));
        disc(x + 13, y + 36, 4.2f, 4.2f, 10, col(255, 255, 255, pulse), col(255, 255, 255, pulse));
        text_draw(&F_LABEL, x + 23, y + 41.5f, "LIVE", col(255, 255, 255, 1), 1, 0);
        char ch[16] = "CH ";
        int num = c->number < 0 ? 0 : c->number > 999 ? 999 : c->number, k = 3;
        if (num >= 100) ch[k++] = (char)('0' + num / 100);
        if (num >= 10) ch[k++] = (char)('0' + num / 10 % 10);
        ch[k++] = (char)('0' + num % 10);
        ch[k] = 0;
        float pen = x + 82;
        pen += text_draw(&F_LABEL, pen, y + 41.5f, ch, col(255, 204, 0, 1), 1, 0) + 12;
        float chan_w = 0;
        if (c->chan && c->chan[0]) chan_w = text_draw(&F_LABEL, pen, y + 41.5f, c->chan, col(170, 178, 200, 1), 1, 230);

        // what is on
        if (c->title && c->title[0]) {
            text_draw(&F_TITLE, x, y + 92, c->title, col(255, 255, 255, 1), 1, right - x);
            char info[160] = "", a[20], b[20];
            int p = 0;
            if (c->episode && c->episode[0]) {
                const char *e = c->episode;
                while (*e && p < 90) info[p++] = *e++;
            }
            if (c->progress >= 0) {
                fmt_mins(a, sizeof(a), c->mins_in);
                fmt_mins(b, sizeof(b), c->mins_left);
                const char *parts[5] = {p ? "   |   " : "", a, " in, ", b, " left"};
                for (int i = 0; i < 5; i++)
                    for (const char *q = parts[i]; *q && p < (int)sizeof(info) - 1; q++) info[p++] = *q;
            }
            info[p] = 0;
            text_draw(&F_TEXT, x, y + 122, info, col(201, 207, 223, 1), 1, right - x);
            if (c->progress >= 0) {
                float pr = clamp01(c->progress), tw = right - x;
                rect(x, y + 140, tw, 5, col(40, 50, 84, 1), col(40, 50, 84, 1));
                rect(x, y + 140, tw * pr, 5, col(255, 214, 40, 1), col(255, 184, 0, 1));
                disc(x + tw * pr, y + 142.5f, 6, 6, 12, col(255, 235, 150, 1), col(255, 204, 0, 1));
            }
            if (c->next && c->next[0]) {
                float w0 = text_draw(&F_LABEL, x, y + 184, "UP NEXT", col(255, 204, 0, 1), 1, 0);
                text_draw(&F_TEXT, x + w0 + 14, y + 184.5f, c->next, col(170, 178, 200, 1), 1, right - x - w0 - 14);
            }
        } else {
            text_draw(&F_TITLE, x, y + 92, "Tuning in", col(150, 158, 182, 1), 1, right - x);
        }
        // what the app is doing: small, at the right of the top row
        if (c->status && c->status[0]) {
            char st[120];
            int p = 0, dots = (int)(t * 2.5f) % 4;
            for (const char *q = c->status; *q && p < 100; q++) st[p++] = *q;
            while (p > 0 && st[p - 1] == '.') p--;
            st[p] = 0;
            float room = right - (pen + chan_w + 24), dotw = F_LABEL.g[46 - 32].adv * 3;
            float base = text_w(&F_LABEL, st, 1);
            if (base > room - dotw) base = room - dotw;
            if (base > 40) {
                float sx0 = right - dotw - base;
                float used = text_draw(&F_LABEL, sx0, y + 41.5f, st, col(150, 158, 182, 1), 1, base + 0.5f);
                char d3[4] = "...";
                d3[dots] = 0;
                text_draw(&F_LABEL, sx0 + used, y + 41.5f, d3, col(150, 158, 182, 1), 1, 0);
            }
        }
        flush();
    }
    tv_static(t, snow);
    flush();
    tune_digits(c->number, 1, o);
}

void tune_reveal(float t, const IntroOut *o) {
    out = o;
    vn = 0;
    g_fade = 1;
    g_dx = g_dy = 0;
    tv_static(t + 3.0f, 0.9f * (1 - smooth(ramp(t, 0.03f, TUNE_REVEAL_S))));
    flush();
}
