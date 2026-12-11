#include "hd.h"
#include "hd_logic.h"

#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdio.h>
#include <psp2/videodec.h>
#include <stdint.h>
#include <string.h>
#include <taihen.h>

void logf_(const char *fmt, ...);
int log_is_verbose(void);

/* Internal decoder entry points (exported by SceAvcodecUser; VitaSDK's
   libSceVideodec_stub has their NIDs). Declared here with plain types. */
int sceVideodecSetConfigInternal(int codec, int config);
int sceAvcdecSetDecodeMode(int codec, int mode);
int sceVideodecQueryMemSizeInternal(int codec, void *info, int x);
int sceAvcdecQueryDecoderMemSizeInternal(int codec, void *info, int x);
int sceVideodecInitLibraryWithUnmapMemInternal(int codec, void *a, void *b);
int sceAvcdecCreateDecoderInternal(int codec, void *ctrl, void *info);
int sceAvcdecDecodeAuInternal(void *ctrl, const void *au, int *picture);
int sceAvcdecDecodeGetPictureWithWorkPictureInternal(void *ctrl, void *array, void *work_array, int *picture);

/* The same kernel entry points the hooked ones lead to, through this app's own
   import table. The decoder module (SceAvcodecUser) is shared by every app, and
   a hook on one of its entry points outlives an app that crashes or is closed
   from the home screen: the entry then jumps into memory that no longer exists,
   and the next video player that calls it crashes (v22 and v23 on a normal
   channel). So the hooks are put in when the app starts and stay for its whole
   life; outside 1080p mode they pass each call on through these imports, which
   are always intact. */
int _sceVideodecQueryMemSize(uint32_t, uint32_t, uint32_t, uint32_t);
int _sceAvcdecQueryDecoderMemSize(uint32_t, uint32_t, uint32_t, uint32_t);
int _sceVideodecInitLibraryWithUnmapMem(uint32_t, uint32_t, uint32_t, uint32_t);
int _sceAvcdecCreateDecoder(uint32_t, uint32_t, uint32_t, uint32_t);
int _sceAvcdecDecode(uint32_t, uint32_t, uint32_t, uint32_t);

#define LIB_SCEAVCODEC 0xA166C96E  // SceAvcodec, imported by SceAvcodecUser
#define HOOKS 5

static const uint32_t hook_nids[HOOKS] = {
    0xAF9BDDA7,  // _sceVideodecQueryMemSize
    0x0B47EBC1,  // _sceAvcdecQueryDecoderMemSize
    0x3A8F0E2B,  // _sceVideodecInitLibraryWithUnmapMem
    0x95EF1A0C,  // _sceAvcdecCreateDecoder
    0xCDB74E5D,  // _sceAvcdecDecode
};

static SceUID hook_uid[HOOKS];
static tai_hook_ref_t hook_ref[HOOKS];
static SceUID inject_uid = -1;
static int active = 0;     // 1080p mode: the calls go to the HD decoder
static int installed = 0;  // the hooks are in place
static int picture_int = 0;

/* Every hook logs what the decoder answered, so a failure names its step. */
static unsigned decode_calls = 0, decode_errors = 0;

/* The player sizes the decoder's picture memory for the videos it expects (up
   to 720p). For 1080p it may ask for fewer reference pictures than the stream
   uses, and the decoder then refuses units with "out of memory" a few
   pictures in. Each setup call is given what a level-4 stream of that size
   may need (4 at 1080p), as VitaIPTV does. */
