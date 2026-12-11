// Runs the HD hook's pacing logic against a simulated decoder that behaves like
// the Vita's did in the v13 log: it decodes one unit every 25 ms, holds pictures
// until they are collected, and refuses a unit ("out of memory") when five are
// undelivered. The simulated player feeds as fast as the hook lets it.
#include "hd_logic.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DECODE_MS 25
static int CAP = 5;       // units fed and not yet collected before the decoder refuses
static int PLAYER_MS = 0; // time the player takes between two calls
#define QUEUE 3    // undecoded units it will hold (beyond that: ES full)
#define REORDER 2

typedef struct {
    int now;                 // ms
    int fed, decoded, collected;
    int busy_until;          // time the unit being decoded finishes
    int flushes;
    int cur;                 // unit the player is offering
    int accepted[4000];
} Sim;

static void advance(Sim *m) {
    while (m->decoded < m->fed && m->now >= m->busy_until) {
        m->decoded++;
        if (m->decoded < m->fed) m->busy_until += DECODE_MS;
    }
}
static int op_feed(void *c) {
    Sim *m = c;
    advance(m);
    if (m->fed - m->collected >= CAP) return (int)HD_NO_PIC_MEM;
    if (m->fed - m->decoded >= QUEUE) return (int)HD_ES_FULL;
    if (m->fed == m->decoded) m->busy_until = m->now + DECODE_MS;
    m->accepted[m->cur]++;
    m->fed++;
    return 0;
}
static int op_collect(void *c, unsigned *out) {
    Sim *m = c;
    advance(m);
    *out = 0;
    if (m->collected < m->decoded - REORDER) { m->collected++; *out = 1; }
    return 0;
}
static void op_sleep(void *c) { ((Sim *)c)->now++; }

static void run(const char *name, int units, int flush_at, int expect_ok, int switch_at) {
    Sim m;
    memset(&m, 0, sizeof m);
    HdState s;
    memset(&s, 0, sizeof s);
    s.ops = (HdOps){op_feed, op_collect, op_sleep, 0};
    int fatal = 0, pictures = 0, calls = 0;
    while (m.cur < units && calls < 200000) {
        calls++;
        if (m.cur == switch_at) s.limit = 4;             // the app: steady playback, keep one unit queued
        unsigned before = s.pictures;
        int r = hd_decode_step(&s, &m, 1, 1000, 1, 0);
        pictures += (int)(s.pictures - before);
        if (r == 0) { m.cur++; m.now += PLAYER_MS; }
        else if ((unsigned)r == HD_ES_FULL) {            // player keeps the unit; often makes an empty call
            before = s.pictures;
            hd_decode_step(&s, &m, 0, 0, 1, 0);
            pictures += (int)(s.pictures - before);
        } else { fatal++; m.cur++; }                    // the real player gives up on the unit
        if (m.cur == flush_at && !m.flushes) {          // a seek: the decoder drops everything it holds
            m.flushes = 1;
            m.collected = m.decoded = m.fed;
        }
    }
    for (int i = 0; i < 400 && pictures < m.fed - REORDER; i++) {   // the tail
        unsigned before = s.pictures;
        hd_decode_step(&s, &m, 0, 0, 1, 0);
        pictures += (int)(s.pictures - before);
    }
    int lost = 0, dup = 0;
    for (int i = 0; i < units; i++) { if (!m.accepted[i]) lost++; if (m.accepted[i] > 1) dup++; }
    double fps = m.now ? units * 1000.0 / m.now : 0;
    printf("%-28s units %d: lost %d, twice %d, fatal %d, pictures %d, %.1f units/s, handed back %u, paced %u, resync %u, busy waits %u\n",
           name, units, lost, dup, fatal, pictures, fps, s.handed_back, s.paced, s.resync, s.busy_waits);
    if (expect_ok) {
        assert(lost == 0 && dup == 0 && fatal == 0);
        assert(fps > 36.0);                              // close to the decoder's own 40 a second
        assert(m.cur == units);
    }
}


