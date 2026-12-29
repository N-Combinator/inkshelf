/*
 * test_auth.c — unit tests for the OPDS server logins (auth.c): which server a
 * login is sent to, what reaches the disk and when, and removal.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "auth.h"

static int g_fail;

#define CHECK(cond, msg) do {                                  \
    if (cond) { printf("  ok   %s\n", msg); }                  \
    else      { printf("  FAIL %s\n", msg); g_fail++; }        \
} while (0)

static int has(const char *url, const char *user, const char *pass)
{
    char u[AUTH_USER_MAX], p[AUTH_PASS_MAX];
    return auth_get(url, u, p) == 0 && strcmp(u, user) == 0 && strcmp(p, pass) == 0;
}

static int none(const char *url) { return auth_get(url, NULL, NULL) == -1; }

static int keep_long(const char *server) { return auth_same_host(server, "long"); }

int main(void)
{
    char tmpl[] = "/tmp/inkshelf_logins_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { perror("mkstemp"); return 1; }
    close(fd);
    unlink(tmpl);
    auth_set_path(tmpl);

    printf("which server gets a login:\n");
    CHECK(none("https://books.example/opds"), "no file: no login");
    CHECK(auth_set("https://books.example/api/v1/opds", "mia", "p\\ss: \"w\xC3\xB6rt\" ") == 0, "set");
    CHECK(has("https://books.example/api/v1/opds/1/download?x=1", "mia", "p\\ss: \"w\xC3\xB6rt\" "),
          "other paths on the server; the password is kept exactly");
    CHECK(has("HTTPS://Books.Example:443", "mia", "p\\ss: \"w\xC3\xB6rt\" "),
          "case and the default port do not matter");
    CHECK(none("http://books.example/opds"), "not over plain http");
    CHECK(none("https://books.example:8443/opds"), "not on another port");
    CHECK(none("https://books.example.evil.test/"), "not on a longer host name");
    CHECK(none("https://books.example@evil.test/"), "not when the name is only user info");
    CHECK(none("https://evil.test/https://books.example/"), "not when the name is only a path");
    CHECK(none("https://evil.test\\@books.example/"), "not after a backslash");
    CHECK(none("https://books.example\\@evil.test/"), "nor before one: curl connects to evil.test");
    CHECK(none("https://books.example\\:x@evil.test/"), "nor with a password after it");
    CHECK(has("https://books.example/a\\b", "mia", "p\\ss: \"w\xC3\xB6rt\" "), "a backslash in the path is harmless");
    CHECK(none("ftp://books.example/"), "not for other schemes");
    CHECK(auth_same_server("nas:80/a", "http://NAS/b"), "a missing scheme means http");
    CHECK(!auth_same_server("", ""), "no host is no server");

    printf("rejected values:\n");
    CHECK(auth_set("https://a/", "", "x") == -1, "empty user name");
    CHECK(auth_set("https://a/", "a:b", "x") == -1, "colon in the user name");
    CHECK(auth_set("https://a/", "a", "x\ty") == -1, "tab in the password");
    CHECK(auth_set("https://a/", "a\nb", "x") == -1, "newline in the user name");
    char huge[AUTH_PASS_MAX + 1];
    memset(huge, 'a', sizeof huge - 1);
    huge[sizeof huge - 1] = '\0';
    CHECK(auth_set("https://a/", "a", huge) == -1, "over-long password");
    CHECK(auth_set("https:///x", "a", "b") == -1, "no host");

    printf("persistence:\n");
    CHECK(access(tmpl, F_OK) != 0, "nothing is written before auth_save");
    CHECK(auth_set("http://nas:6060/", "tom", "eins") == 0 &&
          auth_save("https://books.example/") == 0, "save one of two");
    struct stat st;
    CHECK(stat(tmpl, &st) == 0 && (st.st_mode & 0777) == 0600, "file is private to its owner");
    auth_load();
    CHECK(has("https://books.example/", "mia", "p\\ss: \"w\xC3\xB6rt\" "), "saved login survives a reload");
    CHECK(none("http://nas:6060/"), "unsaved login does not");
    CHECK(auth_set("https://books.example/", "mia", "neu") == 0 &&
          auth_save("https://books.example/") == 0, "replace it");
    auth_load();
    CHECK(has("https://books.example/", "mia", "neu"), "the new password is on disk");

    CHECK(auth_set("https://books.example/", "mia", "vertippt") == 0 &&
          auth_set("http://other/", "o", "o") == 0 && auth_save("http://other/") == 0,
          "a login is mistyped, then another server's is saved");
    auth_load();
    CHECK(has("https://books.example/", "mia", "neu"), "the one that worked is still on disk");
    CHECK(auth_forget("http://other/") == 0, "forget the other one");

    CHECK(!auth_is_digest("https://books.example/"), "Basic unless the server asks for Digest");
    auth_asked_for("http://calibre:8080/", 1);
    CHECK(auth_set("http://calibre:8080/", "c", "d") == 0 && auth_is_digest("http://calibre:8080/x") &&
          auth_save("http://calibre:8080/") == 0, "Digest is taken over from the server");
    auth_load();
    CHECK(has("http://calibre:8080/", "c", "d") && auth_is_digest("http://calibre:8080/") &&
          !auth_is_digest("https://books.example/"), "and survives a reload");
    auth_asked_for("http://calibre:8080/", 0);
    CHECK(auth_set("http://calibre:8080/", "c", "d") == 0 && !auth_is_digest("http://calibre:8080/"),
          "a server can change back to Basic");
    CHECK(auth_forget("http://calibre:8080/") == 0, "forget it");

    huge[AUTH_PASS_MAX - 1] = '\0';
    CHECK(auth_set("http://long/", "u", huge) == 0 && auth_save("http://long/") == 0,
          "longest password accepted");
    auth_load();
    CHECK(has("http://long/", "u", huge), "and survives a reload");

    CHECK(auth_forget("https://books.example/x") == 0, "forget");
    auth_load();
    CHECK(none("https://books.example/") && has("http://long/", "u", huge),
          "only that login is gone from disk");
    CHECK(auth_forget("https://unknown/") == 0, "forgetting an unknown server is fine");

    CHECK(auth_set("https://long:8443/", "u", "x") == 0 && auth_save("https://long:8443/") == 0 &&
          auth_set("http://gone/", "u", "x") == 0 && auth_save("http://gone/") == 0 &&
          auth_prune(keep_long) == 0, "prune");
    auth_load();
    CHECK(none("http://gone/") && has("http://long/", "u", huge) && has("https://long:8443/", "u", "x"),
          "only logins for other hosts are gone from disk");

    printf("addresses:\n");
    CHECK(auth_same_host("http://NAS:80/a", "https://nas:8443") && !auth_same_host("http://nas", "http://nas2"),
          "same host, whatever the scheme and port");
    CHECK(auth_same_host("http://[::1]:8080/", "https://[::1]/") && !auth_same_host("http://[::1]/", "http://[::2]/"),
          "IPv6 hosts are not cut at a colon");
    char u1[] = "https://a:b@c@host/x@y", u2[] = "host/x@y";
    auth_strip_url(u1);
    auth_strip_url(u2);
    CHECK(!strcmp(u1, "https://host/x@y") && !strcmp(u2, "host/x@y"), "user info is removed, a path is not");

    printf("limits and hand edits:\n");
    for (int i = 0; i < AUTH_MAX + 3; i++) {
        char url[32];
        snprintf(url, sizeof url, "http://h%d/", i);
        auth_set(url, "u", "p");
    }
    CHECK(none("http://h0/") && has("http://h18/", "u", "p"), "oldest makes room when full");

    FILE *f = fopen(tmpl, "w");
    if (f) {
        fputs("# comment\r\n\nno tabs\nhttp://two\tcolumns\n"
              "http://ok:80/some/path\tu\tp\r\nhttp://ok\tlater\tdup\n", f);
        for (int i = 0; i < 3000; i++) fputc('x', f);
        fputs("\nhttp://last\tu\tp", f);
        fclose(f);
    }
    auth_load();
    CHECK(has("http://ok/", "u", "p") && has("http://last/", "u", "p") && none("http://two/"),
          "tolerates bad lines, CRLF, full addresses and a missing final newline");

    auth_set_path("/proc/nonexistent/logins.txt");
    CHECK(auth_set("http://a/", "u", "p") == 0 && auth_save("http://a/") == -1 &&
          has("http://a/", "u", "p"), "unwritable: reported, still usable this session");

    unlink(tmpl);
    printf(g_fail ? "auth: FAILED (%d)\n" : "auth: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