static void fix_init_info(void *p, const char *where) {
    SceVideodecQueryInitInfoHwAvcdec *q = p;
    if (!q || q->size != sizeof(*q)) return;
    unsigned want = hd_ref_frames(q->horizontal, q->vertical, q->numOfRefFrames);
    if (log_is_verbose()) logf_("hd: %s: %ux%u, player asked for %u reference pictures, %u streams%s", where, (unsigned)q->horizontal,
          (unsigned)q->vertical, (unsigned)q->numOfRefFrames, (unsigned)q->numOfStreams,
          want != q->numOfRefFrames ? " -> raised" : "");
    q->numOfRefFrames = want;
}
static void fix_query(void *p, const char *where) {
    SceAvcdecQueryDecoderInfo *q = p;
    if (!q) return;
    unsigned want = hd_ref_frames(q->horizontal, q->vertical, q->numOfRefFrames);
    if (log_is_verbose()) logf_("hd: %s: %ux%u, player asked for %u reference pictures -> using %u", where, (unsigned)q->horizontal,
          (unsigned)q->vertical, (unsigned)q->numOfRefFrames, want);
    q->numOfRefFrames = want;
}

static int p_query_mem(int a, void *b, int c) {
    int r1 = sceVideodecSetConfigInternal(0x1001, 2);  // 0x1001 = AVC
    int r2 = sceAvcdecSetDecodeMode(0x1001, 0x80);
    fix_init_info(b, "library memory query");
    int r = sceVideodecQueryMemSizeInternal(a, b, c);
    if (log_is_verbose()) logf_("hd: query lib memory: setconfig 0x%08X, decode mode 0x%08X, result 0x%08X, %u KB", r1, r2, r,
          c ? (unsigned)(*(const uint32_t *)c) / 1024 : 0);
    return r;
}
static int p_query_dec_mem(int a, void *b, int c) {
    fix_query(b, "decoder memory query");
    int r = sceAvcdecQueryDecoderMemSizeInternal(a, b, c);
    const SceAvcdecDecoderInfo *di = (const SceAvcdecDecoderInfo *)c;
    if (log_is_verbose()) logf_("hd: query decoder memory -> 0x%08X, picture memory %u KB", r, di ? (unsigned)di->frameMemSize / 1024 : 0);
    return r;
}
static int p_init_lib(int a, void *b, void *c) {
    fix_init_info(c, "library start");
    int r = sceVideodecInitLibraryWithUnmapMemInternal(a, b, c);
    if (log_is_verbose()) logf_("hd: init decoder library -> 0x%08X", r);
    return r;
}
static int p_create(int a, void *b, void *c) {
    fix_query(c, "decoder start");
    const SceAvcdecCtrl *ctrl = b;
    int r = sceAvcdecCreateDecoderInternal(a, b, c);
    logf_("hd: create decoder -> 0x%08X (picture memory given: %u KB)", r, ctrl ? (unsigned)ctrl->frameBuf.size / 1024 : 0);
    return r;
}

static int collect(void *ctrl, SceAvcdecArrayPicture *arr) {
    // the work-picture array must point at a real, zeroed slot (as VitaIPTV does)
    SceAvcdecPicture wp, *wpp[1] = {&wp};
    SceAvcdecArrayPicture work;
    memset(&wp, 0, sizeof(wp));
    memset(&work, 0, sizeof(work));
    work.pPicture = wpp;
    return sceAvcdecDecodeGetPictureWithWorkPictureInternal(ctrl, arr, &work, &picture_int);
}

/* The decoder calls the logic in hd_logic.c makes, bound to one player call. */
typedef struct { void *ctrl; const SceAvcdecAu *au; SceAvcdecArrayPicture *arr; } Call;
/* Running totals (microseconds), written by the player's decode thread and
   read by the main thread for the log; a torn read only blurs one log line. */
static volatile uint64_t tm_feed, tm_collect, tm_hook, tm_gap;
static volatile uint32_t tm_calls;
static uint64_t tm_last_exit;
static volatile uint32_t au_nonref, au_ref, au_unknown;

