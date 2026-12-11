// Reads a remote file over HTTPS in 512 KB blocks, with a background thread
// that fetches ahead of the reader. Feeds the Vita's video player.
#ifndef STREAM_H
#define STREAM_H

#include <stdint.h>

typedef struct Stream Stream;

// Resolves redirects and the file size (blocking), then starts the download thread.
Stream *stream_open(const char *url, char *err, int err_size);
// heavy = 1: six connections (three otherwise) and a much bigger read-ahead, for 1080p files.
Stream *stream_open_ex(const char *url, int heavy, char *err, int err_size);
// The two halves of stream_open_ex, for callers that already know where the file is:
// stream_resolve follows the redirects and finds the size (0 on success);
// stream_open_at starts a stream on an address resolved earlier, without asking again.
int stream_resolve(const char *url, char *out_url, int out_size, uint64_t *total, char *err, int err_size);
Stream *stream_open_at(const char *url, const char *resolved, uint64_t total, int heavy, char *err, int err_size);
// When the servers holding a file are known: asks them all at once and returns the
// index of the first to answer (its address and the file size filled in), or -1.
#define STREAM_ALTS_MAX 4
int stream_resolve_race(const char *const *urls, int n, char *out_url, int out_size, uint64_t *total, char *err, int err_size);
// The same list for a running stream: it moves between them by itself when one is
// too slow, and at once when one fails or stays silent at the start.
void stream_set_alternates(Stream *s, const char *const *urls, int n);
// Start of a channel. stream_expect_jump: the reader will soon jump elsewhere, so
// little is fetched ahead of it meanwhile. stream_hint: where it will jump to; that
// region is fetched with whatever the reader isn't using. Both end when a read
// arrives in the hinted region, or after 45 s.
void stream_expect_jump(Stream *s);
void stream_hint(Stream *s, uint64_t pos);
void stream_no_jump(Stream *s);  // there will be no jump after all
// Before the jump the reader will not read past end_pos (the end of the index, once
// its size is known): nothing beyond the block after it is fetched until the jump.
void stream_read_limit(Stream *s, uint64_t end_pos);
// The reader's first read will be at pos (the caller already has what comes before):
// starts the downloads there without waiting for that read.
void stream_start_at(Stream *s, uint64_t pos);
// Complete blocks in a row from this position (for logs and tests).
int stream_ready_at(Stream *s, uint64_t pos);
// Returns bytes read, 0 at end of file, -1 on error.
int stream_read(Stream *s, uint8_t *buf, uint64_t pos, uint32_t len);
uint64_t stream_size(Stream *s);
// Makes any waiting or future read return -1 and cancels the current download.
// Call before stopping the video player so it isn't stuck in a read.
void stream_abort(Stream *s);
void stream_close(Stream *s);

// What playback needs, in kbps. With this set, downloads that stay below it while
// the reader has nothing in reserve make the stream try another mirror.
void stream_set_need(Stream *s, uint32_t kbps);
void stream_test_window(uint32_t ms);
void stream_mirror(Stream *s, char *out, int n);  // the mirror in use now  // tests: how long a mirror is measured

// For the on-screen stats.
uint32_t stream_kbps(Stream *s);
int stream_buffered_blocks(Stream *s);

#endif