/* ---- The player as the v19 log showed it, against a decoder that hands pictures
   out the way the HD firmware does. The player keeps at most three units in the
   decoder without a picture back; at three it only polls with empty calls. The
   decoder decodes one unit every 25 ms; after a keyframe it gives nothing until
   `need` units of that group are decoded (3 = I P b, 4 = I P B-ref b, 5 = worse),
   then one picture per unit; a keyframe releases everything older. ---- */
#define UNITS2 4000
#define COLLECT_MS 7   // v20 log: 6.6 ms to collect a picture
typedef struct {
    int now, fed, decoded, collected, busy_until;
    int group_start[UNITS2], need[UNITS2];   // per unit: where its group began, what that group needs
    int ready;                               // pictures that may be collected (index < ready)
    int fakes, cur, last_real;
    int order_ok;
} Sim2;
static int GROUP = 60;
static void advance2(Sim2 *m) {
    while (m->decoded < m->fed && m->now >= m->busy_until) {
        int n = m->decoded++;
        int gs = m->group_start[n];
        if (n == gs && gs > m->ready) m->ready = gs;             // a keyframe lets everything older out
        int upto = n + 1 - (m->need[n] - 1);                     // of this group: all but the last need-1
        if (upto > gs && upto > m->ready) m->ready = upto;
        if (m->decoded < m->fed) m->busy_until += DECODE_MS;
    }
}
static int op_feed2(void *c) {
    Sim2 *m = c;
    advance2(m);
    if (m->fed - m->decoded >= QUEUE) return (int)HD_ES_FULL;
    if (m->fed == m->decoded) m->busy_until = m->now + DECODE_MS;
    assert(m->fed == m->cur);                                     // each unit once, in order
    m->fed++;
    return 0;
}
static int op_collect2(void *c, unsigned *out) {
    Sim2 *m = c;
    advance2(m);
    *out = 0;
    if (m->collected < m->ready) { m->last_real = m->collected++; *out = 1; m->now += COLLECT_MS; }  // the copy takes time; decoding goes on
    return 0;
}
static void op_sleep2(void *c) { ((Sim2 *)c)->now++; }
static int op_fake2(void *c) { ((Sim2 *)c)->fakes++; return 1; }

