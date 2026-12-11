// HTTPS helpers shared by the API calls and the video stream.
#ifndef NET_H
#define NET_H

#include <curl/curl.h>
#include <stddef.h>

void logf_(const char *fmt, ...);

// Loads the root certificates once. Call from the main thread at start-up.
int net_init(void);
// Applies the TLS settings (shared certificate store) to a curl handle.
void net_setup_tls(CURL *c);
// GET into a malloc'd, 0-terminated buffer. Returns HTTP status, or -1.
long http_get(const char *url, char **out, size_t *len);
// The same on a handle the caller keeps: further requests to the same server reuse its connection.
long http_get_on(CURL *c, const char *url, char **out, size_t *len);

#endif