static int op_feed(void *c_) {
    Call *c = c_;
    uint64_t t0 = sceKernelGetProcessTimeWide();
    int r = sceAvcdecDecodeAuInternal(c->ctrl, c->au, &picture_int);
    tm_feed += sceKernelGetProcessTimeWide() - t0;
    return r;
}
/* The last real picture, kept as the pattern for stand-in pictures (hd_logic.h). */
static SceAvcdecPicture tmpl;
static int tmpl_ok = 0;
static uint64_t tmpl_pts = 0;
static unsigned tmpl_seg = 0;       // the segment that picture came from
static uint64_t recent_pts[3];      // times of the last units fed, newest first
static unsigned recent_n = 0;       // how many of them belong to this segment
static unsigned fake_logged = 0, fake_dup = 0, fake_black = 0, fake_refused = 0;
static uint64_t fake_window_start = 0;
static unsigned fake_window_n = 0;

static uint64_t ts64(const SceVideodecTimeStamp *t) { return ((uint64_t)t->upper << 32) | t->lower; }
static int ts_valid(const SceVideodecTimeStamp *t) { return !(t->upper == 0xFFFFFFFFu && t->lower == 0xFFFFFFFFu); }

static unsigned hs_fed(void);
static unsigned hs_pictures(void);
static unsigned hs_segments(void);
static int op_collect(void *c_, unsigned *out) {
    Call *c = c_;
    *out = 0;
    if (!c->arr) return 0;
    uint64_t t0 = sceKernelGetProcessTimeWide();
    int rc = collect(c->ctrl, c->arr);
    tm_collect += sceKernelGetProcessTimeWide() - t0;
    if (rc >= 0) *out = c->arr->numOfOutput;
    if (rc >= 0 && c->arr->numOfOutput && c->arr->pPicture && c->arr->pPicture[0]) {
        tmpl = *c->arr->pPicture[0];
        tmpl_pts = ts64(&tmpl.info.pts);
        tmpl_seg = hs_segments();
        tmpl_ok = 1;
    }
    return rc;
}
static void op_sleep(void *c_) { (void)c_; sceKernelDelayThread(1000); }

/* Stand-ins write 3 MB into the player's picture buffers, so they are made only
   while playback runs and only into (and from) frame memory the app handed out
   and has not taken back. */
static volatile int quiet = 0;
static struct { volatile uintptr_t base; volatile uint32_t size; } regions[8];
void hd_quiesce(int on) { quiet = on; }
void hd_frame_region(void *base, uint32_t size, int alive) {
    for (int i = 0; i < 8; i++) {
        if (alive ? !regions[i].size : (regions[i].size && regions[i].base == (uintptr_t)base)) {
            if (alive) { regions[i].base = (uintptr_t)base; regions[i].size = size; }
            else regions[i].size = 0;
            return;
        }
    }
}
static int in_region(const void *p, uint32_t bytes) {
    uintptr_t a = (uintptr_t)p;
    for (int i = 0; i < 8; i++) {
        uint32_t size = regions[i].size;
        uintptr_t base = regions[i].base;
        if (size && a >= base && a - base <= size && bytes <= size - (a - base)) return 1;
    }
    return 0;
}

/* A stand-in picture in the player's slot: the last real picture again when it
   is from the same segment, otherwise (right after a jump) black. Its time is
   the earliest of the units the decoder has not answered yet. */
