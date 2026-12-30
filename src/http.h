/*
 * http.h — tiny HTTP client wrapper around libcurl.
 *
 * Used to fetch OPDS feeds into memory. libcurl ships in the PocketBook SDK
 * toolchain. Kept deliberately
 * small: blocking GETs with sane defaults (redirect following, timeout,
 * identifying User-Agent).
 */

#ifndef INKSHELF_HTTP_H
#define INKSHELF_HTTP_H

#include <stddef.h>

#include <curl/curl.h>

#define HTTP_ERR_LEN 160

/* http_get_mem: the server answered 401, so it wants a (different) login. */
#define HTTP_NEED_LOGIN (-2)

/*
 * GET `url` into a freshly allocated, NUL-terminated buffer.
 * On success returns 0, sets *out_buf (caller frees) and *out_len.
 * If `final_url` is not NULL it receives the address that answered after any
 * redirects (caller frees; also for HTTP_NEED_LOGIN; may be NULL). If
 * `lasting_url` is not NULL it receives the address to remember: it
 * includes permanent redirects, but not temporary ones (caller frees; also
 * for HTTP_NEED_LOGIN; may be NULL).
 * On failure returns HTTP_NEED_LOGIN or -1 and writes a message into err (if
 * non-NULL).
 */
int http_get_mem(const char *url, char **out_buf, size_t *out_len,
                 char **final_url, char **lasting_url, char *err, size_t errsz);

/*
 * Apply inkshelf's TLS settings (see http.c for why peer verification is off)
 * to a libcurl handle. Call it on every handle that may fetch an https:// URL.
 */
void http_apply_tls(CURL *curl);

/*
 * Point a handle at `url`, with the login (auth.h), the custom headers
 * (headers.h) and the client certificate (client_cert.h) of that server, if
 * any. `*headers` starts as NULL and belongs to the handle: free it with
 * curl_slist_free_all() after curl_easy_cleanup().
 * Use it instead of setting CURLOPT_URL. It turns curl's own redirect
 * handling off; call http_follow_redirect() after each transfer instead.
 * Returns 0, or -1 with a message in `err`.
 */
int http_set_url(CURL *curl, const char *url, struct curl_slist **headers,
                 char *err, size_t errsz);

/*
 * After a finished transfer: 1 if the server redirected and the handle now
 * points at the new address, so run it again; 0 if this was the final answer;
 * -1 with a message in `err` if the redirect cannot be followed. `hops` counts
 * them and starts at 0.
 */
int http_follow_redirect(CURL *curl, struct curl_slist **headers, int *hops,
                         char *err, size_t errsz);

#endif /* INKSHELF_HTTP_H */