static double run_cap(const char *name, int units, int with_fakes, int limit, int seed, int max_need, int expect_done) {
    static Sim2 m;
    memset(&m, 0, sizeof m);
    unsigned r = (unsigned)seed;
    for (int i = 0, gs = 0, nd = 3; i < units; i++) {
        if (i % GROUP == 0) { gs = i; r = r * 1103515245u + 12345u; nd = 3 + (int)((r >> 16) % (unsigned)(max_need - 2)); }
        m.group_start[i] = gs;
        m.need[i] = nd;
    }
    HdState s;
    memset(&s, 0, sizeof s);
    s.ops = (HdOps){op_feed2, op_collect2, op_sleep2, with_fakes ? op_fake2 : 0};
    s.limit = limit;
    int outstanding = 0, calls = 0, got_total = 0, max_fake_run = 0, fake_run = 0;
    while (m.collected < units - 5 && calls < 400000) {
        calls++;
        unsigned pics = s.pictures, fakes = s.fakes;
        int data = outstanding < 3 && m.cur < units;             // the player's own limit
        if (data) m.now += PLAYER_MS;
        int rr = hd_decode_step(&s, &m, data, 1000, 1, data && m.cur == 0);
        assert(rr == 0 || (unsigned)rr == HD_ES_FULL);
        if (data && rr == 0) { m.cur++; outstanding++; }
        int back = (int)(s.pictures - pics) + (int)(s.fakes - fakes);
        assert(back <= 1);                                        // one picture a call at most
        if (back) outstanding--;
        if (s.fakes != fakes) { if (++fake_run > max_fake_run) max_fake_run = fake_run; }
        else if (s.pictures != pics) fake_run = 0;
        got_total += (int)(s.pictures - pics);
        if (m.now > units * 200) break;                          // stuck
    }
    int done = m.collected >= units - 5;
    double fps = m.now ? m.collected * 1000.0 / m.now : 0;
    printf("%-40s %s: %d of %d pictures, %.1f a second, stand-ins %u (most in a row %d), segments %u\n", name,
           done ? "played" : "STUCK", m.collected, units, fps, s.fakes, max_fake_run, s.segments);
    assert(got_total == m.collected);                             // every real picture went to the player exactly once
    if (expect_done) { assert(done); assert(s.fakes <= 6); assert(max_fake_run <= HD_FAKE_CHAIN_MAX); }
    else assert(!done);
    return fps;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    run("steady playback", 900, -1, 1, -1);
    run("with a seek at unit 300", 900, 300, 1, -1);
    PLAYER_MS = 15;  // the device: the player needs time between calls; the decoder must not idle meanwhile
    run("player 15 ms, limit 3", 900, -1, 0, -1);          // v16: about 25 a second
    run("player 15 ms, limit 4 from unit 60", 1800, -1, 1, 60);
    run("the same with a seek before", 1800, 30, 1, 60);
    CAP = 4;         // a decoder that refuses one unit earlier: nothing may be lost
    run("tighter picture memory", 1800, 30, 1, 60);
    CAP = 5; PLAYER_MS = 0;
    {
        static const unsigned char lp_ref[] = {0,0,0,2, 0x09,0xF0, 0,0,0,3, 0x65,1,2};
        static const unsigned char lp_non[] = {0,0,0,2, 0x06,0x05, 0,0,0,3, 0x01,1,2};
        static const unsigned char ab_ref[] = {0,0,0,1, 0x67,1, 0,0,1, 0x41,9,9};
        static const unsigned char ab_non[] = {0,0,1, 0x09,0x10, 0,0,0,1, 0x01,9,9};
        static const unsigned char no_pic[] = {0,0,0,1, 0x67,1,2,3};
        int ab = -1;
        assert(hd_au_nonref(lp_ref, sizeof lp_ref, &ab) == 0 && ab == 0);
        assert(hd_au_nonref(lp_non, sizeof lp_non, &ab) == 1 && ab == 0);
        assert(hd_au_nonref(ab_ref, sizeof ab_ref, &ab) == 0 && ab == 1);
        assert(hd_au_nonref(ab_non, sizeof ab_non, &ab) == 1 && ab == 1);
        assert(hd_au_nonref(no_pic, sizeof no_pic, &ab) == -1);
        assert(hd_au_nonref(0, 0, &ab) == -1);
    }
    assert(hd_ref_frames(1920, 1088, 2) == 4 && hd_ref_frames(1920, 1080, 4) == 4 && hd_ref_frames(1920, 1088, 6) == 6);
    assert(hd_ref_frames(1280, 720, 3) == 9 && hd_ref_frames(640, 480, 1) == 16 && hd_ref_frames(0, 0, 3) == 3);
    PLAYER_MS = 0;   // the v20 log: the player takes no time between calls
    run_cap("v19: no stand-ins, groups need 3", 1500, 0, 3, 1, 3, 1);      // the v16 run: plays, slowly
    run_cap("v19: no stand-ins, some groups need 4", 1500, 0, 3, 1, 4, 0); // the v19 freeze
    double a = run_cap("v20: stand-ins, limit 3, need up to 4", 3000, 1, 3, 1, 4, 1);
    double b = run_cap("v21: stand-ins, limit 6, need up to 4", 3000, 1, 6, 1, 4, 1);
    run_cap("v21: stand-ins, limit 6, need up to 5", 3000, 1, 6, 7, 5, 1);
    run_cap("v21: stand-ins, limit 6, groups need 3", 3000, 1, 6, 3, 3, 1);
    for (int seed = 10; seed < 40; seed++) run_cap("  (random groups)", 1800, 1, 6, seed, 5, 1);
    assert(b > 36.0 && a > 24.0);                                 // fed ahead, the decoder works while a picture is collected
    PLAYER_MS = 15;
    assert(run_cap("v21 with a slow player (15 ms)", 3000, 1, 6, 1, 4, 1) > 28.0);
    PLAYER_MS = 0;
    puts("hd logic tests passed");
    return 0;
}