static int op_fake(void *c_) {
    Call *c = c_;
    if (quiet || !tmpl_ok || !c->arr || !c->arr->pPicture || !c->arr->numOfElm) { fake_refused++; return 0; }
    SceAvcdecPicture *d = c->arr->pPicture[0];
    unsigned pitch = tmpl.frame.framePitch, height = tmpl.frame.frameHeight;
    int yuv = tmpl.frame.pixelType == SCE_AVCDEC_PIXELFORMAT_YUV420_RASTER || tmpl.frame.pixelType == SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER;
    if (!d || !d->frame.pPicture[0] || !yuv || !pitch || pitch > 2048 || !height || height > 1088 || !recent_n) { fake_refused++; return 0; }
    if (!in_region(d->frame.pPicture[0], pitch * height + pitch * height / 2)) { fake_refused++; return 0; }
    uint64_t now = sceKernelGetProcessTimeWide();  // never a stream of them: at most 8 in 10 s
    if (now - fake_window_start > 10000000ull) { fake_window_start = now; fake_window_n = 0; }
    if (fake_window_n >= 8) { fake_refused++; return 0; }
    fake_window_n++;
    uint64_t pts = recent_pts[0];
    for (unsigned i = 1; i < recent_n && i < 3; i++) if (recent_pts[i] < pts) pts = recent_pts[i];
    void *b0 = d->frame.pPicture[0], *b1 = d->frame.pPicture[1], *src = tmpl.frame.pPicture[0];
    uint32_t size = d->size;
    unsigned luma = pitch * height;
    int dup = tmpl_seg == hs_segments() && src && in_region(src, luma + luma / 2);  // a picture of this stretch of video exists: show it again; else black
    *d = tmpl;
    d->size = size ? size : tmpl.size;
    d->frame.pPicture[0] = b0;
    d->frame.pPicture[1] = b1;
    d->info.pts.upper = (uint32_t)(pts >> 32);
    d->info.pts.lower = (uint32_t)pts;
    if (dup) {
        if (src != b0) memcpy(b0, src, luma + luma / 2);
        fake_dup++;
    } else {
        memset(b0, 0x10, luma);
        memset((uint8_t *)b0 + luma, 0x80, luma / 2);
        fake_black++;
    }
    c->arr->numOfOutput = 1;
    if (fake_logged++ < 12)
        logf_("hd: stand-in picture %u (%s) at time %llu, after %u units and %u pictures (format 0x%X, %ux%u, slot %p)", fake_logged,
              dup ? "last picture again" : "black", (unsigned long long)pts, hs_fed(), hs_pictures(), (unsigned)tmpl.frame.pixelType, pitch, height, b0);
    return 1;
}
static HdState hs = {.ops = {op_feed, op_collect, op_sleep, op_fake}};
static unsigned hs_fed(void) { return hs.fed; }
static unsigned hs_pictures(void) { return hs.pictures; }
static unsigned hs_segments(void) { return hs.segments; }

/* A unit whose time is more than 3 s (90 kHz clock) from the one before starts a new segment: a jump. */
static uint64_t prev_pts = 0;
static int have_prev = 0;
static unsigned pts_logged = 0;
static int note_unit_time(const SceAvcdecAu *au) {
    if (!ts_valid(&au->pts)) return 0;
    uint64_t pts = ts64(&au->pts);
    int seg = 0;
    if (have_prev) {
        uint64_t d = pts > prev_pts ? pts - prev_pts : prev_pts - pts;
        seg = d > 270000;
    } else {
        seg = 1;  // the first unit of a video starts a segment too (a video played without a jump)
    }
    if ((log_is_verbose() && pts_logged < 6) || (seg && pts_logged < 14)) {
        pts_logged++;
        logf_("hd: unit time %llu (decode time %llu)%s", (unsigned long long)pts, (unsigned long long)ts64(&au->dts), seg ? ": new segment" : "");
    }
    prev_pts = pts;
    have_prev = 1;
    if (seg) recent_n = 0;
    recent_pts[2] = recent_pts[1];
    recent_pts[1] = recent_pts[0];
    recent_pts[0] = pts;
    if (recent_n < 3) recent_n++;
    return seg;
}

