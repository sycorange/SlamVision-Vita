#include "stream.h"
#include "net.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)
#define MAX_WORKERS 6
// normal videos: 512 KB blocks, 12 MB cache, 4 MB ahead, 1 connection
// heavy (1080p) videos: 1 MB blocks, 48 MB cache, 24 MB ahead, 3 connections,
// and the fastest of up to three archive.org mirrors
#define NBLOCKS_MAX 48
#define READ_TIMEOUT_MS 45000

enum { B_EMPTY, B_LOADING, B_READY, B_FAILED };

typedef struct {
    int64_t idx;
    int state;
    uint32_t len;
    uint32_t prog;  // bytes arrived so far while the block is loading: they can be read already
    uint32_t last_use;
    int fails;
    uint8_t *data;
} Block;

struct Stream {
    char url[2048];
    uint64_t size;
    int64_t nblocks_total;
    uint32_t bsize;  // block size in bytes
    Block blocks[NBLOCKS_MAX];
    int nblocks;   // cache size in blocks
    int ahead;     // blocks fetched ahead of the reader
    int workers;
    pthread_mutex_t lock;
    pthread_t threads[MAX_WORKERS];
    int64_t want;      // block a reader is blocked on, or -1
    int64_t read_block;  // where the reader is
    int quit;
    int thread_started;
    int reading;  // set by the first read; nothing downloads before that
    uint32_t tick;
    uint64_t bytes_window;
    uint64_t window_start_ms;
    uint32_t kbps;
    // mirror watch: archive.org serves a file from several mirrors whose speeds differ and change
    char orig_url[2048];     // as given, before redirects: asking it again may name another mirror
    char prev_url[2048];     // the mirror in use before a trial
    uint32_t need_kbps;      // what playback needs (0 = don't watch)
    uint32_t bytes_seen;     // every body byte received, wrapping
    uint64_t eval_start_ms;
    uint32_t eval_bytes0;
    uint32_t prev_rate;
    uint64_t cooldown_until;
    int trial, resolving, switches;
    uint32_t wait_ms;        // how long in this window the reader sat waiting for data
    // start of a channel: the player reads the index at the start of the file, shows one
    // picture from there and only then jumps to the live point. Until that jump arrives,
    // little is fetched ahead of the reader and the connections fetch the live point instead.
    int64_t hint;            // first block of the region to have ready, or -1
    uint64_t light_until;    // while now < this, read-ahead next to the reader is NEAR_BLOCKS
    int hint_span;           // blocks prepared there
    int64_t limit_block;     // while light: nothing is fetched past this block next to the reader (-1 = no limit)
    int first_logged;
    // the other servers known to hold this file (the one in use is among them)
    char alts[STREAM_ALTS_MAX][1024];
    int n_alts;
    int gen;                 // goes up when the start-up watch changes server: requests with no data yet start over
    uint64_t first_req_ms;   // when the first block was asked for
    int startup_switched, saw_5xx;
    // how the server answers, for the line written when the stream closes
    uint32_t st_blocks, st_conns, st_wait_ms, st_all_ms;
};
#define NEAR_BLOCKS 5
#define LIGHT_MS 45000

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) { usleep(ms * 1000); }

/* ---------- size / redirect probe ---------- */

typedef struct {
    uint64_t total;
    uint64_t content_length;
    uint32_t got, limit;
    int *quit;  // optional: non-zero stops the probe
} Probe;

static int probe_abort_cb(void *ud, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)dt; (void)dn; (void)ut; (void)un;
    Probe *p = ud;
    return p->quit && __atomic_load_n(p->quit, __ATOMIC_RELAXED) ? 1 : 0;
}

static size_t probe_header(char *data, size_t size, size_t nmemb, void *ud) {
    Probe *p = ud;
    size_t n = size * nmemb;
    char line[512];
    size_t k = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
    memcpy(line, data, k);
    line[k] = 0;
    if (!strncasecmp(line, "Content-Range:", 14)) {
        char *slash = strchr(line, '/');
        if (slash && slash[1] != '*') p->total = strtoull(slash + 1, NULL, 10);
    } else if (!strncasecmp(line, "Content-Length:", 15)) {
        p->content_length = strtoull(line + 15, NULL, 10);
    }
    return n;
}

static size_t probe_body(char *data, size_t size, size_t nmemb, void *ud) {
    (void)data;
    Probe *p = ud;
    size_t n = size * nmemb;
    if (p->got + n > p->limit) return 0;  // server ignored the range: stop
    p->got += (uint32_t)n;
    return n;
}

