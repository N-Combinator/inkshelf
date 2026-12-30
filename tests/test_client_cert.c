/* test_client_cert.c — which .p12 is offered to which server (client_cert.c),
 * and how it is handed to an OpenSSL-based libcurl. */
#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "client_cert.h"

static int g_fail;
#define CHECK(cond, msg) do {                                  \
    if (cond) { printf("  ok   %s\n", msg); }                  \
    else      { printf("  FAIL %s\n", msg); g_fail++; }        \
} while (0)

static char g_cert[600], g_type[16], g_keypass[300];
CURLcode curl_easy_setopt(CURL *c, int opt, ...)
{
    (void)c;
    va_list ap;
    va_start(ap, opt);
    const char *v = va_arg(ap, const char *);
    va_end(ap);
    if (!v) v = "";
    if (opt == CURLOPT_SSLCERT) snprintf(g_cert, sizeof g_cert, "%s", v);
    if (opt == CURLOPT_SSLCERTTYPE) snprintf(g_type, sizeof g_type, "%s", v);
    if (opt == CURLOPT_KEYPASSWD) snprintf(g_keypass, sizeof g_keypass, "%s", v);
    return CURLE_OK;
}
curl_version_info_data *curl_version_info(int v)
{
    (void)v;
    static curl_version_info_data d = { "8.16.0", CURL_VERSION_SSL, "OpenSSL/3.0.0" };
    return &d;
}

static int is(const char *url, const char *want_path, const char *want_pass)
{
    char path[CLIENT_CERT_PATH_MAX], pass[CLIENT_CERT_PASS_MAX];
    return client_cert_get(url, path, pass) == 0 &&
           strcmp(path, want_path) == 0 && strcmp(pass, want_pass) == 0;
}

int main(void)
{
    char dir[] = "/tmp/inkshelf_certs_XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char conf[64], p12[64], want[96];
    snprintf(conf, sizeof conf, "%s/certs.txt", dir);
    snprintf(p12, sizeof p12, "%s/my reader.P12", dir);
    client_cert_set_path(conf);

    printf("client certificates:\n");
    char a[CLIENT_CERT_PATH_MAX], b[CLIENT_CERT_PASS_MAX];
    CHECK(client_cert_get("https://books.example/", a, b) == -1, "no file: no certificate");

    FILE *f = fopen(conf, "w");
    if (!f) return 1;
    fputs("\xEF\xBB\xBF# comment\r\n"
          "https://books.example  my reader.P12  pass word #1 \r\n"
          "https://nopass.example\t/abs/x.pfx\n"
          "https://missing.example gone.p12 x\n"
          "http://plain.example my reader.P12 x\n"
          "https://bad.example cert.pem x\n", f);
    fclose(f);
    CHECK(is("https://Books.Example:443/opds?x", p12, "pass word #1 "),
          "file name with a space, relative to the text file; password kept exactly");
    CHECK(is("https://nopass.example/", "/abs/x.pfx", ""), "absolute path, no password");
    CHECK(client_cert_get("https://bad.example/", a, b) == -1, "other file types are skipped");
    CHECK(client_cert_get("https://books.example:8443/", a, b) == -1, "other ports get none");

    char err[160] = "";
    CHECK(client_cert_apply(NULL, "https://books.example/", err, sizeof err) == -1 &&
          strstr(err, "not found: my reader.P12"), "a missing file is reported by name");
    f = fopen(p12, "w");
    if (f) fclose(f);
    snprintf(want, sizeof want, "%s", p12);
    CHECK(client_cert_apply(NULL, "https://books.example/", err, sizeof err) == 0 &&
          !strcmp(g_cert, want) && !strcmp(g_type, "P12") && !strcmp(g_keypass, "pass word #1 "),
          "OpenSSL gets the .p12 and its password");
    CHECK(client_cert_apply(NULL, "https://other.example/", err, sizeof err) == 0 &&
          !g_cert[0] && !g_type[0] && !g_keypass[0], "the next server gets nothing");
    CHECK(client_cert_apply(NULL, "http://plain.example/", err, sizeof err) == 0 && !g_cert[0],
          "plain http has no certificates");
    unlink(p12);
    unlink(conf);
    rmdir(dir);
    printf(g_fail ? "client_cert: FAILED (%d)\n" : "client_cert: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
