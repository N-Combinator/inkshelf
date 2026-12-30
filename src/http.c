/*
 * http.c — libcurl-backed HTTP GET (see http.h).
 *
 * For the incremental download API used by the book-download screen
 * see download.c.
 */

#define _POSIX_C_SOURCE 200809L   /* localtime_r */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <curl/curl.h>

#include "auth.h"
#include "client_cert.h"
#include "headers.h"
#include "http.h"
#include "net.h"

#define HTTP_UA       "inkshelf/1.0 (PocketBook)"
#define HTTP_RETRIES  2            /* extra attempts on transient WiFi errors */
#define HTTP_TIMEOUT  30L
#define HTTP_MAX_REDIRS 5
#define HTTP_MAX_BODY (32 * 1024 * 1024)   /* 32 MB cap for in-memory feeds */

/* Diagnostic log on the user partition. Best-effort: if it can't be opened
 * (e.g. host build where /mnt/ext1 doesn't exist) logging is silently skipped.
 * Override at build time with -DHTTP_LOG_PATH=\"...\" for host testing. */
#ifndef HTTP_LOG_PATH
#define HTTP_LOG_PATH "/mnt/ext1/inkshelf.log"
#endif

static void http_log(const char *fmt, ...)
{
    FILE *lf = fopen(HTTP_LOG_PATH, "a");
    if (!lf) return;

    time_t now = time(NULL);
    struct tm tmv;
    char ts[32] = "";
    if (localtime_r(&now, &tmv))
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(lf, "%s ", ts);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(lf, fmt, ap);
    va_end(ap);

    fputc('\n', lf);
    fclose(lf);
}

/* Log the libcurl build once: the SSL feature flag + backend answer the key
 * question of whether HTTPS catalogs can work at all on this firmware. */
static void http_log_env_once(void)
{
    static int done = 0;
    if (done) return;
    done = 1;

    curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
    if (!v) { http_log("libcurl: version info unavailable"); return; }
    http_log("libcurl %s | ssl=%s | backend=%s",
             v->version ? v->version : "?",
             (v->features & CURL_VERSION_SSL) ? "yes" : "NO",
             v->ssl_version ? v->ssl_version : "(none)");
}

/* Append a short, printable snippet of a response body to the log so a block
 * page or unexpected payload is visible after the fact. */
static void http_log_snippet(const char *data, size_t len)
{
    if (!data || len == 0) { http_log("  body: (empty)"); return; }
    size_t n = len < 200 ? len : 200;
    char snip[201];
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)data[i];
        snip[o++] = (c == '\n' || c == '\r' || c == '\t') ? ' '
                  : (c >= 0x20 && c < 0x7f) ? (char)c : '.';
    }
    snip[o] = '\0';
    http_log("  body[0..%zu]: %s", n, snip);
}

typedef struct {
    char *data;
    size_t len;
    int overflow;
} membuf;

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    membuf *m = ud;
    size_t add = size * nmemb;

    if (m->len + add > HTTP_MAX_BODY) {
        m->overflow = 1;
        return 0;   /* abort transfer */
    }
    char *p = realloc(m->data, m->len + add + 1);
    if (!p) return 0;
    m->data = p;
    memcpy(m->data + m->len, ptr, add);
    m->len += add;
    m->data[m->len] = '\0';
    return add;
}

static void set_err(char *err, size_t errsz, const char *msg)
{
    if (err && errsz) {
        strncpy(err, msg, errsz - 1);
        err[errsz - 1] = '\0';
    }
}

/* Apply shared TLS options to a handle.
 *
 * PocketBook firmware's libcurl is built against NSS (e.g. NSS/3.30.2), not
 * OpenSSL. NSS does not honour CURLOPT_CAINFO pointed at a PEM bundle — it
 * expects an NSS certificate database — so every attempt to supply a CA file
 * failed the handshake with CURLE_SSL_CACERT_BADFILE (curl 77) no matter how
 * valid the bundle was. Rather than ship and maintain an NSS cert DB, we turn
 * off peer/host verification in exchange for catalogs that actually load.
 * For public feeds that exposes nothing. A login (see http_set_url) is only
 * safe from passive eavesdropping, not from someone impersonating the server,
 * so the login screen says so before the user types a password.
 * Every handle that may fetch https:// must come through here: download.c
 * builds its own handle for books and once skipped it, so catalogs loaded but
 * book downloads failed with NSS's "issuer ... not trusted" on firmware 6.8. */
void http_apply_tls(CURL *curl)
{
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
}

static void add_header(const char *header, void *ud)
{
    struct curl_slist **list = ud;
    struct curl_slist *l = curl_slist_append(*list, header);
    if (l) *list = l;
}