// One request for the first `sample` bytes: follows redirects, learns the file
// size and the mirror it landed on, and (for bigger samples) how fast it is.
static long probe_once(const char *url, uint32_t sample, Probe *p, char *eff_url, int eff_size,
                       uint32_t *kbps, CURLcode *rc_out, char *cerr) {
    CURL *c = curl_easy_init();
    net_setup_tls(c);
    int *quit = p->quit;  // set by the caller before the call, kept
    memset(p, 0, sizeof(*p));
    p->quit = quit;
    p->limit = sample;
    char range[32];
    snprintf(range, sizeof(range), "0-%u", sample - 1);
    cerr[0] = 0;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_RANGE, range);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, probe_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, p);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, probe_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, p);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, cerr);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, probe_abort_cb);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, p);
    uint64_t t0 = now_ms();
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    char *eff = NULL;
    curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &eff);
    snprintf(eff_url, eff_size, "%s", eff ? eff : url);
    curl_off_t total_us = 0, first_us = 0;
    curl_easy_getinfo(c, CURLINFO_TOTAL_TIME_T, &total_us);
    curl_easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME_T, &first_us);
    curl_off_t body_us = total_us - first_us;
    curl_off_t v = 0;
    int t_redir = 0, t_dns = 0, t_conn = 0, t_tls = 0;
    if (!curl_easy_getinfo(c, CURLINFO_REDIRECT_TIME_T, &v)) t_redir = (int)(v / 1000);
    if (!curl_easy_getinfo(c, CURLINFO_NAMELOOKUP_TIME_T, &v)) t_dns = (int)(v / 1000);
    if (!curl_easy_getinfo(c, CURLINFO_CONNECT_TIME_T, &v)) t_conn = (int)(v / 1000);
    if (!curl_easy_getinfo(c, CURLINFO_APPCONNECT_TIME_T, &v)) t_tls = (int)(v / 1000);
    *kbps = (body_us > 0 && p->got > 65536) ? (uint32_t)((uint64_t)p->got * 8000 / (uint64_t)body_us) : 0;
    curl_easy_cleanup(c);
    *rc_out = rc;
    logf_("stream: probe rc=%d http=%ld total=%llu in %llu ms, %u kbps -> %.90s", (int)rc, code,
          (unsigned long long)p->total, (unsigned long long)(now_ms() - t0), *kbps, eff_url);
    logf_("stream: probe timers: redirects %d ms, dns %d, connected %d, tls %d, first byte %d, all %d", t_redir, t_dns, t_conn, t_tls, (int)(first_us / 1000), (int)(total_us / 1000));
    if (rc != CURLE_OK && rc != CURLE_ABORTED_BY_CALLBACK && rc != CURLE_WRITE_ERROR)
        logf_("stream: probe failed: %s", cerr[0] ? cerr : curl_easy_strerror(rc));
    return code;
}

/* ---------- block fetch ---------- */

typedef struct {
    uint8_t *dst;
    uint32_t cap, len;
    uint32_t *prog;  // where readers see how much has arrived (may be NULL)
    CURL *c;
    uint32_t *seen;  // running total of bytes received (may be NULL)
} Sink;

static size_t sink_write(char *data, size_t size, size_t nmemb, void *ud) {
    Sink *s = ud;
    size_t n = size * nmemb;
    size_t room = s->cap - s->len;
    if (n > room) return 0;  // more than we asked for: treat as an error
    if (!s->len && s->c) {   // only the body of a range answer may reach a reader (not an error page)
        long code = 0;
        curl_easy_getinfo(s->c, CURLINFO_RESPONSE_CODE, &code);
        if (code != 206) return 0;
    }
    memcpy(s->dst + s->len, data, n);
    s->len += (uint32_t)n;
    if (s->prog) __atomic_store_n(s->prog, s->len, __ATOMIC_RELEASE);
    if (s->seen) __atomic_fetch_add(s->seen, (uint32_t)n, __ATOMIC_RELAXED);
    return n;
}

static int same_host(const char *a, const char *b);

// caller holds the lock: moves to the next known server that is not the one in use
static int switch_to_alt(Stream *s) {
    for (int k = 0; k < s->n_alts; k++) {
        const char *u = s->alts[k];
        if (same_host(u, s->url) || (s->prev_url[0] && same_host(u, s->prev_url) && s->n_alts > 2)) continue;
        snprintf(s->prev_url, sizeof(s->prev_url), "%s", s->url);
        snprintf(s->url, sizeof(s->url), "%s", u);
        s->switches++;
        return 1;
    }
    return 0;
}

/* Start of a stream: a server that answers with an error, or with nothing at all
   for seven seconds, is left for the next one at once. (v30: a remembered server
   had gone bad; its first six answers were errors after 7 s, and the app stayed
   with it for another 38 s.) Runs from the progress callbacks, about once a second. */
