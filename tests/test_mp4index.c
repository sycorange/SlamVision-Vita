// Builds MP4 indexes with known sample positions and checks the lookups.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mp4index.h"
static uint8_t *buf; static uint32_t len, cap;
static unsigned seed = 3;
static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 16; }
static void put(const void *p, uint32_t n) { if (len + n > cap) { cap = (len + n) * 2; buf = realloc(buf, cap); } memcpy(buf + len, p, n); len += n; }
static void p32(uint32_t v) { uint8_t b[4] = {v >> 24, v >> 16, v >> 8, v}; put(b, 4); }
static void p64(uint64_t v) { p32(v >> 32); p32((uint32_t)v); }
static uint32_t open_box(const char *t) { uint32_t at = len; p32(0); put(t, 4); return at; }
static void close_box(uint32_t at) { uint32_t s = len - at; buf[at] = s >> 24; buf[at + 1] = s >> 16; buf[at + 2] = s >> 8; buf[at + 3] = s; }

typedef struct { uint64_t off, time; int sync; uint32_t size; } Sample;

// one trak; returns nothing, fills the reference table for the video trak
static void trak(const char *handler, uint32_t scale, int nsamp, int gop, int per_chunk_mode, int use_co64, int ver1, int fixed_size, int var_fps, uint64_t base, Sample *ref) {
    uint32_t t = open_box("trak");
    uint32_t tk = open_box("tkhd"); for (int i = 0; i < 21; i++) p32(0); close_box(tk);
    uint32_t m = open_box("mdia");
    uint32_t h = open_box("mdhd");
    if (ver1) { p32(1 << 24); p64(0); p64(0); p32(scale); p64(0); p32(0); }
    else { p32(0); p32(0); p32(0); p32(scale); p32(0); p32(0); }
    close_box(h);
    h = open_box("hdlr"); p32(0); p32(0); put(handler, 4); p32(0); p32(0); p32(0); put("x", 2); close_box(h);
    uint32_t mi = open_box("minf");
    uint32_t sb = open_box("stbl");
    // sample times
    uint32_t *delta = malloc(nsamp * 4), *size = malloc(nsamp * 4);
    uint64_t tacc = 0;
    for (int i = 0; i < nsamp; i++) {
        delta[i] = var_fps ? (i / 500 % 2 ? 1001 : 3003) : 1001;
        size[i] = fixed_size ? fixed_size : 200 + rnd() % 60000;
        if (ref) { ref[i].time = tacc; ref[i].sync = gop <= 1 || i % gop == 0 || (gop > 3 && i % (gop * 7) == 5); ref[i].size = size[i]; }
        tacc += delta[i];
    }
    uint32_t x = open_box("stts"); p32(0);
    uint32_t cnt_at = len; p32(0); uint32_t entries = 0;
    for (int i = 0; i < nsamp;) { int j = i; while (j < nsamp && delta[j] == delta[i]) j++; p32(j - i); p32(delta[i]); entries++; i = j; }
    buf[cnt_at] = entries >> 24; buf[cnt_at + 1] = entries >> 16; buf[cnt_at + 2] = entries >> 8; buf[cnt_at + 3] = entries;
    close_box(x);
    if (gop > 1) {
        x = open_box("stss"); p32(0); cnt_at = len; p32(0); entries = 0;
        for (int i = 0; i < nsamp; i++) if (i % gop == 0 || (gop > 3 && i % (gop * 7) == 5)) { p32(i + 1); entries++; }
        buf[cnt_at] = entries >> 24; buf[cnt_at + 1] = entries >> 16; buf[cnt_at + 2] = entries >> 8; buf[cnt_at + 3] = entries;
        close_box(x);
    }
    // chunks: mode 0 = one sample each, 1 = fixed 7 per chunk, 2 = runs of differing sizes
    int *per = malloc(nsamp * sizeof(int)), nchunks = 0;
    for (int i = 0; i < nsamp;) {
        int c = per_chunk_mode == 0 ? 1 : per_chunk_mode == 1 ? 7 : 1 + (nchunks / 40) % 5 * 3;
        if (c > nsamp - i) c = nsamp - i;
        per[nchunks++] = c; i += c;
    }
    x = open_box("stsc"); p32(0); cnt_at = len; p32(0); entries = 0;
    for (int c = 0; c < nchunks; c++) if (c == 0 || per[c] != per[c - 1]) { p32(c + 1); p32(per[c]); p32(1); entries++; }
    buf[cnt_at] = entries >> 24; buf[cnt_at + 1] = entries >> 16; buf[cnt_at + 2] = entries >> 8; buf[cnt_at + 3] = entries;
    close_box(x);
    x = open_box("stsz"); p32(0); p32(fixed_size); p32(nsamp);
    if (!fixed_size) for (int i = 0; i < nsamp; i++) p32(size[i]);
    close_box(x);
    x = open_box(use_co64 ? "co64" : "stco"); p32(0); p32(nchunks);
    uint64_t off = base; int si = 0;
    for (int c = 0; c < nchunks; c++) {
        if (use_co64) p64(off); else p32((uint32_t)off);
        for (int j = 0; j < per[c]; j++, si++) { if (ref) ref[si].off = off; off += size[si]; }
        off += 300 + rnd() % 5000;  // the other track's data in between
    }
    close_box(x);
    close_box(sb); close_box(mi); close_box(m); close_box(t);
    free(delta); free(size); free(per);
}