int http_set_url(CURL *curl, const char *url, struct curl_slist **headers,
                 char *err, size_t errsz)
{
    /* curl can follow redirects by itself, but which options it then drops for
     * another server depends on its version. Following them here means every
     * hop gets exactly what belongs to that server. */
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    if (curl_easy_setopt(curl, CURLOPT_URL, url) != CURLE_OK) {
        set_err(err, errsz, "out of memory");
        return -1;
    }
    if (client_cert_apply(curl, url, err, errsz) != 0) return -1;

    char user[AUTH_USER_MAX], pass[AUTH_PASS_MAX];
    int login = auth_get(url, user, pass) == 0;
    curl_easy_setopt(curl, CURLOPT_HTTPAUTH, auth_is_digest(url) ? (long)CURLAUTH_DIGEST
                                                               : (long)CURLAUTH_BASIC);
    curl_easy_setopt(curl, CURLOPT_USERNAME, login ? user : NULL);
    curl_easy_setopt(curl, CURLOPT_PASSWORD, login ? pass : NULL);

    /* curl keeps using the list, so the old one goes only after the switch. */
    struct curl_slist *list = NULL;
    int n = headers_each(url, add_header, &list);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_slist_free_all(*headers);
    *headers = list;
    if (n) http_log("  %d custom header(s)", n);
    return 0;
}

int http_follow_redirect(CURL *curl, struct curl_slist **headers, int *hops,
                         char *err, size_t errsz)
{
    long status = 0;
    char *to = NULL;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (status < 300 || status >= 400) return 0;
    curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &to);
    if (!to) return 0;

    if (++*hops > HTTP_MAX_REDIRS) {
        set_err(err, errsz, "Too many redirects");
        return -1;
    }
    if (strncasecmp(to, "https://", 8) != 0 && strncasecmp(to, "http://", 7) != 0) {
        set_err(err, errsz, "Redirect to an unsupported address");
        return -1;
    }
    /* `to` belongs to the handle: copy it before changing the handle. */
    char *url = strdup(to);
    if (!url) {
        set_err(err, errsz, "out of memory");
        return -1;
    }
    int rc = http_set_url(curl, url, headers, err, errsz);
    free(url);
    return rc == 0 ? 1 : -1;
}

/* Transient errors worth a retry: the reader's WiFi drops in and out, so a DNS
 * miss, failed connect, timeout or a mid-transfer socket error is often gone by
 * the next attempt. Auth/TLS/protocol failures are not retried — they would
 * just fail again. */
static int http_err_transient(CURLcode rc)
{
    switch (rc) {
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_CONNECT:
    case CURLE_OPERATION_TIMEDOUT:
    case CURLE_GOT_NOTHING:
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR:
        return 1;
    default:
        return 0;
    }
}

/* Run the configured transfer, retrying transient network failures a couple of
 * times. `reset` clears any per-attempt accumulator before each retry.
 *
 * Before every attempt we make sure WiFi is actually connected: the firmware
 * powers the radio down on its idle timer, and NetConnect() returns before the
 * interface is routable again, so without the wait the retries just race a
 * still-waking radio and all fail (observed: connect errors retried, all rc=7).
 * If the radio can't be brought back within the budget we set *offline and stop
 * — the caller turns that into a clear "no connection" message. */
static CURLcode http_perform_retry(CURL *curl, void (*reset)(void *), void *ud,
                                   int *offline)
{
    CURLcode rc = CURLE_OK;
    if (offline) *offline = 0;
    for (int attempt = 0; attempt <= HTTP_RETRIES; attempt++) {
        if (attempt > 0 && reset) reset(ud);

        if (!net_wait_online(NET_WAIT_TIMEOUT_MS, NET_WAIT_POLL_MS)) {
            http_log("  WiFi did not reconnect within %dms — aborting",
                     NET_WAIT_TIMEOUT_MS);
            if (offline) *offline = 1;
            if (rc == CURLE_OK) rc = CURLE_COULDNT_CONNECT;
            break;
        }
        if (attempt > 0)
            http_log("  retry %d/%d (prev rc=%d, WiFi reconnected)",
                     attempt, HTTP_RETRIES, rc);

        rc = curl_easy_perform(curl);
        if (rc == CURLE_OK || !http_err_transient(rc))
            break;
    }
    return rc;
}

static void membuf_reset(void *ud)
{
    membuf *m = ud;
    free(m->data);
    m->data = NULL;
    m->len = 0;
    m->overflow = 0;
}

/* Is it safe to forget `from` and use `to` from now on? The server says so with
 * 301 and 308. Proxies often send a mere 302 from http to https, but that
 * cannot sensibly change either. */
