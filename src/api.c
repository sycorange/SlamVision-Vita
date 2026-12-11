#include "api.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t n, const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v) && v->valuestring) snprintf(dst, n, "%s", v->valuestring);
    else dst[0] = 0;
}

int api_parse_channels(const char *json, Channel **out) {
    *out = NULL;
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsArray(root)) { cJSON_Delete(root); return -1; }
    int total = cJSON_GetArraySize(root);
    Channel *list = calloc(total > 0 ? total : 1, sizeof(Channel));
    int n = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, root) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "archived"))) continue;
        Channel *ch = &list[n];
        copy_str(ch->id, sizeof(ch->id), c, "id");
        if (!ch->id[0]) continue;
        copy_str(ch->callsign, sizeof(ch->callsign), c, "callsign");
        copy_str(ch->name, sizeof(ch->name), c, "name");
        copy_str(ch->category, sizeof(ch->category), c, "category");
        const cJSON *num = cJSON_GetObjectItemCaseSensitive(c, "number");
        ch->number = cJSON_IsNumber(num) ? num->valueint : n + 1;
        n++;
    }
    cJSON_Delete(root);
    // keep them in channel-number order
    for (int i = 1; i < n; i++) {
        Channel t = list[i];
        int j = i - 1;
        while (j >= 0 && list[j].number > t.number) { list[j + 1] = list[j]; j--; }
        list[j + 1] = t;
    }
    *out = list;
    return n;
}

int api_parse_now(const char *json, NowPlaying *np) {
    memset(np, 0, sizeof(*np));
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int rc = -1;
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *prog = cur ? cJSON_GetObjectItemCaseSensitive(cur, "program") : NULL;
    if (prog) {
        copy_str(np->title, sizeof(np->title), prog, "title");
        copy_str(np->episode, sizeof(np->episode), prog, "episode");
        copy_str(np->stream_url, sizeof(np->stream_url), prog, "stream_url");
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(prog, "duration");
        np->duration = cJSON_IsNumber(d) ? d->valuedouble : 0;
        const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, "offset_seconds");
        np->offset = cJSON_IsNumber(o) ? o->valuedouble : 0;
        if (np->offset < 0) np->offset = 0;
        if (np->stream_url[0]) rc = 0;
    }
    const cJSON *next = cJSON_GetObjectItemCaseSensitive(root, "up_next");
    const cJSON *n0 = cJSON_IsArray(next) ? cJSON_GetArrayItem(next, 0) : NULL;
    const cJSON *np0 = n0 ? cJSON_GetObjectItemCaseSensitive(n0, "program") : NULL;
    if (np0) copy_str(np->next_title, sizeof(np->next_title), np0, "title");
    cJSON_Delete(root);
    return rc;
}

/* ---------- guide ---------- */

static long long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

double api_parse_time(const char *iso) {
    if (!iso) return 0;
    int y, mo, d, h, mi;
    double s;
    if (sscanf(iso, "%d-%d-%dT%d:%d:%lf", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
    double t = (double)days_from_civil(y, mo, d) * 86400.0 + h * 3600.0 + mi * 60.0 + s;
    // optional "+hh:mm" / "-hh:mm" offset after the seconds
    const char *p = strchr(iso + 19, '+');
    if (!p) p = strchr(iso + 19, '-');
    if (p) {
        int oh = 0, om = 0;
        if (sscanf(p + 1, "%d:%d", &oh, &om) >= 1) t -= (*p == '+' ? 1 : -1) * (oh * 3600.0 + om * 60.0);
    }
    return t;
}

int api_parse_guide(const char *json, const Channel *channels, int nchannels, Guide *g) {
    memset(g, 0, sizeof(*g));
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(root, "rows");
    if (!cJSON_IsArray(rows)) { cJSON_Delete(root); return -1; }
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "server_time");
    g->server_time = cJSON_IsString(st) ? api_parse_time(st->valuestring) : 0;
    const cJSON *ws = cJSON_GetObjectItemCaseSensitive(root, "window_start");
    const cJSON *we = cJSON_GetObjectItemCaseSensitive(root, "window_end");
    g->window_start = cJSON_IsString(ws) ? api_parse_time(ws->valuestring) : g->server_time;
    g->window_end = cJSON_IsString(we) ? api_parse_time(we->valuestring) : g->server_time + 3 * 3600;
    g->nrows = nchannels;
    g->rows = calloc(nchannels > 0 ? nchannels : 1, sizeof(GuideRow));
    for (int i = 0; i < nchannels; i++) g->rows[i].channel = i;
    const cJSON *r;
    cJSON_ArrayForEach(r, rows) {
        const cJSON *ch = cJSON_GetObjectItemCaseSensitive(r, "channel");
        const cJSON *id = ch ? cJSON_GetObjectItemCaseSensitive(ch, "id") : NULL;
        if (!cJSON_IsString(id)) continue;
        int idx = -1;
        for (int i = 0; i < nchannels; i++)
            if (!strcmp(channels[i].id, id->valuestring)) { idx = i; break; }
        if (idx < 0) continue;
        const cJSON *slots = cJSON_GetObjectItemCaseSensitive(r, "slots");
        int n = cJSON_IsArray(slots) ? cJSON_GetArraySize(slots) : 0;
        if (n <= 0) continue;
        GuideRow *gr = &g->rows[idx];
        free(gr->slots);
        gr->slots = calloc(n, sizeof(GuideSlot));
        gr->nslots = 0;
        const cJSON *sl;
        cJSON_ArrayForEach(sl, slots) {
            GuideSlot *gs = &gr->slots[gr->nslots];
            const cJSON *pr = cJSON_GetObjectItemCaseSensitive(sl, "program");
            if (pr) {
                copy_str(gs->title, sizeof(gs->title), pr, "title");
                copy_str(gs->episode, sizeof(gs->episode), pr, "episode");
            }
            const cJSON *s0 = cJSON_GetObjectItemCaseSensitive(sl, "start");
            const cJSON *s1 = cJSON_GetObjectItemCaseSensitive(sl, "end");
            gs->start = cJSON_IsString(s0) ? api_parse_time(s0->valuestring) : 0;
            gs->end = cJSON_IsString(s1) ? api_parse_time(s1->valuestring) : 0;
            if (gs->end > gs->start) gr->nslots++;
        }
    }
    cJSON_Delete(root);
    return 0;
}

void api_free_guide(Guide *g) {
    for (int i = 0; i < g->nrows; i++) free(g->rows[i].slots);
    free(g->rows);
    memset(g, 0, sizeof(*g));
}

/* ---------- archive.org: the servers that hold a file ---------- */

int api_archive_split(const char *url, char *item, int item_size, const char **path) {
    static const char pre[] = "https://archive.org/download/";
    if (strncmp(url, pre, sizeof(pre) - 1)) return 0;
    const char *p = url + sizeof(pre) - 1, *slash = strchr(p, '/');
    if (!slash || slash == p || slash - p >= item_size || !slash[1]) return 0;
    for (const char *q = p; q < slash; q++)  // item names are plain: anything else is not put into a request
        if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '-' || *q == '_' || *q == '.')) return 0;
    memcpy(item, p, slash - p);
    item[slash - p] = 0;
    *path = slash + 1;
    return 1;
}