int main(void) {
    int fails = 0, cases = 0;
    for (int cfg = 0; cfg < 48; cfg++) {
        int gop = (int[]){1, 30, 250, 48}[cfg % 4], mode = cfg / 4 % 3, co64 = cfg / 12 % 2, ver1 = cfg / 24 % 2;
        int fixed = cfg % 5 == 4 ? 4096 : 0, var = cfg % 3 == 1, nsamp = 3000 + cfg * 37;
        uint32_t scale = cfg % 2 ? 30000 : 90000;
        uint64_t base = co64 ? 5000000000ull : 4000000;
        len = 0;
        Sample *ref = calloc(nsamp, sizeof(Sample));
        uint32_t mv = open_box("moov");
        uint32_t h = open_box("mvhd"); for (int i = 0; i < 25; i++) p32(0); close_box(h);
        trak("soun", 48000, 5000, 1, 1, co64, 0, 0, 0, base + 77, NULL);   // audio first: must be skipped
        trak("vide", scale, nsamp, gop, mode, co64, ver1, fixed, var, base, ref);
        close_box(mv);
        uint64_t dur_ms = (ref[nsamp - 1].time + 1001) * 1000 / scale;
        for (int q = 0; q < 400; q++) {
            uint64_t t = q == 0 ? 0 : q == 1 ? dur_ms + 5000 : (uint64_t)rnd() * rnd() % dur_ms;
            // reference: last sample starting at or before t, then back to a keyframe
            uint64_t target = t * scale / 1000; int s = 0;
            for (int i = 0; i < nsamp; i++) if (ref[i].time <= target) s = i; else break;
            while (!ref[s].sync) s--;
            uint64_t pos = 0, kms = 0;
            int ok = mp4_keyframe_pos(buf, len, t, &pos, &kms);
            cases++;
            if (!ok || pos != ref[s].off || kms != ref[s].time * 1000 / scale) {
                if (fails++ < 5) printf("cfg %d t %llu: got ok=%d pos %llu key %llu, want pos %llu key %llu\n", cfg, (unsigned long long)t, ok, (unsigned long long)pos, (unsigned long long)kms, (unsigned long long)ref[s].off, (unsigned long long)(ref[s].time * 1000 / scale));
            }
        }
        // damaged copies must be refused or answered, never read out of bounds (run under ASan)
        for (int d = 0; d < 300; d++) {
            uint8_t *bad = malloc(len); memcpy(bad, buf, len);
            uint32_t cut = len;
            if (d % 3 == 0) cut = 8 + rnd() % (len - 8);
            else for (int k = 0; k < 1 + d % 4; k++) bad[rnd() % len] = (uint8_t)rnd();
            uint8_t *exact = malloc(cut); memcpy(exact, bad, cut);
            uint64_t pos, kms;
            mp4_keyframe_pos(exact, cut, rnd() % dur_ms, &pos, &kms);
            free(exact); free(bad);
        }
        free(ref);
    }
    uint64_t pos;
    if (mp4_keyframe_pos((const uint8_t *)"\0\0\0\x10" "ftypisom\0\0\0\0", 16, 0, &pos, NULL)) { printf("accepted a file with no index\n"); fails++; }
    printf("%d lookups in 48 index layouts, %d wrong\n", cases, fails);
    printf(fails ? "mp4 index tests FAILED\n" : "mp4 index tests passed\n");
    return fails != 0;
}