/* Stands in for the player's "decode" call; see hd_logic.h for the contract. */
static int p_decode(void *ctrl, const void *au_, void *array) {
    uint64_t t0 = sceKernelGetProcessTimeWide();
    if (tm_last_exit) tm_gap += t0 - tm_last_exit;
    Call c = {ctrl, au_, array};
    int has_data = c.au && c.au->es.pBuf && c.au->es.size;
    unsigned slots = (c.arr && c.arr->pPicture) ? c.arr->numOfElm : 0;
    unsigned errs = hs.errors;
    int seg = has_data ? note_unit_time(c.au) : 0;
    if (has_data) {  // pictures nothing refers to could be left out if the decoder stays too slow: how many are there?
        int nr = hd_au_nonref(c.au->es.pBuf, c.au->es.size, NULL);
        if (nr == 1) au_nonref++; else if (nr == 0) au_ref++; else au_unknown++;
    }
    int r = hd_decode_step(&hs, &c, has_data, has_data ? (unsigned)c.au->es.size : 0, slots, seg);
    decode_calls = hs.calls;
    decode_errors = hs.errors;
    if (hs.errors != errs && hs.errors <= 8) logf_("hd: call %u failed 0x%08X (%u bytes)", hs.calls, r, has_data ? (unsigned)c.au->es.size : 0);
    tm_calls++;
    tm_last_exit = sceKernelGetProcessTimeWide();
    tm_hook += tm_last_exit - t0;
    return r;
}

/* v16/v17 also hooked the player's flush, stop and free-space calls and passed
   them on to the original. The decoder module is shared by all apps, so its
   hooked entry points outlive an app that is closed from the home screen or
   crashes: on the next run "the original" was a jump into the dead app, and the
   first pass-through call crashed (v17, in p_avail). Hooks here must therefore
   never call the original, and those three are gone. */

void hd_stats(char *out, int n) {
    snprintf(out, n, "HD limit %d, fed %u, pictures %u, in flight %d, busy waits %u, handed back %u, paced %u, resync %u, empty calls %u, errors %u",
             hs.limit, hs.fed, hs.pictures, hs.in_flight, hs.busy_waits, hs.handed_back, hs.paced, hs.resync, hs.empties, hs.errors);
}

// 3: wait for every unit (v16). 4: keep one unit decoding while the player works.
void hd_set_limit(int n) { hs.limit = n; }
unsigned hd_resyncs(void) { return hs.resync; }

// Writes the trace and counters to the log (main thread).
void hd_log_stats(void) {
    static uint64_t p_t, p_feed, p_collect, p_hook, p_gap;
    static unsigned p_pics, p_fed, p_calls;
    char s[240];
    hd_trace_dump();
    hd_stats(s, sizeof(s));
    logf_("stat: %s", s);
    logf_("stat: HD stand-ins %u (%u repeats, %u black, %u not possible, %d owed), segments %u; units: %u reference, %u not referenced, %u other",
          hs.fakes, fake_dup, fake_black, fake_refused, hs.want_fake, hs.segments, (unsigned)au_ref, (unsigned)au_nonref, (unsigned)au_unknown);
    // where the time went since the last line
    uint64_t now = sceKernelGetProcessTimeWide(), feed = tm_feed, coll = tm_collect, hook = tm_hook, gap = tm_gap;
    unsigned pics = hs.pictures, fed = hs.fed, calls = tm_calls;
    if (p_t && now > p_t && pics >= p_pics && fed > p_fed && hook >= p_hook) {
        unsigned ms = (unsigned)((now - p_t) / 1000), n = fed - p_fed;
        unsigned in_call = (unsigned)((hook - p_hook) / n), f = (unsigned)((feed - p_feed) / n), cl = (unsigned)((coll - p_collect) / n);
        unsigned between = (unsigned)((gap - p_gap) / n);
        logf_("stat: HD speed %u.%u pictures/s (%u units in %u ms, %u calls); per unit: decoder call %u.%u ms (feed %u.%u, collect %u.%u, "
              "waiting %u.%u), player between calls %u.%u ms",
              ms ? (pics - p_pics) * 10000 / ms / 10 : 0, ms ? (pics - p_pics) * 10000 / ms % 10 : 0, n, ms, calls - p_calls,
              in_call / 1000, in_call % 1000 / 100, f / 1000, f % 1000 / 100, cl / 1000, cl % 1000 / 100,
              (in_call > f + cl ? in_call - f - cl : 0) / 1000, (in_call > f + cl ? in_call - f - cl : 0) % 1000 / 100,
              between / 1000, between % 1000 / 100);
    }
    p_t = now; p_feed = feed; p_collect = coll; p_hook = hook; p_gap = gap; p_pics = pics; p_fed = fed; p_calls = calls;
}

