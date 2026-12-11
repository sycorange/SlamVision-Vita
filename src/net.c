#include "net.h"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <stdlib.h>
#include <string.h>

extern const char cacert_pem[];
extern const size_t cacert_pem_len;

/* One certificate store for the whole run. On the Vita every OpenSSL object
   with a lock costs kernel objects, so it's built once and shared. */
static X509_STORE *ca_store = NULL;

static void log_ssl_errors(const char *what) {
    unsigned long e;
    int shown = 0;
    while ((e = ERR_get_error()) != 0) {
        if (shown++ < 3) {
            char buf[256];
            ERR_error_string_n(e, buf, sizeof(buf));
            logf_("tls: %s: %s", what, buf);
        }
    }
}

int net_init(void) {
    curl_global_init(CURL_GLOBAL_ALL);
    logf_("net: %s", curl_version());
    X509_STORE *store = X509_STORE_new();
    BIO *bio = BIO_new_mem_buf(cacert_pem, (int)cacert_pem_len);
    if (!store || !bio) { log_ssl_errors("store setup"); return -1; }
    int ok = 0, bad = 0;
    ERR_clear_error();
    for (;;) {
        X509 *x = PEM_read_bio_X509(bio, NULL, NULL, NULL);
        if (!x) {
            unsigned long e = ERR_peek_last_error();
            if (ERR_GET_LIB(e) == ERR_LIB_PEM && ERR_GET_REASON(e) == PEM_R_NO_START_LINE) { ERR_clear_error(); break; }
            bad++;
            log_ssl_errors("cert unreadable");
            if (bad > 5) break;
            continue;
        }
        if (X509_STORE_add_cert(store, x)) ok++;
        else { bad++; log_ssl_errors("cert not added"); }
        X509_free(x);
    }
    BIO_free(bio);
    // The full Mozilla root list ships as a hashed folder: OpenSSL loads only
    // the roots a connection needs, which keeps the Vita's kernel-object use low.
    X509_LOOKUP *lookup = X509_STORE_add_lookup(store, X509_LOOKUP_hash_dir());
    int dir_ok = lookup && X509_LOOKUP_add_dir(lookup, "app0:certs", X509_FILETYPE_PEM);
    if (!dir_ok) log_ssl_errors("cert folder");
    logf_("tls: loaded %d CA certs, skipped %d, cert folder %s", ok, bad, dir_ok ? "on" : "FAILED");
    if (!ok && !dir_ok) { X509_STORE_free(store); return -1; }
    ca_store = store;
    return 0;
}

static CURLcode ssl_ctx_cb(CURL *curl, void *sslctx, void *parm) {
    (void)curl;
    (void)parm;
    if (!ca_store) return CURLE_SSL_CACERT_BADFILE;
    X509_STORE_up_ref(ca_store);  // the SSL_CTX takes one reference
    SSL_CTX_set_cert_store((SSL_CTX *)sslctx, ca_store);
    return CURLE_OK;
}

#include <sys/socket.h>

/* Bigger socket receive buffers: on far-away servers a small TCP window is
   what limits download speed. */
static int sockopt_cb(void *ud, curl_socket_t fd, curlsocktype purpose) {
    (void)ud;
    (void)purpose;
    static int logged = 0;
    // 128 KB: v10's 512 KB on four sockets at once froze the Vita's network stack.
    int before = 0, after = 0, want = 80 * 1024;  // six connections share the Vita's small network pool (about 850 KB)
    socklen_t len = sizeof(before);
    getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &before, &len);
    int r = setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want));
    len = sizeof(after);
    getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &after, &len);
    if (!logged) { logged = 1; logf_("net: socket receive buffer %d -> %d bytes (rc %d)", before, after, r); }
    return CURL_SOCKOPT_OK;
}

void net_setup_tls(CURL *c) {
    curl_easy_setopt(c, CURLOPT_SOCKOPTFUNCTION, sockopt_cb);
    curl_easy_setopt(c, CURLOPT_BUFFERSIZE, 256L * 1024L);
    curl_easy_setopt(c, CURLOPT_CAINFO, NULL);
    curl_easy_setopt(c, CURLOPT_CAPATH, NULL);
    curl_easy_setopt(c, CURLOPT_SSL_CTX_FUNCTION, ssl_ctx_cb);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "SlamVision-Vita/36 (unofficial PS Vita client by sycorange)");
}

typedef struct {
    char *buf;
    size_t len, cap;
} Buf;

static size_t buf_write(char *data, size_t size, size_t nmemb, void *ud) {
    Buf *b = ud;
    size_t n = size * nmemb;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 16384;
        while (nc < b->len + n + 1) nc *= 2;
        if (nc > 8 * 1024 * 1024) return 0;  // API answers are small; refuse anything huge
        char *t = realloc(b->buf, nc);
        if (!t) return 0;
        b->buf = t;
        b->cap = nc;
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
    b->buf[b->len] = 0;
    return n;
}

long http_get(const char *url, char **out, size_t *len) {
    CURL *c = curl_easy_init();
    if (!c) { *out = NULL; if (len) *len = 0; return -1; }
    long code = http_get_on(c, url, out, len);
    curl_easy_cleanup(c);
    return code;
}

long http_get_on(CURL *c, const char *url, char **out, size_t *len) {
    *out = NULL;
    if (len) *len = 0;
    Buf b = {0};
    char err[CURL_ERROR_SIZE] = "";
    net_setup_tls(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, buf_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    CURLcode rc = curl_easy_perform(c);
    long code = -1;
    if (rc == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    else {
        logf_("http: %s failed: %s %s", url, curl_easy_strerror(rc), err);
        log_ssl_errors("http");
    }
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, NULL);  // both point at this call's own variables
    curl_easy_setopt(c, CURLOPT_WRITEDATA, NULL);
    if (code == 200 && b.buf) {
        *out = b.buf;
        if (len) *len = b.len;
    } else {
        free(b.buf);
    }
    return code;
}
