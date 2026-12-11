// Finds black bars at the left and right of a video picture (a 4:3 show stored
// in a widescreen file). Platform-free so it can be tested on the build machine.
#ifndef BARS_H
#define BARS_H
#include <stdint.h>

#define BARS_ON_AFTER 24   // usable pictures in a row with bars before they are believed
#define BARS_OFF_AFTER 6   // usable pictures in a row without bars before they are dropped

typedef struct {
    int on;          // 1 = bars believed present
    int left, right; // bar widths in pixels (valid while on, or while a run is building)
    int yes, no;     // runs of usable pictures with / without bars
    int run_l, run_r;
    unsigned checked, usable;
} Bars;

void bars_reset(Bars *b);
// Start from what an earlier visit to the same channel found.
void bars_preset(Bars *b, int left, int right);
// Look at one picture's brightness plane. Returns 1 when `on` changed.
int bars_feed(Bars *b, const uint8_t *y, int w, int h, int stride);
// The part of the picture to show: x offset and width.
void bars_rect(const Bars *b, int w, int *x, int *cw);
#endif
