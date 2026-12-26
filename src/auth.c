/*
 * auth.c — logins for OPDS servers (see auth.h).
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "auth.h"

#ifndef INKSHELF_LOGINS_PATH
#define INKSHELF_LOGINS_PATH "/mnt/ext1/system/config/inkshelf-logins.txt"
#endif

#define AUTH_PATH_LEN   512
#define AUTH_SERVER_MAX 300     /* scheme + host name (253) + port */
#define AUTH_LINE_MAX   (AUTH_SERVER_MAX + AUTH_USER_MAX + AUTH_PASS_MAX + 8)

typedef struct {
    char server[AUTH_SERVER_MAX];   /* canonical "scheme://host[:port]" */
    char user[AUTH_USER_MAX];
    char pass[AUTH_PASS_MAX];
    int saved;                      /* belongs in the file */
} login;

static char g_path[AUTH_PATH_LEN] = INKSHELF_LOGINS_PATH;
static login g_logins[AUTH_MAX];    /* most recently set first */
static int g_count;
static int g_loaded;

void auth_set_path(const char *path)
{
    snprintf(g_path, sizeof g_path, "%s",
             (path && path[0]) ? path : INKSHELF_LOGINS_PATH);
    memset(g_logins, 0, sizeof g_logins);
    g_count = 0;
    g_loaded = 0;
}

/* Reduce `url` to "scheme://host[:port]": lower case, without user info and
 * without the scheme's default port, so equal servers compare equal. A missing
 * scheme means http, as in opds_normalize_catalog_url(). */
static int server_of(const char *url, char out[AUTH_SERVER_MAX])
{
    if (!url) return -1;
    while (isspace((unsigned char)*url)) url++;

    const char *scheme = "http";
    const char *p = url;
    if (strncasecmp(url, "https://", 8) == 0) { scheme = "https"; p = url + 8; }
    else if (strncasecmp(url, "http://", 7) == 0) p = url + 7;
    else if (strstr(url, "://")) return -1;

    size_t n = strcspn(p, "/?#");
    /* Parsers disagree on whether a backslash ends the host: in
     * "http://a\\@b/" some see a, while curl connects to b. Such an address
     * belongs to no server, so that a wrong guess cannot send a login away. */
    if (memchr(p, '\\', n)) return -1;
    for (size_t i = n; i > 0; i--)
        if (p[i - 1] == '@') { p += i; n -= i; break; }
    while (n > 0 && isspace((unsigned char)p[n - 1])) n--;

    const char *def = strcmp(scheme, "https") == 0 ? ":443" : ":80";
    size_t dl = strlen(def);
    if (n > dl && memcmp(p + n - dl, def, dl) == 0) n -= dl;
    else if (n > 0 && p[n - 1] == ':') n--;         /* "host:" */
    if (n == 0) return -1;

    int len = snprintf(out, AUTH_SERVER_MAX, "%s://%.*s", scheme, (int)n, p);
    if (len < 0 || len >= AUTH_SERVER_MAX) return -1;
    for (char *c = out; *c; c++) {
        if ((unsigned char)*c <= 0x20 || *c == 0x7f) return -1;
        *c = (char)tolower((unsigned char)*c);
    }
    return 0;
}

static int valid_value(const char *s, size_t cap)
{
    if (!s || strlen(s) >= cap) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f) return 0;
    return 1;
}

static int valid_login(const char *user, const char *pass)
{
    return valid_value(user, AUTH_USER_MAX) && user[0] && !strchr(user, ':') &&
           valid_value(pass, AUTH_PASS_MAX);
}

static int find_server(const char *server)
{
    for (int i = 0; i < g_count; i++)
        if (strcmp(g_logins[i].server, server) == 0) return i;
    return -1;
}