static int host_ok(const char *h) {
    size_t n = strlen(h);
    static const char suf[] = ".archive.org";
    if (n < sizeof(suf) + 1 || n > 100 || strcmp(h + n - (sizeof(suf) - 1), suf)) return 0;
    for (const char *q = h; *q; q++)
        if (!((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '-' || *q == '.')) return 0;
    return 1;
}

static int dir_ok(const char *d) {
    if (d[0] != '/' || strlen(d) > 300 || strstr(d, "..")) return 0;
    for (const char *q = d; *q; q++)
        if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || strchr("/-_.", *q))) return 0;
    return 1;
}

static int add_url(char urls[][API_URL_MAX], int n, int max, const char *host, const char *dir, const char *path) {
    if (n >= max || !host_ok(host) || !dir_ok(dir)) return n;
    char u[API_URL_MAX];
    if (snprintf(u, sizeof(u), "https://%s%s/%s", host, dir, path) >= (int)sizeof(u)) return n;
    for (int i = 0; i < n; i++)
        if (!strcmp(urls[i], u)) return n;
    strcpy(urls[n], u);
    return n + 1;
}

int api_parse_alt_locations(const char *json, const char *path, char urls[][API_URL_MAX], int n, int max, char *dir_out, int dir_size) {
    cJSON *root = cJSON_Parse(json);
    const cJSON *res = cJSON_GetObjectItemCaseSensitive(root, "result");
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(res, "workable");
    const cJSON *e;
    if (cJSON_IsArray(list)) {
        cJSON_ArrayForEach(e, list) {
            const cJSON *s = cJSON_GetObjectItemCaseSensitive(e, "server"), *d = cJSON_GetObjectItemCaseSensitive(e, "dir");
            if (!cJSON_IsString(s) || !cJSON_IsString(d)) continue;
            int before = n;
            n = add_url(urls, n, max, s->valuestring, d->valuestring, path);
            if (n > before && dir_out && !dir_out[0]) snprintf(dir_out, dir_size, "%s", d->valuestring);
        }
    }
    cJSON_Delete(root);
    return n;
}

int api_parse_dir(const char *json, char *dir, int size) {
    cJSON *root = cJSON_Parse(json);
    const cJSON *res = cJSON_GetObjectItemCaseSensitive(root, "result");
    int ok = cJSON_IsString(res) && dir_ok(res->valuestring) && (int)strlen(res->valuestring) < size;
    if (ok) strcpy(dir, res->valuestring);
    cJSON_Delete(root);
    return ok;
}

int api_parse_workable(const char *json, const char *dir, const char *path, char urls[][API_URL_MAX], int n, int max) {
    cJSON *root = cJSON_Parse(json);
    const cJSON *res = cJSON_GetObjectItemCaseSensitive(root, "result");
    const cJSON *e;
    if (cJSON_IsArray(res)) {
        cJSON_ArrayForEach(e, res)
            if (cJSON_IsString(e)) n = add_url(urls, n, max, e->valuestring, dir, path);
    }
    cJSON_Delete(root);
    return n;
}