// One line for the everyday log: how fast pictures came since the last one.
void hd_log_brief(void) {
    static uint64_t b_t;
    static unsigned b_pics;
    uint64_t now = sceKernelGetProcessTimeWide();
    unsigned pics = hs.pictures, ms = b_t && now > b_t ? (unsigned)((now - b_t) / 1000) : 0;
    unsigned rate10 = ms && pics >= b_pics ? (pics - b_pics) * 10000 / ms : 0;
    logf_("stat: HD %u.%u pictures/s, %u units, %u pictures, %u stand-ins, %u errors", rate10 / 10, rate10 % 10, hs.fed, pics, hs.fakes, hs.errors);
    b_t = now;
    b_pics = pics;
}

// Call from the main thread: writes the trace entries not yet logged.
static int trace_dumped = 0;
void hd_trace_dump(void) {
    int n = hs.trace_n;
    for (; trace_dumped < n; trace_dumped++) {
        const HdTrace *t = &hs.trace[trace_dumped];
        logf_("hd: feed #%d call %u (after %u empty): %u bytes, first 0x%08X, last 0x%08X, waited %u ms, picture %d%s, in flight %d, slots %u",
              trace_dumped + 1, t->call, t->empties, t->size, t->first, t->last, t->waited, t->got == 1, t->got == 2 ? " (stand-in)" : "", t->flight, t->slots);
    }
}

/* What the hooks point at: 1080p mode or the untouched kernel call. */
static int w_query_mem(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return active ? p_query_mem((int)a, (void *)b, (int)c) : _sceVideodecQueryMemSize(a, b, c, d);
}
static int w_query_dec_mem(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return active ? p_query_dec_mem((int)a, (void *)b, (int)c) : _sceAvcdecQueryDecoderMemSize(a, b, c, d);
}
static int w_init_lib(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return active ? p_init_lib((int)a, (void *)b, (void *)c) : _sceVideodecInitLibraryWithUnmapMem(a, b, c, d);
}
static int w_create(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return active ? p_create((int)a, (void *)b, (void *)c) : _sceAvcdecCreateDecoder(a, b, c, d);
}
static int w_decode(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return active ? p_decode((void *)a, (const void *)b, (void *)c) : _sceAvcdecDecode(a, b, c, d);
}
static const void *hook_funcs[HOOKS] = {w_query_mem, w_query_dec_mem, w_init_lib, w_create, w_decode};

int hd_install(void) {
    if (installed) return 1;
    int ok = 1, stale = 0;
    for (int i = 0; i < HOOKS; i++) {
        hook_uid[i] = taiHookFunctionImport(&hook_ref[i], "SceAvcodecUser", LIB_SCEAVCODEC, hook_nids[i], hook_funcs[i]);
        if (hook_uid[i] < 0) {
            logf_("hd: hook %d (0x%08X) failed 0x%08X", i, hook_nids[i], hook_uid[i]);
            ok = 0;
        }
    }
    if (!ok) {
        for (int i = 0; i < HOOKS; i++) {
            if (hook_uid[i] >= 0) taiHookRelease(hook_uid[i], hook_ref[i]);
            hook_uid[i] = -1;
        }
        logf_("hd: decoder hooks not installed");
        return 0;
    }
    // What each entry point held before: a system-call stub (E300....), or a left-over jump (E51FF004) from an earlier run.
    for (int i = 0; i < HOOKS; i++) {
        const struct _tai_hook_user *u = (const struct _tai_hook_user *)hook_ref[i];
        const uint8_t *o = u ? (const uint8_t *)((uintptr_t)u->old & ~(uintptr_t)1) : NULL;
        if (!o) continue;
        if (o[3] == 0xE5 && o[2] == 0x1F && o[1] == 0xF0 && o[0] == 0x04) stale++;
        if (log_is_verbose()) logf_("hd: entry %d held %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X", i,
              o[3], o[2], o[1], o[0], o[7], o[6], o[5], o[4], o[11], o[10], o[9], o[8], o[15], o[14], o[13], o[12]);
    }
    installed = 1;
    if (stale) logf_("hd: %d of %d decoder entries were left pointing into an earlier run; this app now answers them itself "
                     "(other video apps need a restart of the Vita)", stale, HOOKS);
    else logf_("hd: decoder hooks installed, entries were clean");
    return 1;
}

