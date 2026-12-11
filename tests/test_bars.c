#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bars.h"
#define W 1920
#define H 1088
static uint8_t y[W * H];
static unsigned seed = 7;
static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 16; }
// picture between columns l and W-r; sides: 0 black, 1 noisy black. lit = content brightness mode
static void make(int l, int r, int noisy, int mode) {
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++) {
            uint8_t v;
            if (i < l || i >= W - r) v = noisy ? 16 + rnd() % 10 : 16;
            else if (mode == 0) v = 60 + rnd() % 150;                               // normal content
            else if (mode == 1) v = (i > W * 4 / 10 && i < W * 6 / 10) ? 180 : 18;  // spotlight in the middle
            else v = 16 + rnd() % 6;                                                // dark scene
            y[j * W + i] = v;
        }
}
#define CHECK(c, m) do { if (!(c)) { printf("FAILED: %s\n", m); return 1; } } while (0)
int main(void) {
    Bars b; int x, cw;
    bars_reset(&b);
    make(240, 240, 0, 0);
    for (int i = 0; i < BARS_ON_AFTER - 1; i++) bars_feed(&b, y, W, H, W);
    CHECK(!b.on, "bars believed too early");
    CHECK(bars_feed(&b, y, W, H, W) == 1 && b.on, "bars not found");
    bars_rect(&b, W, &x, &cw);
    printf("clean bars: left %d right %d -> show x %d width %d\n", b.left, b.right, x, cw);
    CHECK(b.left == 240 && b.right == 240 && x == 242 && cw == 1436, "wrong widths");

    bars_reset(&b); make(243, 238, 1, 0);
    for (int i = 0; i < BARS_ON_AFTER; i++) bars_feed(&b, y, W, H, W);
    printf("noisy uneven bars: left %d right %d\n", b.left, b.right);
    CHECK(b.on && b.left == 243 && b.right == 238, "noisy bars");

    bars_reset(&b); make(0, 0, 0, 0);
    for (int i = 0; i < 100; i++) bars_feed(&b, y, W, H, W);
    CHECK(!b.on, "bars found in a full-width picture");

    bars_reset(&b); make(0, 0, 0, 2);
    for (int i = 0; i < 100; i++) bars_feed(&b, y, W, H, W);
    CHECK(!b.on && b.usable == 0, "a dark picture was used");

    // dark-sided scene first (bars look wider), then normal content: narrowest wins
    bars_reset(&b); make(240, 240, 0, 1);
    for (int i = 0; i < 10; i++) bars_feed(&b, y, W, H, W);
    make(240, 240, 0, 0);
    for (int i = 0; i < 20; i++) bars_feed(&b, y, W, H, W);
    printf("spotlight then content: left %d right %d\n", b.left, b.right);
    CHECK(b.on && b.left == 240 && b.right == 240, "narrowest bar not kept");

    // bars on, dark pictures don't drop them, widescreen content does after BARS_OFF_AFTER
    make(240, 240, 0, 2);
    for (int i = 0; i < 50; i++) bars_feed(&b, y, W, H, W);
    CHECK(b.on, "dark pictures dropped the bars");
    make(0, 0, 0, 0);
    for (int i = 0; i < BARS_OFF_AFTER - 1; i++) bars_feed(&b, y, W, H, W);
    CHECK(b.on, "bars dropped too early");
    CHECK(bars_feed(&b, y, W, H, W) == 1 && !b.on, "bars not dropped for a full-width picture");

    // preset from an earlier visit; one-sided bar is not a pair of bars
    bars_preset(&b, 240, 240);
    bars_rect(&b, W, &x, &cw);
    CHECK(b.on && cw == 1436, "preset");
    bars_reset(&b); make(240, 0, 0, 0);
    for (int i = 0; i < 100; i++) bars_feed(&b, y, W, H, W);
    CHECK(!b.on, "one-sided bar accepted");

    // small picture (SD size), no bars
    bars_reset(&b);
    static uint8_t s[640 * 480];
    for (int i = 0; i < 640 * 480; i++) s[i] = 60 + rnd() % 100;
    for (int i = 0; i < 100; i++) bars_feed(&b, s, 640, 480, 640);
    CHECK(!b.on, "bars in SD picture");
    printf("bars tests passed\n");
    return 0;
}
