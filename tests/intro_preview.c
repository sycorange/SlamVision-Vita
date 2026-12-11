// Draws frames of the start-up animation into picture files, with the same
// drawing rules as the Vita (no edge smoothing, plain alpha blending).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "intro.h"
#include "font_data.h"
#define W 960
#define H 544
static float fb[W * H * 3];
static struct { int w, h; unsigned char *px; } spr[INTRO_SPRITES];

static void blend(int x, int y, float r, float g, float b, float a) {
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    float *p = &fb[(y * W + x) * 3];
    p[0] += (r - p[0]) * a; p[1] += (g - p[1]) * a; p[2] += (b - p[2]) * a;
}
static void tris(const IntroVtx *v, int n) {
    for (int i = 0; i + 2 < n; i += 3) {
        const IntroVtx *a = &v[i], *b = &v[i + 1], *c = &v[i + 2];
        float area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
        if (fabsf(area) < 1e-6f) continue;
        int x0 = (int)floorf(fminf(a->x, fminf(b->x, c->x))), x1 = (int)ceilf(fmaxf(a->x, fmaxf(b->x, c->x)));
        int y0 = (int)floorf(fminf(a->y, fminf(b->y, c->y))), y1 = (int)ceilf(fmaxf(a->y, fmaxf(b->y, c->y)));
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > W - 1) x1 = W - 1; if (y1 > H - 1) y1 = H - 1;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                float px = x + 0.5f, py = y + 0.5f;
                float w0 = ((b->x - px) * (c->y - py) - (c->x - px) * (b->y - py)) / area;
                float w1 = ((c->x - px) * (a->y - py) - (a->x - px) * (c->y - py)) / area;
                float w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float ch[4];
                for (int k = 0; k < 4; k++)
                    ch[k] = w0 * ((a->rgba >> (8 * k)) & 255) + w1 * ((b->rgba >> (8 * k)) & 255) + w2 * ((c->rgba >> (8 * k)) & 255);
                blend(x, y, ch[0], ch[1], ch[2], ch[3] / 255.0f);
            }
    }
}
static void sprite(int id, float cx, float cy, float sx, float sy, float alpha) {
    if (!spr[id].px || alpha <= 0) return;
    float w = spr[id].w * sx, h = spr[id].h * sy, x0 = cx - w / 2, y0 = cy - h / 2;
    for (int y = (int)floorf(y0); y <= (int)ceilf(y0 + h); y++)
        for (int x = (int)floorf(x0); x <= (int)ceilf(x0 + w); x++) {
            float u = (x + 0.5f - x0) / sx - 0.5f, v = (y + 0.5f - y0) / sy - 0.5f;
            if (u < -0.5f || v < -0.5f || u > spr[id].w - 0.5f || v > spr[id].h - 0.5f) continue;
            int iu = (int)floorf(u), iv = (int)floorf(v);
            float fu = u - iu, fv = v - iv, acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int xx = iu + i, yy = iv + j;
                    if (xx < 0) xx = 0; if (yy < 0) yy = 0; if (xx >= spr[id].w) xx = spr[id].w - 1; if (yy >= spr[id].h) yy = spr[id].h - 1;
                    float wgt = (i ? fu : 1 - fu) * (j ? fv : 1 - fv);
                    const unsigned char *p = &spr[id].px[(yy * spr[id].w + xx) * 4];
                    for (int k = 0; k < 4; k++) acc[k] += wgt * p[k];
                }
            blend(x, y, acc[0], acc[1], acc[2], acc[3] / 255.0f * alpha);
        }
}
static void part(int id, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, uint32_t rgba) {
    if (!spr[id].px || dw <= 0 || dh <= 0) return;
    float tr = (rgba & 255) / 255.0f, tg = ((rgba >> 8) & 255) / 255.0f, tb = ((rgba >> 16) & 255) / 255.0f, ta = (rgba >> 24) / 255.0f;
    for (int y = (int)floorf(dy); y <= (int)ceilf(dy + dh); y++)
        for (int x = (int)floorf(dx); x <= (int)ceilf(dx + dw); x++) {
            float fx = x + 0.5f - dx, fy = y + 0.5f - dy;
            if (fx < 0 || fy < 0 || fx >= dw || fy >= dh) continue;
            float u = sx + fx * sw / dw - 0.5f, v = sy + fy * sh / dh - 0.5f;
            int iu = (int)floorf(u), iv = (int)floorf(v);
            float fu = u - iu, fv = v - iv, acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int xx = iu + i, yy = iv + j;
                    if (xx < 0) xx = 0; if (yy < 0) yy = 0; if (xx >= spr[id].w) xx = spr[id].w - 1; if (yy >= spr[id].h) yy = spr[id].h - 1;
                    float wgt = (i ? fu : 1 - fu) * (j ? fv : 1 - fv);
                    const unsigned char *p = &spr[id].px[(yy * spr[id].w + xx) * 4];
                    for (int k = 0; k < 4; k++) acc[k] += wgt * p[k];
                }
            blend(x, y, acc[0] * tr, acc[1] * tg, acc[2] * tb, acc[3] / 255.0f * ta);
        }
}
int main(int argc, char **argv) {
    // usage: intro_preview <assets dir> <out prefix> <logo w> <logo h> <tag w> <tag h> <credit w> <credit h> <intro|tune|clip> t[:fade] ...
    const char *names[INTRO_SPRITES] = {"intro_logo", "intro_tag", "intro_credit", "font_title", "font_text", "font_label", "tv_static"};
    const int fw[4] = {FONT_TITLE_W, FONT_TEXT_W, FONT_LABEL_W, 128}, fh[4] = {FONT_TITLE_H, FONT_TEXT_H, FONT_LABEL_H, 128};
    for (int i = 0; i < INTRO_SPRITES; i++) {
        char p[512];
        if (i < 3) { spr[i].w = atoi(argv[3 + i * 2]); spr[i].h = atoi(argv[4 + i * 2]); }
        else { spr[i].w = fw[i - 3]; spr[i].h = fh[i - 3]; }
        snprintf(p, sizeof(p), "%s/%s.rgba", argv[1], names[i]);
        FILE *f = fopen(p, "rb");
        spr[i].px = malloc(spr[i].w * spr[i].h * 4);
        if (!f || fread(spr[i].px, 1, spr[i].w * spr[i].h * 4, f) != (size_t)(spr[i].w * spr[i].h * 4)) { printf("cannot read %s\n", p); return 1; }
        fclose(f);
    }
    IntroOut o = {tris, sprite, part};
    const char *mode = argv[9];
    for (int a = 10; a < argc; a++) {
        float t = 0, fade = 1;
        sscanf(argv[a], "%f:%f", &t, &fade);
        // what is behind: a plain test picture standing in for the video
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                float *q = &fb[(y * W + x) * 3];
                int stripe = (x / 120) % 2;
                q[0] = 70 + stripe * 20 + y * 0.08f; q[1] = 95 + stripe * 20; q[2] = 120 - y * 0.06f;
            }
        if (!strcmp(mode, "intro")) {
            intro_draw(t, fade, &o);
        } else {
            // a channel change as the app would show it; "clip" runs video, change, wait, picture
            float tc = !strcmp(mode, "clip") ? t - 1.0f : t, ready = !strcmp(mode, "clip") ? 6.2f : 1e9f;
            TuneCard c = {56, "RAW 2001", NULL, "Mar 19, 2001", "WWF SmackDown!", "Checking what's on", -1, 0, 0};
            if (tc > 1.3f) { c.title = "WWF Raw"; c.progress = 0.41f; c.mins_in = 38; c.mins_left = 54; c.status = "Finding the server"; }
            if (tc > 2.6f) c.status = "Finding the server";
            if (tc > 4.4f) c.status = "Starting the picture";
            if (!strcmp(mode, "long")) {
                c = (TuneCard){208, "A channel with a very long name that will not fit", "A show title that is far too long to fit on one line of the board", "Episode 143 with a caf\xc3\xa9 and \xe2\x80\x9cquotes\xe2\x80\x9d \xe2\x80\x94 17-05-22 and more words to cut", "Another long title for what comes next on this channel tonight, cut as well", "1080p upload (about 8.0 Mbps): switching to HD mode...", 0.93f, 125, 7};
            }
            if (tc >= 0 && tc < ready) tune_draw(tc, &c, &o);
            else if (tc >= ready) {
                if (tc - ready < TUNE_REVEAL_S) tune_reveal(tc - ready, &o);
                float da = tc - ready < 2.0f ? 1 : 1 - (tc - ready - 2.0f) / 0.5f;
                tune_digits(56, da < 0 ? 0 : da, &o);
            }
        }
        char p[512];
        snprintf(p, sizeof(p), "%s_%02d.ppm", argv[2], a - 10);
        FILE *f = fopen(p, "wb");
        fprintf(f, "P6\n%d %d\n255\n", W, H);
        for (int i = 0; i < W * H * 3; i++) fputc((int)(fb[i] < 0 ? 0 : fb[i] > 255 ? 255 : fb[i]), f);
        fclose(f);
    }
    return 0;
}
