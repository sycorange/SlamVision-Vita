#include "stream.h"
#include "net.h"
#include "api.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void logf_(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
const char cacert_pem[] = ""; const size_t cacert_pem_len = 0;
#include <pthread.h>
#include <time.h>
#include <unistd.h>
static int reader_result = 0;
static void *reader(void *arg) { unsigned char b[64]; reader_result = stream_read((Stream *)arg, b, 0, sizeof b); return NULL; }
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    curl_global_init(CURL_GLOBAL_ALL);
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *ref = malloc(n); fread(ref, 1, n, f); fclose(f);
    char err[200];
  for (int heavy = 0; heavy <= 1; heavy++) {
    Stream *s = stream_open_ex("http://127.0.0.1:8765/redirect", heavy, err, sizeof err);
    if (!s) { printf("open failed: %s\n", err); return 1; }
    assert(stream_size(s) == (uint64_t)n);
    unsigned char *buf = malloc(4 << 20);
    srand(7);
    // sequential like a player, then random jumps incl. the end of the file
    uint64_t pos = 0;
    for (int i = 0; i < 60; i++) { int r = stream_read(s, buf, pos, 300000); assert(r > 0 && !memcmp(buf, ref + pos, r)); pos += r; }
    for (int i = 0; i < 200; i++) {
        uint64_t p = (uint64_t)rand() % n; uint32_t len = 1 + rand() % (1 << 20);
        if (i % 10 == 0) p = n - 1 - rand() % 4096;
        int r = stream_read(s, buf, p, len);
        uint32_t want = (p + len > (uint64_t)n) ? (uint32_t)(n - p) : len;
        assert(r == (int)want && !memcmp(buf, ref + p, r));
    }
    assert(stream_read(s, buf, n, 10) == 0);
    printf("heavy=%d: kbps %u buffered %d\n", heavy, stream_kbps(s), stream_buffered_blocks(s));
    stream_close(s);
  }
    // API parsing
    Channel *ch; int c = api_parse_channels("[{\"id\":\"b\",\"number\":2,\"name\":\"Two\",\"archived\":false},{\"id\":\"x\",\"number\":9,\"archived\":true},{\"id\":\"a\",\"number\":1,\"name\":\"One\",\"callsign\":\"YR-1\"}]", &ch);
    assert(c == 2 && !strcmp(ch[0].id, "a") && ch[1].number == 2); free(ch);
    NowPlaying np;
    assert(api_parse_now("{\"current\":{\"program\":{\"title\":\"T\",\"episode\":\"E\",\"stream_url\":\"https://x/y.mp4\",\"duration\":1920.01}},\"offset_seconds\":188.07,\"up_next\":[{\"program\":{\"title\":\"N\"}}]}", &np) == 0);
    assert(!strcmp(np.title, "T") && np.duration > 1920 && np.offset > 188 && !strcmp(np.next_title, "N"));
    assert(api_parse_now("{\"current\":null}", &np) != 0);
    // archive.org server lists
    {
        char item[64]; const char *path = NULL; char urls[4][API_URL_MAX]; char dir[256] = "";
        assert(api_archive_split("https://archive.org/download/WAR-2001/2001-03-19.ia.mp4", item, sizeof item, &path) && !strcmp(item, "WAR-2001") && !strcmp(path, "2001-03-19.ia.mp4"));
        assert(api_archive_split("https://archive.org/download/re-c-dub-1997-complete/1997/Hardcore%20TV/45%20-%20November%2015th%201997.ia.mp4", item, sizeof item, &path) && !strcmp(path, "1997/Hardcore%20TV/45%20-%20November%2015th%201997.ia.mp4"));
        assert(!api_archive_split("https://example.com/download/x/y.mp4", item, sizeof item, &path));
        assert(!api_archive_split("https://archive.org/download/a?b/y.mp4", item, sizeof item, &path));
        assert(!api_archive_split("https://archive.org/download/onlyitem", item, sizeof item, &path));
        int k = api_parse_alt_locations("{\"result\":{\"servers\":[{\"server\":\"dn721807.ca.archive.org\",\"dir\":\"/0/items/WAR-2001\"},{\"server\":\"dn760109.eu.archive.org\",\"dir\":\"/0/items/WAR-2001\"}],\"workable\":[{\"server\":\"dn721807.ca.archive.org\",\"dir\":\"/0/items/WAR-2001\"},{\"server\":\"dn760109.eu.archive.org\",\"dir\":\"/0/items/WAR-2001\"}]}}", "2001-03-19.ia.mp4", urls, 0, 4, dir, sizeof dir);
        assert(k == 2 && !strcmp(urls[0], "https://dn721807.ca.archive.org/0/items/WAR-2001/2001-03-19.ia.mp4") && !strcmp(dir, "/0/items/WAR-2001"));
        k = api_parse_workable("{\"result\":[\"dn800306.us.archive.org\",\"dn721807.ca.archive.org\"]}", dir, "2001-03-19.ia.mp4", urls, k, 4);
        assert(k == 3 && !strcmp(urls[2], "https://dn800306.us.archive.org/0/items/WAR-2001/2001-03-19.ia.mp4"));   // the repeat is not added twice
        assert(api_parse_alt_locations("{\"error\":\"Couldn't get 'alternate_locations' for item x\"}", "p.mp4", urls, 0, 4, dir, sizeof dir) == 0);
        char d2[64] = "";
        assert(api_parse_dir("{\"result\":\"/32/items/re-c-dub-1997-complete\"}", d2, sizeof d2) && !strcmp(d2, "/32/items/re-c-dub-1997-complete"));
        assert(!api_parse_dir("{\"result\":\"/0/items/../../etc\"}", d2, sizeof d2));
        // a server name that is not archive.org's, or carries a path, is not turned into an address
        assert(api_parse_workable("{\"result\":[\"evil.example.com\",\"x.archive.org/@evil.example.com\",\"ia800603.us.archive.org\"]}", "/32/items/x", "f.mp4", urls, 0, 4) == 1);
    }
    // opened but never read: no thread, instant close
    Stream *z = stream_open("http://127.0.0.1:8765/file.mp4", err, sizeof err);
    assert(z && stream_buffered_blocks(z) == 0);
    stream_close(z);
    // start of a channel: the index is read, the live point is hinted, and the jump lands on blocks that are there
    for (int heavy = 0; heavy <= 1; heavy++) {
        char ru[2048]; uint64_t tot = 0;
        assert(stream_resolve("http://127.0.0.1:8765/redirect", ru, sizeof ru, &tot, err, sizeof err) == 0 && tot == (uint64_t)n);
        assert(strstr(ru, "/file.mp4"));
        // the same file through the slow path, so the order of the downloads shows
        Stream *w = stream_open_at("http://127.0.0.1:8765/redirect", "http://127.0.0.1:8765/trickle.mp4", tot, heavy, err, sizeof err);
        assert(w);
        uint32_t bs = heavy ? 1024 * 1024 : 512 * 1024;
        unsigned char *wb = malloc(2 * 1024 * 1024);
        stream_expect_jump(w);
        stream_read_limit(w, 700000);                                // the index ends here
        int r = stream_read(w, wb, 0, 700000);                       // the "index"
        assert(r == 700000 && !memcmp(wb, ref, r));
        uint64_t jp = (uint64_t)8 * 1024 * 1024 + 123456;
        stream_hint(w, jp - 100000);
        // the Vita's player jumps about two seconds after the index is in: by then the jump point must
        // have data (v29 spent that time on five blocks next to the reader, and the jump found nothing)
        usleep(1700000);
        int early = stream_ready_at(w, jp / bs * bs);
        printf("warm-up (%s): %d blocks ready at the jump point 1.7 s after the hint\n", heavy ? "1 MB blocks" : "512 KB blocks", early);
        assert(early >= (heavy ? 3 : 6));
        usleep(heavy ? 2800000 : 3800000);
        int at_start = stream_ready_at(w, 0), at_jump = stream_ready_at(w, jp / bs * bs);
        struct timespec a0, a1; clock_gettime(CLOCK_MONOTONIC, &a0);
        r = stream_read(w, wb, jp, 300000);
        clock_gettime(CLOCK_MONOTONIC, &a1);
        double ms = (a1.tv_sec - a0.tv_sec) * 1e3 + (a1.tv_nsec - a0.tv_nsec) / 1e6;
        assert(r == 300000 && !memcmp(wb, ref + jp, r));
        printf("warm-up (%s): %d blocks at the start of the file, %d ready at the jump point, jump read took %.1f ms\n", heavy ? "1 MB blocks" : "512 KB blocks", at_start, at_jump, ms);
        assert(at_start <= (heavy ? 2 : 3));    // the index and the block after it, nothing more
        assert(at_jump >= (heavy ? 12 : 7));    // the rest of the time went to the live point
        assert(ms < 100);
        // after landing it is an ordinary stream again
        uint64_t pos = jp + 300000;
        for (int i = 0; i < 8; i++) { r = stream_read(w, wb, pos, 400000); assert(r > 0 && !memcmp(wb, ref + pos, r)); pos += r; }
        // a hint that is never visited does not hold the reader back for ever, and a read elsewhere still works
        r = stream_read(w, wb, 1000, 5000); assert(r == 5000 && !memcmp(wb, ref + 1000, r));
        stream_close(w);
        free(wb);
    }
    // index already in hand (from the memory card): nothing is read before the jump, yet the downloads start
    {
        char ru[2048]; uint64_t tot = 0;
        assert(stream_resolve("http://127.0.0.1:8765/redirect", ru, sizeof ru, &tot, err, sizeof err) == 0);
        Stream *w = stream_open_at("http://127.0.0.1:8765/redirect", "http://127.0.0.1:8765/trickle.mp4", tot, 1, err, sizeof err);
        assert(w);
        stream_expect_jump(w);
        stream_start_at(w, 3 * 1024 * 1024 + 5000);      // the player's first read will be just past the index
        stream_hint(w, (uint64_t)12 * 1024 * 1024);
        usleep(1700000);
        int head = stream_ready_at(w, 0), first = stream_ready_at(w, 3 * 1024 * 1024), live = stream_ready_at(w, (uint64_t)12 * 1024 * 1024);
        printf("index from the card: %d blocks at byte 0, %d where the player starts, %d at the live point after 1.7 s\n", head, first, live);
        assert(head == 0 && first >= 1 && live >= 3);
        unsigned char *wb = malloc(400000);
        int r = stream_read(w, wb, 3 * 1024 * 1024 + 5000, 400000); assert(r == 400000 && !memcmp(wb, ref + 3 * 1024 * 1024 + 5000, r));
        r = stream_read(w, wb, (uint64_t)12 * 1024 * 1024 + 77, 400000); assert(r == 400000 && !memcmp(wb, ref + 12 * 1024 * 1024 + 77, r));
        free(wb);
        stream_close(w);
    }
    // several servers hold the file: the first to answer is used, a silent or broken one is not waited for
    {
        const char *urls[3] = {"http://127.0.0.1:8765/stall.mp4", "http://127.0.0.1:8765/slow.mp4", "http://localhost:8765/file.mp4"};
        char win[1024]; uint64_t tot = 0;
        struct timespec a0, a1; clock_gettime(CLOCK_MONOTONIC, &a0);
        int w = stream_resolve_race(urls, 3, win, sizeof win, &tot, err, sizeof err);
        clock_gettime(CLOCK_MONOTONIC, &a1);
        double secs = (a1.tv_sec - a0.tv_sec) + (a1.tv_nsec - a0.tv_nsec) / 1e9;
        printf("race: server %d won in %.2f s (%s)\n", w, secs, win);
        assert(w == 2 && tot == (uint64_t)n && secs < 1.5);
        const char *bad[2] = {"http://127.0.0.1:8765/err.mp4", "http://127.0.0.1:1/nothing-listens-here.mp4"};
        assert(stream_resolve_race(bad, 2, win, sizeof win, &tot, err, sizeof err) == -1);
        // a remembered server that now answers with errors: the stream moves to the other one at once
        const char *pair[2] = {"http://127.0.0.1:8765/err.mp4", "http://localhost:8765/file.mp4"};
        unsigned char *wb = malloc(300000);
        Stream *e = stream_open_at("http://127.0.0.1:8765/redirect", pair[0], (uint64_t)n, 1, err, sizeof err);
        assert(e);
        stream_set_alternates(e, pair, 2);
        clock_gettime(CLOCK_MONOTONIC, &a0);
        int r = stream_read(e, wb, 0, 300000);
        clock_gettime(CLOCK_MONOTONIC, &a1);
        secs = (a1.tv_sec - a0.tv_sec) + (a1.tv_nsec - a0.tv_nsec) / 1e9;
        char now_url[300]; stream_mirror(e, now_url, sizeof now_url);
        printf("broken server at the start: read done in %.2f s, now on %s\n", secs, now_url);
        assert(r == 300000 && !memcmp(wb, ref, r) && strstr(now_url, "localhost") && secs < 2.5);
        stream_close(e);
        // one that accepts the request and then says nothing
        const char *pair2[2] = {"http://127.0.0.1:8765/stall.mp4", "http://localhost:8765/file.mp4"};
        e = stream_open_at("http://127.0.0.1:8765/redirect", pair2[0], (uint64_t)n, 0, err, sizeof err);
        assert(e);
        stream_set_alternates(e, pair2, 2);
        clock_gettime(CLOCK_MONOTONIC, &a0);
        r = stream_read(e, wb, 5000000, 300000);
        clock_gettime(CLOCK_MONOTONIC, &a1);
        secs = (a1.tv_sec - a0.tv_sec) + (a1.tv_nsec - a0.tv_nsec) / 1e9;
        stream_mirror(e, now_url, sizeof now_url);
        printf("silent server at the start: read done in %.2f s (20 s without the watch), now on %s\n", secs, now_url);
        assert(r == 300000 && !memcmp(wb, ref + 5000000, r) && strstr(now_url, "localhost") && secs > 6.5 && secs < 10.0);
        stream_close(e);
        free(wb);
    }
    // a reader that takes the video at its own pace from a server with speed to spare: the stream stays put,
    // even though the download rate then equals the video's rate (v32 left a good server this way)
    {
        const char *pair[2] = {"http://127.0.0.1:8765/trickle.mp4", "http://localhost:8765/file.mp4"};
        stream_test_window(1500);
        Stream *e = stream_open_at("http://127.0.0.1:8765/redirect", pair[0], (uint64_t)n, 0, err, sizeof err);
        assert(e);
        stream_set_alternates(e, pair, 2);
        stream_set_need(e, 4000);
        unsigned char *wb = malloc(500000);
        uint64_t p = 0;
        for (int i = 0; i < 9; i++) {   // 4 Mbps for 9 s: six windows
            int r = stream_read(e, wb, p, 500000); assert(r == 500000 && !memcmp(wb, ref + p, r)); p += r;
            usleep(1000000);
        }
        char now_url[300]; stream_mirror(e, now_url, sizeof now_url);
        printf("steady reader: still on %s after 9 s\n", now_url);
        assert(strstr(now_url, "trickle"));
        stream_close(e);
        free(wb);
        stream_test_window(12000);
    }
    // slow connection: the first bytes of a block can be read while the rest is still arriving
    for (int heavy = 0; heavy <= 1; heavy++) {
        Stream *tr = stream_open_ex("http://127.0.0.1:8765/trickle.mp4", heavy, err, sizeof err);
        assert(tr);
        unsigned char *tb = malloc(2 * 1024 * 1024);
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        int r0 = stream_read(tr, tb, 3145728, 20000);                 // a "jump" to the start of a block
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double first = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        assert(r0 == 20000 && !memcmp(tb, ref + 3145728, 20000));
        int64_t p = 3145728 + 20000; int total = 0;
        while (total < 1500000) { int r = stream_read(tr, tb, p, 100000); assert(r > 0 && !memcmp(tb, ref + p, r)); p += r; total += r; }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double all = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        printf("trickle (%s): first 20 KB after %.2f s, 1.5 MB after %.2f s\n", heavy ? "1 MB blocks, 3 connections" : "512 KB blocks", first, all);
        assert(first < 0.35);                                         // a whole block takes 0.6 s (1.3 s heavy)
        stream_close(tr);
        free(tb);
    }
    // two mirrors: a too-slow one is left for the other; a slower "other" is left again
    stream_test_window(1500);
    {
        Stream *a = stream_open("http://127.0.0.1:8765/redirA", err, sizeof err);   // starts on the crawling mirror
        assert(a);
        stream_set_need(a, 9000);   // six crawling connections give about 7700
        unsigned char *tb = malloc(200000);
        struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
        int64_t p = 0;
        while (p < 12000000) { int r = stream_read(a, tb, p, 200000); assert(r > 0 && !memcmp(tb, ref + p, r)); p += r; }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        char now_url[300]; stream_mirror(a, now_url, sizeof now_url);
        printf("mirror A: 12 MB in %.1f s (12.5 s on the first mirror alone), now on %s\n", secs, now_url);
        assert(secs < 9.0 && strstr(now_url, "localhost"));
        stream_close(a);
        Stream *b = stream_open("http://127.0.0.1:8765/redirB", err, sizeof err);   // the other mirror is the slower one
        assert(b);
        stream_set_need(b, 50000);
        p = 0;
        int moved = 0;   // read on until it has tried the other mirror and come back (six connections now)
        while (p < 22000000) {
            int r = stream_read(b, tb, p, 200000); assert(r > 0 && !memcmp(tb, ref + p, r)); p += r;
            stream_mirror(b, now_url, sizeof now_url);
            if (strstr(now_url, "crawl")) moved = 1;
            if (moved && strstr(now_url, "trickle")) break;
        }
        assert(moved);
        stream_mirror(b, now_url, sizeof now_url);
        printf("mirror B: back on %s\n", now_url);
        assert(strstr(now_url, "127.0.0.1") && strstr(now_url, "trickle"));
        stream_close(b);
        free(tb);
    }
    stream_test_window(12000);
    // slow server: abort + close while a chunk is downloading must not wait for it
    Stream *w = stream_open("http://127.0.0.1:8765/slow.mp4", err, sizeof err);
    assert(w);
    pthread_t th;
    pthread_create(&th, NULL, reader, w);
    usleep(500000);
    struct timespec a0, a1; clock_gettime(CLOCK_MONOTONIC, &a0);
    stream_abort(w);
    pthread_join(th, NULL);
    stream_close(w);
    clock_gettime(CLOCK_MONOTONIC, &a1);
    double secs = (a1.tv_sec - a0.tv_sec) + (a1.tv_nsec - a0.tv_nsec) / 1e9;
    printf("abort+close took %.2f s (server needs 3 s per chunk), reader got %d\n", secs, reader_result);
    assert(secs < 1.5 && reader_result == -1);
    puts("all stream/api tests passed");
    return 0;
}