#define STARTUP_STALL_MS 7000
#define STARTUP_WATCH_MS 30000
static void startup_check(Stream *s) {
    if (LOAD(s->n_alts) < 2 || LOAD(s->startup_switched)) return;
    uint64_t t0 = LOAD(s->first_req_ms), now = now_ms();
    if (!t0 || now - t0 > STARTUP_WATCH_MS) return;
    int err = LOAD(s->saw_5xx);
    uint32_t seen = __atomic_load_n(&s->bytes_seen, __ATOMIC_RELAXED);
    if (!err && !(now - t0 > STARTUP_STALL_MS && seen < 128 * 1024)) return;
    char to[80] = "";
    pthread_mutex_lock(&s->lock);
    if (!s->startup_switched) {
        STORE(s->startup_switched, 1);
        if (switch_to_alt(s)) {
            STORE(s->gen, s->gen + 1);
            snprintf(to, sizeof(to), "%.70s", s->url);
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (to[0]) logf_("stream: %s after %llu ms; moving to %s", err ? "the server answered with an error" : "nothing received", (unsigned long long)(now - t0), to);
}

typedef struct { Stream *s; int gen; } Req;

static int abort_cb(void *ud, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)dt; (void)ut; (void)un;
    Req *q = ud;
    if (LOAD(q->s->quit)) return 1;  // non-zero aborts the transfer at once
    startup_check(q->s);
    return (LOAD(q->s->gen) != q->gen && dn == 0) ? 1 : 0;  // server changed and this request has nothing yet
}

static int fetch_range(Stream *s, CURL *c, const char *url, uint64_t from, uint32_t count, uint8_t *dst, uint32_t *prog) {
    char range[64];
    snprintf(range, sizeof(range), "%llu-%llu", (unsigned long long)from, (unsigned long long)(from + count - 1));
    Sink sink = {dst, count, 0, prog, c, &s->bytes_seen};
    char err[CURL_ERROR_SIZE] = "";
    Req req = {s, LOAD(s->gen)};
    uint64_t zero = 0;
    __atomic_compare_exchange_n(&s->first_req_ms, &zero, now_ms(), 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_RANGE, range);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, abort_cb);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &req);
    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_ABORTED_BY_CALLBACK) return LOAD(s->quit) ? -1 : -2;  // -2: start again on the new server
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (code >= 500 || (rc != CURLE_OK && rc != CURLE_WRITE_ERROR && sink.len == 0)) {
        STORE(s->saw_5xx, 1);
        startup_check(s);
    }
    if (rc == CURLE_OK && code == 206 && !__atomic_exchange_n(&s->first_logged, 1, __ATOMIC_RELAXED)) {
        curl_off_t d = 0, cn = 0, tl = 0, fb = 0, all = 0;
        curl_easy_getinfo(c, CURLINFO_NAMELOOKUP_TIME_T, &d);
        curl_easy_getinfo(c, CURLINFO_CONNECT_TIME_T, &cn);
        curl_easy_getinfo(c, CURLINFO_APPCONNECT_TIME_T, &tl);
        curl_easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME_T, &fb);
        curl_easy_getinfo(c, CURLINFO_TOTAL_TIME_T, &all);
        logf_("stream: first block (%u KB): dns %d ms, connected %d, tls %d, first byte %d, done %d", count / 1024, (int)(d / 1000), (int)(cn / 1000), (int)(tl / 1000), (int)(fb / 1000), (int)(all / 1000));
    }
    if (rc == CURLE_OK && code == 206 && sink.len == count) {
        curl_off_t pre = 0, fb = 0, all = 0;
        long nc = 0;
        curl_easy_getinfo(c, CURLINFO_PRETRANSFER_TIME_T, &pre);
        curl_easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME_T, &fb);
        curl_easy_getinfo(c, CURLINFO_TOTAL_TIME_T, &all);
        curl_easy_getinfo(c, CURLINFO_NUM_CONNECTS, &nc);
        __atomic_fetch_add(&s->st_blocks, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s->st_conns, (uint32_t)nc, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s->st_wait_ms, (uint32_t)((fb > pre ? fb - pre : 0) / 1000), __ATOMIC_RELAXED);
        __atomic_fetch_add(&s->st_all_ms, (uint32_t)(all / 1000), __ATOMIC_RELAXED);
    }
    if (rc != CURLE_OK || code != 206 || sink.len != count) {
        logf_("stream: range %s failed rc=%d (%s) http=%ld got=%u", range, (int)rc, err[0] ? err : curl_easy_strerror(rc), code, sink.len);
        return -1;
    }
    return 0;
}

/* ---------- download thread ---------- */