void hd_uninstall(void) {
    if (!installed) return;
    hd_disable();
    for (int i = 0; i < HOOKS; i++) {
        if (hook_uid[i] >= 0) taiHookRelease(hook_uid[i], hook_ref[i]);
        hook_uid[i] = -1;
    }
    installed = 0;
    logf_("hd: decoder hooks removed");
}

/* The patch: at SceAvPlayer seg0+0xC2A6, "cmp.w lr, #imm" gets a higher limit.
   Only applied if the original bytes are that same instruction. */
#define PATCH_OFFSET 0xC2A6
static const uint8_t patch_bytes[4] = {0xBE, 0xF5, 0x80, 0x5F};

static int looks_like_cmp_lr(const uint8_t *b) {
    // Thumb-2 CMP.W LR, #imm: hw1 = 1111 0i01 1011 1110, hw2 = 0iii 1111 iiii iiii
    return b[0] == 0xBE && (b[1] & 0xFB) == 0xF1 && (b[3] & 0x8F) == 0x0F;
}

int hd_enable(void) {
    if (active) return 1;
    decode_calls = decode_errors = 0;
    hd_state_reset(&hs);
    hs.limit = HD_LIMIT_FAST;  // v21: 30 pictures a second this way, 22-25 when every picture was waited for
    quiet = 0;
    tmpl_ok = 0;
    tmpl_seg = 0;
    au_nonref = au_ref = au_unknown = 0;
    have_prev = 0;
    recent_n = 0;
    pts_logged = fake_logged = fake_dup = fake_black = fake_refused = 0;
    fake_window_n = 0;
    trace_dumped = 0;
    tai_module_info_t info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int r = taiGetModuleInfo("SceAvPlayer", &info);
    if (r < 0) {
        logf_("hd: SceAvPlayer not found (0x%08X)", r);
        return 0;
    }
    SceKernelModuleInfo mi;
    memset(&mi, 0, sizeof(mi));
    mi.size = sizeof(mi);
    r = sceKernelGetModuleInfo(info.modid, &mi);
    if (r < 0 || !mi.segments[0].vaddr || mi.segments[0].memsz < PATCH_OFFSET + 4) {
        logf_("hd: can't read SceAvPlayer segment (0x%08X)", r);
        return 0;
    }
    const uint8_t *site = (const uint8_t *)mi.segments[0].vaddr + PATCH_OFFSET;
    if (log_is_verbose()) logf_("hd: SceAvPlayer nid 0x%08X, bytes at +0x%X: %02X %02X %02X %02X", info.module_nid, PATCH_OFFSET,
          site[0], site[1], site[2], site[3]);
    if (!looks_like_cmp_lr(site)) {
        logf_("hd: unexpected instruction, not patching (1080p stays off)");
        return 0;
    }

    if (!hd_install()) return 0;
    inject_uid = taiInjectData(info.modid, 0, PATCH_OFFSET, patch_bytes, sizeof(patch_bytes));
    if (inject_uid < 0) {
        logf_("hd: patch failed 0x%08X", inject_uid);
        return 0;
    }
    active = 1;
    logf_("hd: 1080p mode on");
    return 1;
}

void hd_disable(void) {
    if (!active) return;
    active = 0;  // the hooks stay and pass calls through again
    if (inject_uid >= 0) taiInjectRelease(inject_uid);
    inject_uid = -1;
    logf_("hd: 1080p mode off");
}

int hd_active(void) { return active; }
