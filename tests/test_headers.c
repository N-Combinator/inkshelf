/* test_headers.c — unit tests for the per-server HTTP headers (headers.c). */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "headers.h"

static int g_fail;
#define CHECK(cond, msg) do {                                  \
    if (cond) { printf("  ok   %s\n", msg); }                  \
    else      { printf("  FAIL %s\n", msg); g_fail++; }        \
} while (0)

static char g_got[8192];
static void collect(const char *h, void *ud)
{
    (void)ud;
    strcat(g_got, h);
    strcat(g_got, "|");
}
static int got(const char *url, const char *want)
{
    g_got[0] = '\0';
    headers_each(url, collect, NULL);
    return strcmp(g_got, want) == 0;
}

int main(void)
{
    char path[] = "/tmp/inkshelf_headers_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { perror("mkstemp"); return 1; }
    FILE *f = fdopen(fd, "w");
    if (!f) return 1;
    fputs("\xEF\xBB\xBFhttps://books.example  P-Access-Token-Id: abc\r\n"
          "# https://books.example  X-Comment: no\n"
          "https://Books.Example:443/api/v1/opds\tP-Access-Token:  s3cret x=\r\n"
          "http://books.example  X-Plain: 1\n"
          "https://other.example  X-Other: 2\n"
          "https://books.example\n"
          "https://books.example  no colon\n"
          "https://books.example  Bad Name: x\n"
          "https://books.example  X-Empty:\n"
          "https://books.example  : x\n"
          "https://books.example  X-Long: ", f);
    for (int i = 0; i < 5000; i++) fputc('a', f);
    fputs("\nhttps://books.example  X-Last: 3", f);
    fclose(f);

    printf("custom headers:\n");
    headers_set_path("/nonexistent");
    CHECK(got("https://books.example/", ""), "no file: no headers");
    headers_set_path(path);
    CHECK(got("https://books.example/x/1?y",
              "P-Access-Token-Id: abc|P-Access-Token:  s3cret x=|X-Last: 3|"),
          "all valid headers of the server; BOM, CRLF, comments and bad lines handled");
    CHECK(got("http://books.example/", "X-Plain: 1|"), "http and https are kept apart");
    CHECK(got("https://books.example.evil.test/", ""), "no other host gets them");
    CHECK(got("https://books.example:8443/", ""), "no other port gets them");
    unlink(path);
    printf(g_fail ? "headers: FAILED (%d)\n" : "headers: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
