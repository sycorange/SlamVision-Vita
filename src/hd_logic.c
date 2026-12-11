#include "hd_logic.h"
#include <string.h>

void hd_state_reset(HdState *s) {
    HdOps ops = s->ops;
    int limit = s->limit;
    memset(s, 0, sizeof(*s));
    s->ops = ops;
    s->limit = limit;
}

unsigned hd_ref_frames(unsigned w, unsigned h, unsigned asked) {
    unsigned mbs = ((w + 15) / 16) * ((h + 15) / 16);
    if (!mbs || w > 4096 || h > 4096) return asked;  // not a size we understand: leave it
    unsigned cap = 32768 / mbs;
    if (cap > 16) cap = 16;
    if (cap < 1) cap = 1;
    return asked > cap ? asked : cap;
}

static int busy(int ra) { return (unsigned)ra == HD_ES_FULL || (unsigned)ra == HD_NO_PIC_MEM; }

static int try_fake(HdState *s, void *call, unsigned slots) {
    if (!slots || !s->ops.fake || s->fake_chain >= HD_FAKE_CHAIN_MAX) return 0;
    if (s->fake_chain && s->fed == s->fed_at_fake) return 0;  // nothing fed since the last one: it did not help
    if (!s->ops.fake(call)) return 0;
    s->fakes++;
    s->seg_fakes++;
    s->fake_chain++;
    s->fed_at_fake = s->fed;
    return 1;
}

static void real_picture(HdState *s) {
    s->pictures++;
    if (s->in_flight > 0) s->in_flight--;
    s->fake_chain = 0;
    s->fed_since_pic = 0;
    s->empty_wait = 0;
}

int hd_decode_step(HdState *s, void *call, int has_data, unsigned size, unsigned slots, int new_segment) {
    int got = 0, faked = 0, rc = 0, ra = 0, first = 0, waited = 0;
    unsigned out = 0;
    s->calls++;
    if (!slots) s->no_slot++;
    if (!has_data) {
        s->empties++;
        s->empties_since++;
        rc = s->ops.collect(call, &out);
        if (rc < 0) { s->errors++; return rc; }
        if (out > 0) { real_picture(s); return 0; }
        s->ops.sleep_1ms(call);  // nothing ready yet: don't spin
        if (++s->empty_wait >= HD_STALL_MS) {  // the player is waiting for a picture the decoder won't give yet
            s->empty_wait = 0;
            if (s->fed_since_pic) try_fake(s, call, slots);
        }
        return 0;
    }

    s->empty_wait = 0;
    if (new_segment) {  // after a jump the decoder is empty
        s->segments++;
        s->in_flight = 0;
        s->fake_chain = 0;
        s->seg_fakes = 0;
        s->want_fake = HD_SEG_STANDINS;
    }
    first = ra = s->ops.feed(call);
    while (busy(ra)) {
        s->busy_waits++;
        if (!got) {
            rc = s->ops.collect(call, &out);
            if (rc < 0) break;
            if (out > 0) {
                got = 1;
                ra = s->ops.feed(call);
                continue;
            }
        }
        if (waited >= (got ? 40 : 80)) break;
        s->ops.sleep_1ms(call);
        waited++;
        ra = s->ops.feed(call);
    }
    int accepted = rc >= 0 && (ra >= 0 || (unsigned)ra == HD_SOFT_INVALID);
    if (accepted) {
        s->fed++;
        s->in_flight++;
        s->fed_since_pic++;
        if (!got) {
            rc = s->ops.collect(call, &out);
            got = rc >= 0 && out > 0;
            if (rc >= 0 && !got && s->want_fake) faked = try_fake(s, call, slots);  // not possible yet (no picture to copy): owed still
            if (faked) s->want_fake--;
            if (!faked && rc >= 0 && !got && s->in_flight >= (s->limit > 0 ? s->limit : HD_LIMIT_DEFAULT)) {  // enough queued: wait for a picture
                s->paced++;
                for (int i = 0; i < 90 && !got; i++) {
                    s->ops.sleep_1ms(call);
                    waited++;
                    rc = s->ops.collect(call, &out);
                    if (rc < 0) break;
                    got = out > 0;
                }
                if (rc >= 0 && !got) {  // a seek emptied the decoder, or it wants more units first
                    s->in_flight = 1;
                    s->resync++;
                    faked = try_fake(s, call, slots);
                    if (faked && s->want_fake > 0) s->want_fake--;
                }
            }
        }
    }
    if (got) real_picture(s);
    if (s->trace_n < HD_TRACE_MAX) {
        HdTrace *t = &s->trace[s->trace_n];
        t->call = s->calls; t->size = size; t->empties = s->empties_since;
        t->first = first; t->last = ra; t->waited = (unsigned short)waited; t->got = (unsigned char)(got ? 1 : faked ? 2 : 0);
        t->flight = (unsigned char)s->in_flight;
        t->slots = (unsigned char)(slots > 255 ? 255 : slots);
        s->trace_n++;
    }
    s->empties_since = 0;
    if (rc < 0) { s->errors++; return rc; }
    if (busy(ra)) { s->handed_back++; return (int)HD_ES_FULL; }  // the player keeps the unit
    if (!accepted) { s->errors++; return ra; }
    return 0;
}

static int nal_verdict(unsigned char hdr, int *seen) {
    int type = hdr & 31;
    if (type != 1 && type != 5) return -1;  // not picture data
    *seen = 1;
    return (hdr >> 5) & 3 ? 0 : 1;
}

int hd_au_nonref(const unsigned char *p, unsigned n, int *annexb) {
    int seen = 0;
    if (annexb) *annexb = 0;
    if (!p || n < 5) return -1;
    // length-prefixed (4-byte sizes) if the sizes add up exactly
    unsigned o = 0;
    int ok = 1;
    while (o + 4 <= n) {
        unsigned len = ((unsigned)p[o] << 24) | (p[o + 1] << 16) | (p[o + 2] << 8) | p[o + 3];
        if (!len || len > n - o - 4) { ok = 0; break; }
        o += 4 + len;
    }
    if (ok && o == n) {
        for (o = 0; o + 4 < n;) {
            unsigned len = ((unsigned)p[o] << 24) | (p[o + 1] << 16) | (p[o + 2] << 8) | p[o + 3];
            int v = nal_verdict(p[o + 4], &seen);
            if (v >= 0) return v;  // all slices of a picture share the flag
            o += 4 + len;
        }
        return -1;
    }
    if (annexb) *annexb = 1;
    for (o = 0; o + 3 < n; o++) {
        if (p[o] == 0 && p[o + 1] == 0 && p[o + 2] == 1) {
            int v = nal_verdict(p[o + 3], &seen);
            if (v >= 0) return v;
            o += 3;
        }
    }
    return -1;
}