static Block *find_block(Stream *s, int64_t idx) {
    for (int i = 0; i < s->nblocks; i++)
        if (s->blocks[i].state != B_EMPTY && s->blocks[i].idx == idx) return &s->blocks[i];
    return NULL;
}

// caller holds the lock: how far ahead of the reader to fetch right now
static int ahead_now(Stream *s) {
    if (s->light_until && now_ms() < s->light_until) {
        // v29 kept five blocks next to the reader even with the live point known: on the
        // Vita those five megabytes used up the whole time before the jump, and the live
        // point was still empty when the jump came
        // (two, not one: v31's player wanted about 1.3 MB past the index before it would start, and
        // when the index ended late in its block that meant waiting for a third block one at a time)
        if (s->hint >= 0) return 2;
        return s->ahead < NEAR_BLOCKS ? s->ahead : NEAR_BLOCKS;
    }
    return s->ahead;
}

// caller holds the lock
static Block *free_slot(Stream *s) {
    Block *best = NULL;
    int64_t lo = s->read_block - 1, hi = s->read_block + ahead_now(s);
    for (int i = 0; i < s->nblocks; i++) {
        Block *b = &s->blocks[i];
        if (b->state == B_EMPTY) return b;
        if (b->state == B_LOADING) continue;
        if (b->idx >= lo && b->idx <= hi) continue;  // keep the window around the reader
        if (s->hint >= 0 && b->idx >= s->hint && b->idx <= s->hint + s->hint_span) continue;  // and the region being prepared
        if (!best || b->last_use < best->last_use) best = b;
    }
    return best;
}

/* ---------- mirror watch ---------- */

static uint32_t g_eval_ms = 12000;
void stream_test_window(uint32_t ms) { g_eval_ms = ms; }

static int same_host(const char *a, const char *b) {
    const char *pa = strstr(a, "://"), *pb = strstr(b, "://");
    if (!pa || !pb) return !strcmp(a, b);
    const char *ea = strchr(pa + 3, '/'), *eb = strchr(pb + 3, '/');
    size_t la = ea ? (size_t)(ea - a) : strlen(a), lb = eb ? (size_t)(eb - b) : strlen(b);
    return la == lb && !strncmp(a, b, la);
}

/* Called by a download thread between blocks. When the downloads have stayed
   below what playback needs and the reader has nothing in reserve, the original
   address is asked again; if it names another mirror, all downloads move there
   for a trial, and move back if that one turns out slower. (v22: one mirror gave
   5 Mbps for an 8 Mbps video for a whole minute; another had given 12.) */
