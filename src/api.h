// SlamVision API parsing (platform independent, tested on PC).
#ifndef API_H
#define API_H

#define API_BASE "https://ring-channel-tv.emergent.host/api"

typedef struct {
    char id[64];
    int number;
    char callsign[24];
    char name[96];
    char category[32];
} Channel;

typedef struct {
    char title[192];
    char episode[96];
    char stream_url[1024];
    double duration;  // seconds
    double offset;    // seconds into the program right now
    char next_title[192];
} NowPlaying;

typedef struct {
    char title[128];
    char episode[64];
    double start, end;  // seconds since 1970 (UTC)
} GuideSlot;

typedef struct {
    int channel;  // index into the parsed channel list
    GuideSlot *slots;
    int nslots;
} GuideRow;

typedef struct {
    double server_time;
    double window_start, window_end;
    GuideRow *rows;  // one per channel, same order as the channel list
    int nrows;
} Guide;

// "2026-12-10T06:47:26.480000Z" -> seconds since 1970. Returns 0 on failure.
double api_parse_time(const char *iso);
// Parses /api/guide. Rows are matched to channels by id; channels with no row get an empty one.
int api_parse_guide(const char *json, const Channel *channels, int nchannels, Guide *g);
void api_free_guide(Guide *g);

/* archive.org keeps each file on several servers and its download address picks
   one of them unseen. Its metadata service names them, so the app can ask each
   one itself and use whichever answers first.
   api_archive_split: "https://archive.org/download/<item>/<path>" -> item, path (1 when it is such an address).
   The parsers add one address per server ("https://<server><dir>/<path>") and return the new count. */
#define API_URL_MAX 1024
int api_archive_split(const char *url, char *item, int item_size, const char **path);
int api_parse_alt_locations(const char *json, const char *path, char urls[][API_URL_MAX], int n, int max, char *dir_out, int dir_size);
int api_parse_dir(const char *json, char *dir, int size);
int api_parse_workable(const char *json, const char *dir, const char *path, char urls[][API_URL_MAX], int n, int max);

// Parses /api/channels. Skips archived channels. Returns count (caller frees *out), or -1.
int api_parse_channels(const char *json, Channel **out);
// Parses /api/channels/<id>/now. Returns 0 on success.
int api_parse_now(const char *json, NowPlaying *np);

#endif