static int redirect_is_lasting(long status, const char *from, const char *to)
{
    if (status == 301 || status == 308) return 1;
    if (strncasecmp(from, "http://", 7) != 0 || strncasecmp(to, "https://", 8) != 0 ||
        !auth_same_host(from, to))
        return 0;
    from += 7;
    to += 8;
    from += strcspn(from, "/?#");
    to += strcspn(to, "/?#");
    return strcmp(*from ? from : "/", *to ? to : "/") == 0;
}

int http_get_mem(const char *url, char **out_buf, size_t *out_len,
                 char **final_url, char **lasting_url, char *err, size_t errsz)
{
    if (!url || !out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;
    if (final_url) *final_url = NULL;
    if (lasting_url) *lasting_url = NULL;

    CURL *curl = curl_easy_init();
    if (!curl) {
        set_err(err, errsz, "curl init failed");
        return -1;
    }

    membuf m = {0};
    struct curl_slist *headers = NULL;
    char curlerr[CURL_ERROR_SIZE] = {0};

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &m);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, HTTP_UA);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, HTTP_TIMEOUT);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curlerr);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");   /* allow gzip */
    http_apply_tls(curl);
    http_log_env_once();
    http_log("GET %s", url ? url : "(null)");
    char seterr[HTTP_ERR_LEN] = "";
    if (http_set_url(curl, url, &headers, seterr, sizeof seterr) != 0) {
        http_log("  not sent: %s", seterr);
        set_err(err, errsz, seterr);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        return -1;
    }

    /* `at` is where we are, `lasting` the last address before a redirect that
     * may be different next time. They are not read back from curl: newer
     * versions remove a login that is part of the address. */
    char *at = strdup(url), *lasting = strdup(url);
    int offline = 0, hops = 0, moved = 0, still_lasting = 1;
    CURLcode rc;
    do {
        membuf_reset(&m);
        rc = http_perform_retry(curl, membuf_reset, &m, &offline);
        char *to = NULL;
        if (rc == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &to);
        if (to && at) {
            long code = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            still_lasting = still_lasting && redirect_is_lasting(code, at, to);
            free(at);
            at = strdup(to);
            if (still_lasting) { free(lasting); lasting = strdup(to); }
        }
        moved = rc == CURLE_OK ? http_follow_redirect(curl, &headers, &hops, err, errsz) : 0;
        if (moved > 0) http_log("  redirect %d", hops);
    } while (moved > 0);
    if (moved < 0) {
        http_log("  redirect refused");
        free(at);
        free(lasting);
        free(m.data);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        return -1;
    }
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    http_log("  -> rc=%d (%s) | http=%ld | bytes=%zu | tls=verify-off",
             rc, curl_easy_strerror(rc), status, m.len);
    http_log_snippet(m.data, m.len);

    if (rc != CURLE_OK) {
        free(at);
        free(lasting);
        if (offline) {
            set_err(err, errsz, "No network connection — check WiFi");
        } else if (m.overflow) {
            set_err(err, errsz, "response too large");
        } else {
            /* Lead the message with the numeric CURLcode so a photo of the
             * dialog is enough to diagnose (60=cert, 6=DNS, 7=connect, ...).
             * Sized to the curl error buffer; set_err truncates into errsz. */
            char cmsg[CURL_ERROR_SIZE + 32];
            snprintf(cmsg, sizeof cmsg, "curl %d: %s", rc,
                     curlerr[0] ? curlerr : curl_easy_strerror(rc));
            set_err(err, errsz, cmsg);
        }
        free(m.data);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        return -1;
    }
    int need_login = status == 401;
    if (need_login) {
        /* Digest does not reveal the password, so prefer it. A server that
         * names no method at all gets the usual one. */
        long offered = 0;
        curl_easy_getinfo(curl, CURLINFO_HTTPAUTH_AVAIL, &offered);
        auth_asked_for(at, (offered & (long)CURLAUTH_DIGEST) != 0);
        if (offered && !(offered & (long)(CURLAUTH_BASIC | CURLAUTH_DIGEST)))
            need_login = 0;
    }
    if (final_url && (status < 400 || need_login)) { *final_url = at; at = NULL; }
    if (lasting_url && (status < 400 || need_login)) { *lasting_url = lasting; lasting = NULL; }
    free(at);
    free(lasting);
    if (status >= 400) {
        char msg[HTTP_ERR_LEN];
        snprintf(msg, sizeof(msg), status == 401 && !need_login
                 ? "HTTP %ld: the server wants a kind of login that inkshelf does not support"
                 : "HTTP %ld from server", status);
        set_err(err, errsz, msg);
        free(m.data);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        return need_login ? HTTP_NEED_LOGIN : -1;
    }

    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);

    if (!m.data) {
        /* Empty but successful response. */
        m.data = calloc(1, 1);
        if (!m.data) { set_err(err, errsz, "out of memory"); return -1; }
    }
    *out_buf = m.data;
    *out_len = m.len;
    return 0;
}