static void mirror_watch(Stream *s) {
    uint32_t need = LOAD(s->need_kbps);
    if (!need || !s->orig_url[0]) return;
    uint64_t now = now_ms();
    uint32_t seen = __atomic_load_n(&s->bytes_seen, __ATOMIC_RELAXED), rate = 0;
    int act = 0;
    pthread_mutex_lock(&s->lock);
    if (s->light_until && now < s->light_until) {  // start of a channel: the reader's reserve says nothing yet
        s->eval_start_ms = now;
        s->eval_bytes0 = seen;
        __atomic_store_n(&s->wait_ms, 0, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&s->lock);
        return;
    }
    if (!s->eval_start_ms) { s->eval_start_ms = now; s->eval_bytes0 = seen; __atomic_store_n(&s->wait_ms, 0, __ATOMIC_RELAXED); }
    uint64_t span = now - s->eval_start_ms;
    if (s->resolving || span < (s->trial ? g_eval_ms * 3 / 2 : g_eval_ms)) {
        pthread_mutex_unlock(&s->lock);
        return;
    }
    rate = (uint32_t)((uint64_t)(uint32_t)(seen - s->eval_bytes0) * 8 / span);
    // Starving means the reader really waited: for more than a quarter of the window. (v32 looked at
    // the reserve once, at the end of the window: a reader caught waiting 3 ms for a block that was just
    // arriving counted as starving, and since the download rate equals the video's own rate whenever
    // the reserve is full, a good server was left in mid-show.)
    uint32_t waited = __atomic_exchange_n(&s->wait_ms, 0, __ATOMIC_RELAXED);
    int starving = (uint64_t)waited * 4 > span;
    s->eval_start_ms = now;
    s->eval_bytes0 = seen;
    if (s->trial) {
        s->trial = 0;
        if ((uint64_t)rate * 10 < (uint64_t)s->prev_rate * 9) {  // clearly slower: back
            char tmp[2048];
            snprintf(tmp, sizeof(tmp), "%s", s->url);
            snprintf(s->url, sizeof(s->url), "%s", s->prev_url);
            snprintf(s->prev_url, sizeof(s->prev_url), "%s", tmp);
            s->cooldown_until = now + 120000;
            act = 3;
        } else {
            s->cooldown_until = now + 30000;
            act = 4;
        }
    } else if (starving && rate < need + need / 10 && now >= s->cooldown_until) {
        if (s->n_alts >= 2) {  // the other servers are known: no need to ask which
            if (switch_to_alt(s)) {
                s->prev_rate = rate;
                s->trial = 1;
                act = 5;
            } else {
                s->cooldown_until = now + 30000;
            }
        } else {
            s->resolving = 1;
            act = 1;
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (act == 3) logf_("stream: the other mirror was slower (%u kbps against %u before): back to %.60s", rate, s->prev_rate, s->url);
    if (act == 4) logf_("stream: the other mirror gives %u kbps (%u before): staying", rate, s->prev_rate);
    if (act == 5) logf_("stream: %u kbps where %u are needed: trying another server, %.60s", rate, need, s->url);
    if (act != 1) return;

    Probe p;
    char nu[2048], cerr[CURL_ERROR_SIZE];
    uint32_t k = 0;
    CURLcode rc = CURLE_OK;
    p.quit = &s->quit;
    long code = probe_once(s->orig_url, 1, &p, nu, sizeof(nu), &k, &rc, cerr);
    now = now_ms();
    pthread_mutex_lock(&s->lock);
    s->resolving = 0;
    int moved = code == 206 && p.total == s->size && !same_host(nu, s->url);
    if (moved) {
        snprintf(s->prev_url, sizeof(s->prev_url), "%s", s->url);
        snprintf(s->url, sizeof(s->url), "%s", nu);
        s->prev_rate = rate;
        s->trial = 1;
        s->switches++;
        s->eval_start_ms = now;
        s->eval_bytes0 = __atomic_load_n(&s->bytes_seen, __ATOMIC_RELAXED);
    } else {
        s->cooldown_until = now + 30000;
    }
    pthread_mutex_unlock(&s->lock);
    if (moved) logf_("stream: %u kbps where %u are needed: trying another mirror, %.60s", rate, need, nu);
    else logf_("stream: %u kbps where %u are needed; no other mirror offered right now", rate, need);
}

void stream_set_need(Stream *s, uint32_t kbps) { if (s) STORE(s->need_kbps, kbps); }

static void *download_thread(void *arg) {
    Stream *s = arg;
    CURL *c = curl_easy_init();
    net_setup_tls(c);
    while (!LOAD(s->quit) && !LOAD(s->reading)) sleep_ms(5);  // a rejected stream never downloads
    char *url = malloc(2048), *last = malloc(2048);
    if (last) last[0] = 0;
    while (url && last && !LOAD(s->quit)) {
        int64_t target = -1;
        mirror_watch(s);
        pthread_mutex_lock(&s->lock);
        snprintf(url, 2048, "%s", s->url);  // the mirror can change between blocks
        if (last[0] && !same_host(url, last)) {
            // Another server: the connection to the old one is closed before the new one is opened.
            // (v32: twelve open at once during a change, and OpenSSL on the Vita ran out of the
            // lock objects each connection needs - "BIO_new: malloc failure".)
            pthread_mutex_unlock(&s->lock);
            curl_easy_cleanup(c);
            c = curl_easy_init();
            net_setup_tls(c);
            pthread_mutex_lock(&s->lock);
        }
        snprintf(last, 2048, "%s", url);
        if (s->want >= 0) {
            Block *b = find_block(s, s->want);
            if (!b) target = s->want;
        }
        if (target < 0) {
            int ahead = ahead_now(s);
            int64_t stop = (s->limit_block >= 0 && ahead != s->ahead) ? s->limit_block : s->nblocks_total;
            for (int k = 0; k <= ahead; k++) {
                int64_t idx = s->read_block + k;
                if (idx >= s->nblocks_total || idx > stop) break;
                if (!find_block(s, idx)) { target = idx; break; }
            }
        }
        if (s->hint >= 0 && now_ms() >= s->light_until) s->hint = -1;  // the jump never came
        if (target < 0 && s->hint >= 0) {  // the reader has what it needs for now: prepare the live point
            for (int k = 0; k <= s->hint_span; k++) {
                int64_t idx = s->hint + k;
                if (idx >= s->nblocks_total) break;
                if (!find_block(s, idx)) { target = idx; break; }
            }
        }
        Block *slot = NULL;
        if (target >= 0) {
            slot = free_slot(s);
            if (slot) {
                slot->idx = target;
                slot->state = B_LOADING;
                slot->len = 0;
                __atomic_store_n(&slot->prog, 0, __ATOMIC_RELEASE);
            }
        }
        pthread_mutex_unlock(&s->lock);
        if (!slot) { sleep_ms(5); continue; }

        uint64_t from = (uint64_t)target * s->bsize;
        uint32_t count = (uint32_t)((s->size - from) < s->bsize ? (s->size - from) : s->bsize);
        uint64_t t0 = now_ms();
        int fr = fetch_range(s, c, url, from, count, slot->data, &slot->prog);
        int ok = fr == 0;
        uint64_t t1 = now_ms();

        pthread_mutex_lock(&s->lock);
        slot->state = ok ? B_READY : B_FAILED;
        slot->len = ok ? count : 0;
        if (!ok) __atomic_store_n(&slot->prog, 0, __ATOMIC_RELEASE);
        slot->last_use = ++s->tick;
        if (ok) {
            s->bytes_window += count;
            if (!s->window_start_ms) s->window_start_ms = t0;
            uint64_t span = t1 - s->window_start_ms;
            if (span >= 2000) {
                s->kbps = (uint32_t)(s->bytes_window * 8 / span);
                s->bytes_window = 0;
                s->window_start_ms = t1;
            } else if (!s->kbps && span > 0) {
                s->kbps = (uint32_t)(s->bytes_window * 8 / span);
            }
        }
        if (fr == -2) slot->state = B_EMPTY;  // not a failure of the block: it is asked for again at once
        pthread_mutex_unlock(&s->lock);
        if (!ok && fr != -2) sleep_ms(500);
    }
    free(url);
    free(last);
    curl_easy_cleanup(c);
    return NULL;
}

/* ---------- public ---------- */

int stream_resolve(const char *url, char *out_url, int out_size, uint64_t *total, char *err, int err_size) {
    Probe p;
    p.quit = NULL;
    char cerr[CURL_ERROR_SIZE] = "";
    CURLcode rc = CURLE_OK;
    uint32_t kbps = 0;
    long code = probe_once(url, 1, &p, out_url, out_size, &kbps, &rc, cerr);
    if (code != 206 || !p.total) {
        if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR)
            snprintf(err, err_size, "couldn't reach the video (%s)", cerr[0] ? cerr : curl_easy_strerror(rc));
        else if (code == 200)
            snprintf(err, err_size, "video server doesn't allow seeking");
        else
            snprintf(err, err_size, "video server answered %ld", code);
        return -1;
    }
    *total = p.total;
    return 0;
}

/* Several servers hold the same file. Each is asked for its first 64 KB at the same
   time; the first complete answer wins and the others are dropped. */
typedef struct {
    pthread_mutex_t lock;
    int refs, quit, winner, done, n;
    uint64_t total;
    char urls[STREAM_ALTS_MAX][1024];
} Race;
typedef struct { Race *r; int i; } RaceArg;

static void race_unref(Race *r) {
    pthread_mutex_lock(&r->lock);
    int left = --r->refs;
    pthread_mutex_unlock(&r->lock);
    if (!left) { pthread_mutex_destroy(&r->lock); free(r); }
}

static void *race_thread(void *argp) {
    RaceArg *a = argp;
    Race *r = a->r;
    int i = a->i;
    free(a);
    Probe p;
    p.quit = &r->quit;
    char eff[1024], cerr[CURL_ERROR_SIZE];
    uint32_t kbps = 0;
    CURLcode rc = CURLE_OK;
    long code = probe_once(r->urls[i], 64 * 1024, &p, eff, sizeof(eff), &kbps, &rc, cerr);
    pthread_mutex_lock(&r->lock);
    if (rc == CURLE_OK && code == 206 && p.total && r->winner < 0) {
        r->winner = i;
        r->total = p.total;
        STORE(r->quit, 1);
    }
    r->done++;
    pthread_mutex_unlock(&r->lock);
    race_unref(r);
    return NULL;
}

int stream_resolve_race(const char *const *urls, int n, char *out_url, int out_size, uint64_t *total, char *err, int err_size) {
    if (n > STREAM_ALTS_MAX) n = STREAM_ALTS_MAX;
    Race *r = n > 0 ? calloc(1, sizeof(Race)) : NULL;
    if (!r) { snprintf(err, err_size, "no server to ask"); return -1; }
    pthread_mutex_init(&r->lock, NULL);
    r->winner = -1;
    r->refs = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    for (int i = 0; i < n; i++) {
        snprintf(r->urls[r->n], sizeof(r->urls[0]), "%s", urls[i]);
        RaceArg *a = malloc(sizeof(RaceArg));
        pthread_t th;
        if (!a) continue;
        a->r = r;
        a->i = r->n;
        pthread_mutex_lock(&r->lock);
        r->refs++;
        pthread_mutex_unlock(&r->lock);
        if (pthread_create(&th, &attr, race_thread, a) == 0) {
            pthread_detach(th);
            r->n++;
        } else {
            free(a);
            race_unref(r);
        }
    }
    pthread_attr_destroy(&attr);
    int won = -1;
    for (;;) {
        pthread_mutex_lock(&r->lock);
        won = r->winner;
        int over = won >= 0 || r->done >= r->n;
        if (won >= 0) {
            snprintf(out_url, out_size, "%s", r->urls[won]);
            *total = r->total;
        }
        pthread_mutex_unlock(&r->lock);
        if (over) break;
        sleep_ms(10);
    }
    STORE(r->quit, 1);
    race_unref(r);  // the slower ones finish on their own and free it
    if (won < 0) { snprintf(err, err_size, "none of the %d servers answered", n); return -1; }
    return won;
}

void stream_set_alternates(Stream *s, const char *const *urls, int n) {
    pthread_mutex_lock(&s->lock);
    int k = 0;
    for (int i = 0; i < n && k < STREAM_ALTS_MAX; i++)
        if (strlen(urls[i]) < sizeof(s->alts[0])) strcpy(s->alts[k++], urls[i]);
    STORE(s->n_alts, k);
    pthread_mutex_unlock(&s->lock);
}

Stream *stream_open_ex(const char *url, int heavy, char *err, int err_size) {
    char resolved[2048];
    uint64_t total = 0;
    if (stream_resolve(url, resolved, sizeof(resolved), &total, err, err_size) != 0) return NULL;
    return stream_open_at(url, resolved, total, heavy, err, err_size);
}

Stream *stream_open_at(const char *url, const char *resolved, uint64_t total, int heavy, char *err, int err_size) {
    Stream *s = calloc(1, sizeof(Stream));
    if (!s) { snprintf(err, err_size, "out of memory"); return NULL; }
    snprintf(s->orig_url, sizeof(s->orig_url), "%s", url);
    snprintf(s->url, sizeof(s->url), "%s", resolved);
    s->hint = -1;
    s->limit_block = -1;
    s->size = total;
    s->bsize = heavy ? 1024 * 1024 : 512 * 1024;
    s->nblocks = heavy ? 48 : 24;
    s->ahead = heavy ? 24 : 8;
    s->hint_span = heavy ? 24 : 14;  // about 24 s of 1080p, about 13 s of the smaller videos
    // archive.org gives each connection about 1.9 Mbps at busy times (v22: three gave 5, v24: four gave 7.5,
    // for a video that needs 8), so the count is what decides. Six for the smaller videos too since v30:
    // their index (3.4 MB, seven blocks) took 8.9 s over three connections at the start of a channel.
    s->workers = 6;
    (void)heavy;
    s->nblocks_total = (int64_t)((s->size + s->bsize - 1) / s->bsize);
    for (int i = 0; i < s->nblocks; i++) {
        s->blocks[i].data = malloc(s->bsize);
        if (!s->blocks[i].data) {
            for (int k = 0; k < i; k++) free(s->blocks[k].data);
            free(s);
            snprintf(err, err_size, "out of memory for the video cache");
            return NULL;
        }
    }
    s->want = -1;
    pthread_mutex_init(&s->lock, NULL);
    // Created here (callers are pthreads); they idle until the first read.
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    for (int i = 0; i < s->workers; i++) {
        if (pthread_create(&s->threads[i], &attr, download_thread, s) != 0) break;
        s->thread_started++;
    }
    pthread_attr_destroy(&attr);
    if (!s->thread_started) {
        for (int i = 0; i < s->nblocks; i++) free(s->blocks[i].data);
        pthread_mutex_destroy(&s->lock);
        free(s);
        snprintf(err, err_size, "couldn't start the download thread");
        return NULL;
    }
    return s;
}

int stream_read(Stream *s, uint8_t *buf, uint64_t pos, uint32_t len) {
    STORE(s->reading, 1);  // wakes the download threads
    if (pos >= s->size) return 0;
    if (pos + len > s->size) len = (uint32_t)(s->size - pos);
    uint32_t done = 0;
    while (done < len) {
        int64_t idx = (int64_t)((pos + done) / s->bsize);
        uint32_t off = (uint32_t)((pos + done) % s->bsize);
        uint64_t t0 = now_ms();
        int retries = 0;
        for (;;) {
            if (LOAD(s->quit)) return -1;
            pthread_mutex_lock(&s->lock);
            s->read_block = idx;
            if (s->hint >= 0 && idx >= s->hint - 2 && idx <= s->hint + s->hint_span) {  // the jump has arrived
                s->hint = -1;
                s->light_until = 0;
                s->limit_block = -1;
            }
            Block *b = find_block(s, idx);
            // a block still loading is read as far as it has arrived: after a jump on a slow
            // connection the first bytes are there long before the whole block (v21: three
            // blocks loading side by side, none complete for 8 s, nothing to play)
            uint32_t have = !b ? 0 : b->state == B_READY ? b->len : b->state == B_LOADING ? __atomic_load_n(&b->prog, __ATOMIC_ACQUIRE) : 0;
            if (have > off) {
                uint32_t n = have - off;
                if (n > len - done) n = len - done;
                memcpy(buf + done, b->data + off, n);
                b->last_use = ++s->tick;
                if (s->want == idx && b->state == B_READY) s->want = -1;
                pthread_mutex_unlock(&s->lock);
                done += n;
                break;
            }
            if (b && b->state == B_FAILED) {
                b->state = B_EMPTY;  // let the downloader try again
                retries++;
            }
            s->want = idx;
            pthread_mutex_unlock(&s->lock);
            if (retries > 4 || now_ms() - t0 > READ_TIMEOUT_MS) {
                logf_("stream: giving up on block %lld (retries %d)", (long long)idx, retries);
                return done ? (int)done : -1;
            }
            sleep_ms(3);
            __atomic_fetch_add(&s->wait_ms, 3, __ATOMIC_RELAXED);
        }
    }
    return (int)done;
}

uint64_t stream_size(Stream *s) { return s->size; }
void stream_mirror(Stream *s, char *out, int n) { pthread_mutex_lock(&s->lock); snprintf(out, n, "%s", s->url); pthread_mutex_unlock(&s->lock); }
uint32_t stream_kbps(Stream *s) { return LOAD(s->kbps); }

int stream_buffered_blocks(Stream *s) {
    int n = 0;
    if (!LOAD(s->reading)) return 0;
    pthread_mutex_lock(&s->lock);
    for (int64_t k = s->read_block; k <= s->read_block + s->ahead; k++) {
        Block *b = find_block(s, k);
        if (b && b->state == B_READY) n++;
        else break;
    }
    pthread_mutex_unlock(&s->lock);
    return n;
}

void stream_expect_jump(Stream *s) {
    pthread_mutex_lock(&s->lock);
    s->light_until = now_ms() + LIGHT_MS;
    pthread_mutex_unlock(&s->lock);
}

void stream_read_limit(Stream *s, uint64_t end_pos) {
    pthread_mutex_lock(&s->lock);
    s->limit_block = (int64_t)(end_pos / s->bsize) + 1;
    pthread_mutex_unlock(&s->lock);
}

void stream_start_at(Stream *s, uint64_t pos) {
    pthread_mutex_lock(&s->lock);
    if (!LOAD(s->reading) && pos < s->size) s->read_block = (int64_t)(pos / s->bsize);
    pthread_mutex_unlock(&s->lock);
    STORE(s->reading, 1);
}

void stream_no_jump(Stream *s) {
    pthread_mutex_lock(&s->lock);
    s->hint = -1;
    s->light_until = 0;
    s->limit_block = -1;
    pthread_mutex_unlock(&s->lock);
}

void stream_hint(Stream *s, uint64_t pos) {
    if (pos >= s->size) return;
    pthread_mutex_lock(&s->lock);
    s->hint = (int64_t)(pos / s->bsize);
    s->light_until = now_ms() + LIGHT_MS;
    pthread_mutex_unlock(&s->lock);
}

int stream_ready_at(Stream *s, uint64_t pos) {
    int n = 0;
    pthread_mutex_lock(&s->lock);
    for (int64_t k = (int64_t)(pos / s->bsize); k < s->nblocks_total; k++) {
        Block *b = find_block(s, k);
        if (b && b->state == B_READY) n++;
        else break;
    }
    pthread_mutex_unlock(&s->lock);
    return n;
}

void stream_abort(Stream *s) {
    if (s) STORE(s->quit, 1);
}

void stream_close(Stream *s) {
    if (!s) return;
    STORE(s->quit, 1);
    for (int i = 0; i < s->thread_started; i++) pthread_join(s->threads[i], NULL);
    if (s->st_blocks)
        logf_("stream: %u blocks of %u KB over %u connections; the server took %u ms to start answering and %u ms per block, on average",
              s->st_blocks, s->bsize / 1024, s->st_conns, s->st_wait_ms / s->st_blocks, s->st_all_ms / s->st_blocks);
    for (int i = 0; i < s->nblocks; i++) free(s->blocks[i].data);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

Stream *stream_open(const char *url, char *err, int err_size) { return stream_open_ex(url, 0, err, err_size); }
