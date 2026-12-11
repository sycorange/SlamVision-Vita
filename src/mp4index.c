#include "mp4index.h"
#include <string.h>

static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t rd64(const uint8_t *p) { return ((uint64_t)rd32(p) << 32) | rd32(p + 4); }

// A box's payload inside [from, to). Returns 1 when a box of that type is found.
static int child(const uint8_t *b, uint32_t from, uint32_t to, const char *type, uint32_t *pfrom, uint32_t *pto, uint32_t *next) {
    uint32_t p = from;
    while (p + 8 <= to) {
        uint64_t size = rd32(b + p);
        uint32_t hdr = 8;
        if (size == 1) {
            if (p + 16 > to) return 0;
            size = rd64(b + p + 8);
            hdr = 16;
        } else if (size == 0) {
            size = to - p;
        }
        if (size < hdr || size > (uint64_t)(to - p)) return 0;
        if (!memcmp(b + p + 4, type, 4)) {
            *pfrom = p + hdr;
            *pto = p + (uint32_t)size;
            if (next) *next = p + (uint32_t)size;
            return 1;
        }
        p += (uint32_t)size;
    }
    return 0;
}

typedef struct { uint32_t from, to, count; } Table;

// A table box: version/flags, then (for most) an entry count.
static int table(const uint8_t *b, uint32_t sf, uint32_t st, const char *type, uint32_t head, uint32_t entry, Table *t) {
    uint32_t f, e;
    if (!child(b, sf, st, type, &f, &e, NULL) || e - f < head) return 0;
    t->count = rd32(b + f + head - 4);
    t->from = f + head;
    t->to = e;
    if (entry && (uint64_t)t->count * entry > (uint64_t)(e - t->from)) return 0;
    return 1;
}

int mp4_keyframe_pos(const uint8_t *b, uint32_t n, uint64_t t_ms, uint64_t *pos, uint64_t *key_ms) {
    uint32_t mf, mt;
    if (n < 16 || !child(b, 0, n, "moov", &mf, &mt, NULL)) return 0;
    uint32_t at = mf, tf, tt, next;
    while (child(b, at, mt, "trak", &tf, &tt, &next)) {
        at = next;
        uint32_t df, dt, hf, ht, hdf, hdt, nf, nt, sf, st;
        if (!child(b, tf, tt, "mdia", &df, &dt, NULL)) continue;
        if (!child(b, df, dt, "hdlr", &hf, &ht, NULL) || ht - hf < 12 || memcmp(b + hf + 8, "vide", 4)) continue;
        if (!child(b, df, dt, "mdhd", &hdf, &hdt, NULL) || hdt - hdf < 24) return 0;
        uint32_t scale = b[hdf] == 1 ? (hdt - hdf >= 32 ? rd32(b + hdf + 20) : 0) : rd32(b + hdf + 12);
        if (!scale) return 0;
        if (!child(b, df, dt, "minf", &nf, &nt, NULL) || !child(b, nf, nt, "stbl", &sf, &st, NULL)) return 0;

        Table stts, stss, stsc, stsz, stco;
        int co64 = 0, have_stss;
        if (!table(b, sf, st, "stts", 8, 8, &stts) || !table(b, sf, st, "stsc", 8, 12, &stsc)) return 0;
        if (!table(b, sf, st, "stco", 8, 4, &stco)) {
            if (!table(b, sf, st, "co64", 8, 8, &stco)) return 0;
            co64 = 1;
        }
        have_stss = table(b, sf, st, "stss", 8, 4, &stss);
        // stsz: version/flags, one size for all (0 = a table follows), count
        uint32_t zf, zt, fixed = 0, nsamples = 0;
        if (!child(b, sf, st, "stsz", &zf, &zt, NULL) || zt - zf < 12) return 0;
        fixed = rd32(b + zf + 4);
        nsamples = rd32(b + zf + 8);
        if (!fixed && (uint64_t)nsamples * 4 > (uint64_t)(zt - zf - 12)) return 0;
        stsz.from = zf + 12;
        if (!nsamples || !stco.count || !stsc.count) return 0;

        // 1. the sample showing at t (0-based)
        uint64_t target = t_ms * scale / 1000, tacc = 0, s = 0;
        int found = 0;
        for (uint32_t i = 0; i < stts.count && !found; i++) {
            uint64_t cnt = rd32(b + stts.from + i * 8), delta = rd32(b + stts.from + i * 8 + 4);
            if (delta && target < tacc + cnt * delta) {
                s += (target - tacc) / delta;
                found = 1;
            } else {
                tacc += cnt * delta;
                s += cnt;
            }
        }
        if (s >= nsamples) s = nsamples - 1;  // past the end: the last one

        // 2. the keyframe at or before it (stss numbers start at 1 and rise)
        uint64_t k = s;
        if (have_stss && stss.count) {
            uint32_t lo = 0, hi = stss.count;  // first entry greater than s+1
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if ((uint64_t)rd32(b + stss.from + mid * 4) <= s + 1) lo = mid + 1; else hi = mid;
            }
            uint32_t num = lo ? rd32(b + stss.from + (lo - 1) * 4) : rd32(b + stss.from);
            if (!num || num > nsamples) return 0;
            k = num - 1;
        }

        // 3. the chunk holding sample k, and the first sample of that chunk
        uint64_t first = 0, chunk = 0;
        int placed = 0;
        for (uint32_t i = 0; i < stsc.count && !placed; i++) {
            uint64_t c0 = rd32(b + stsc.from + i * 12), per = rd32(b + stsc.from + i * 12 + 4);
            uint64_t c1 = i + 1 < stsc.count ? rd32(b + stsc.from + (i + 1) * 12) : (uint64_t)stco.count + 1;
            if (!c0 || !per || c1 <= c0) return 0;
            uint64_t span = (c1 - c0) * per;
            if (k < first + span) {
                chunk = c0 + (k - first) / per;
                first += ((k - first) / per) * per;
                placed = 1;
            } else {
                first += span;
            }
        }
        if (!placed || chunk < 1 || chunk > stco.count) return 0;
        uint64_t off = co64 ? rd64(b + stco.from + (chunk - 1) * 8) : rd32(b + stco.from + (chunk - 1) * 4);

        // 4. the samples before k inside that chunk
        for (uint64_t i = first; i < k; i++) off += fixed ? fixed : rd32(b + stsz.from + i * 4);

        // the keyframe's own time
        uint64_t left = k, kt = 0;
        for (uint32_t i = 0; i < stts.count && left; i++) {
            uint64_t cnt = rd32(b + stts.from + i * 8), delta = rd32(b + stts.from + i * 8 + 4);
            uint64_t use = left < cnt ? left : cnt;
            kt += use * delta;
            left -= use;
        }
        *pos = off;
        if (key_ms) *key_ms = kt * 1000 / scale;
        return 1;
    }
    return 0;
}
