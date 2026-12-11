// Start-up animation: an arena, a ring and the title slamming in. Platform-free:
// it only produces coloured triangles and three text pictures, so the same code
// can be drawn on the build machine to look at it.
#ifndef INTRO_H
#define INTRO_H
#include <stdint.h>

typedef struct { float x, y; uint32_t rgba; } IntroVtx;  // r | g<<8 | b<<16 | a<<24

enum { INTRO_LOGO, INTRO_TAG, INTRO_CREDIT, INTRO_FONT_TITLE, INTRO_FONT_TEXT, INTRO_FONT_LABEL, INTRO_NOISE, INTRO_SPRITES };

typedef struct {
    void (*tris)(const IntroVtx *v, int n);  // n vertices, three per triangle
    void (*sprite)(int id, float cx, float cy, float sx, float sy, float alpha);  // centred
    // a rectangle of picture `id` drawn into a rectangle of the screen, multiplied by a colour
    void (*part)(int id, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, uint32_t rgba);
} IntroOut;

/* Channel change, in the manner of an old cable box: snow, the channel number in
   green, then the arena again with a board over the ring saying what is on. */
typedef struct {
    int number;            // channel number
    const char *chan;      // its name
    const char *title;     // the show (NULL or "" while the schedule is still being fetched)
    const char *episode;
    const char *next;      // what follows
    const char *status;    // what the app is doing right now
    float progress;        // 0..1 through the show, negative when not known
    int mins_in, mins_left;
} TuneCard;
#define TUNE_REVEAL_S 0.30f
void tune_draw(float t, const TuneCard *c, const IntroOut *out);   // t: seconds since the channel change
void tune_reveal(float t, const IntroOut *out);                    // snow clearing off the picture; t: seconds since it was ready
void tune_digits(int number, float alpha, const IntroOut *out);    // just the green number, over the picture

#define INTRO_MIN_S 3.8f   // the scripted part; after it the scene idles until the channel is ready
#define INTRO_FADE_S 0.45f

// t: seconds since the start. fade: 1 = fully shown, 0 = gone.
void intro_draw(float t, float fade, const IntroOut *out);
#endif
