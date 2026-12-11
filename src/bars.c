#include "bars.h"

#define ROWS 12
#define BLACK_MAX 32    // video black is 16; allow some noise
#define BRIGHT_MIN 56   // a picture needs this somewhere in the middle to count
#define STEP 4

void bars_reset(Bars *b) {
    b->on = 0; b->left = b->right = 0; b->yes = b->no = 0; b->run_l = b->run_r = 0;
    b->checked = b->usable = 0;
}

void bars_preset(Bars *b, int left, int right) {
    bars_reset(b);
    if (left > 0 && right > 0) { b->on = 1; b->left = left; b->right = right; b->yes = BARS_ON_AFTER; b->run_l = left; b->run_r = right; }
}

// First column from the given side (dir +1 from the left, -1 from the right) that
// is not black on any of the sampled rows, as a distance from that edge.
static int edge_scan(const uint8_t *y, int w, int stride, const int *rows, int limit, int dir) {
    int d;
    for (d = 0; d < limit; d += STEP) {
        int x = dir > 0 ? d : w - 1 - d;
        for (int r = 0; r < ROWS; r++)
            if (y[rows[r] * stride + x] > BLACK_MAX) goto found;
    }
    return limit;
found:
    // the bar ends somewhere in the last step: look at the columns in between
    for (int e = d - STEP + 1; e < d; e++) {
        if (e < 0) continue;
        int x = dir > 0 ? e : w - 1 - e;
        for (int r = 0; r < ROWS; r++)
            if (y[rows[r] * stride + x] > BLACK_MAX) return e;
    }
    return d;
}

int bars_feed(Bars *b, const uint8_t *y, int w, int h, int stride) {
    if (!y || w < 64 || h < 64) return 0;
    int rows[ROWS];
    for (int r = 0; r < ROWS; r++) rows[r] = h * 15 / 100 + (h * 70 / 100) * r / (ROWS - 1);
    b->checked++;

    // A dark picture says nothing about bars.
    int bright = 0, total = 0;
    for (int r = 0; r < ROWS; r++)
        for (int x = w * 3 / 10; x < w * 7 / 10; x += w / 40) {
            total++;
            if (y[rows[r] * stride + x] >= BRIGHT_MIN) bright++;
        }
    if (bright * 8 < total) return 0;
    b->usable++;

    int limit = w / 4, min_bar = w / 25;
    int l = edge_scan(y, w, stride, rows, limit, +1);
    int r = edge_scan(y, w, stride, rows, limit, -1);
    int was = b->on;

    if (l >= min_bar && r >= min_bar) {
        // A dark scene can make a bar look wider than it is, never narrower:
        // keep the narrowest seen in this run.
        if (b->yes == 0 || l < b->run_l) b->run_l = l;
        if (b->yes == 0 || r < b->run_r) b->run_r = r;
        if (b->yes < 1000000) b->yes++;
        b->no = 0;
        if (b->yes >= BARS_ON_AFTER) {
            b->on = 1;
            b->left = b->run_l;
            b->right = b->run_r;
        }
    } else {
        b->no++;
        if (b->no >= BARS_OFF_AFTER) { b->on = 0; b->yes = 0; }
    }
    return was != b->on;
}

void bars_rect(const Bars *b, int w, int *x, int *cw) {
    if (!b->on || b->left + b->right + 8 >= w) { *x = 0; *cw = w; return; }
    // two pixels inside the edge, where the upscaled picture fades into the bar
    *x = b->left + 2;
    *cw = w - b->left - b->right - 4;
}