void auth_load(void)
{
    memset(g_logins, 0, sizeof g_logins);
    g_count = 0;
    g_loaded = 1;

    FILE *f = fopen(g_path, "r");
    if (!f) return;

    char line[AUTH_LINE_MAX];
    while (g_count < AUTH_MAX && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (n > 0 && line[n - 1] != '\n' && !feof(f)) {
            /* over-long line: skip the rest of it too */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = '\0';
        if (line[0] == '#') continue;

        char *user = strchr(line, '\t');
        if (!user) continue;
        *user++ = '\0';
        char *pass = strchr(user, '\t');
        if (!pass) continue;
        *pass++ = '\0';

        login *l = &g_logins[g_count];
        char server[AUTH_SERVER_MAX];
        if (server_of(line, server) != 0 || !valid_login(user, pass)) continue;
        if (find_server(server) >= 0) continue;
        strcpy(l->server, server);
        strcpy(l->user, user);
        strcpy(l->pass, pass);
        l->saved = 1;
        g_count++;
    }
    fclose(f);
}

static void ensure_loaded(void)
{
    if (!g_loaded) auth_load();
}

/* mkdir -p of the directory holding g_path (best-effort). */
static void ensure_parent_dir(void)
{
    char dir[AUTH_PATH_LEN];
    snprintf(dir, sizeof dir, "%s", g_path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';
    for (char *p = dir + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(dir, 0755); *p = '/'; }
    }
    mkdir(dir, 0755);
}

static int write_file(void)
{
    char tmp[AUTH_PATH_LEN + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_path);

    ensure_parent_dir();
    /* Owner-only where the file system supports it (the SD card's does not). */
    remove(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); remove(tmp); return -1; }

    fputs("# inkshelf logins (plain text!): SERVER<TAB>user<TAB>password\n", out);
    for (int i = 0; i < g_count; i++)
        if (g_logins[i].saved)
            fprintf(out, "%s\t%s\t%s\n", g_logins[i].server, g_logins[i].user,
                    g_logins[i].pass);

    int bad = ferror(out);
    if (fclose(out) != 0 || bad) { remove(tmp); return -1; }
    if (rename(tmp, g_path) != 0) { remove(tmp); return -1; }
    return 0;
}

int auth_get(const char *url, char user[AUTH_USER_MAX], char pass[AUTH_PASS_MAX])
{
    ensure_loaded();
    char server[AUTH_SERVER_MAX];
    if (server_of(url, server) != 0) return -1;
    int i = find_server(server);
    if (i < 0) return -1;
    if (user) strcpy(user, g_logins[i].user);
    if (pass) strcpy(pass, g_logins[i].pass);
    return 0;
}

int auth_set(const char *url, const char *user, const char *pass)
{
    ensure_loaded();
    login l = {0};
    if (server_of(url, l.server) != 0 || !valid_login(user, pass)) return -1;
    strcpy(l.user, user);
    strcpy(l.pass, pass);

    int at = find_server(l.server);
    if (at < 0) at = g_count < AUTH_MAX ? g_count++ : AUTH_MAX - 1;
    memmove(&g_logins[1], &g_logins[0], (size_t)at * sizeof g_logins[0]);
    g_logins[0] = l;
    return 0;
}

int auth_save(const char *url)
{
    ensure_loaded();
    char server[AUTH_SERVER_MAX];
    if (server_of(url, server) != 0) return 0;
    int i = find_server(server);
    if (i < 0 || g_logins[i].saved) return 0;
    g_logins[i].saved = 1;
    if (write_file() == 0) return 0;
    g_logins[i].saved = 0;
    return -1;
}

int auth_forget(const char *url)
{
    ensure_loaded();
    char server[AUTH_SERVER_MAX];
    if (server_of(url, server) != 0) return 0;
    int i = find_server(server);
    if (i < 0) return 0;
    memmove(&g_logins[i], &g_logins[i + 1],
            (size_t)(g_count - i - 1) * sizeof g_logins[0]);
    g_count--;
    memset(&g_logins[g_count], 0, sizeof g_logins[0]);
    /* Written even if this login was never saved: an older one for the same
     * server may still be in the file. */
    return write_file();
}

int auth_same_server(const char *a, const char *b)
{
    char sa[AUTH_SERVER_MAX], sb[AUTH_SERVER_MAX];
    return server_of(a, sa) == 0 && server_of(b, sb) == 0 && strcmp(sa, sb) == 0;
}
