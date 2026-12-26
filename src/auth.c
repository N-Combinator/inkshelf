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
#define AUTH_LINE_MAX   (AUTH_SERVER_MAX + AUTH_USER_MAX + AUTH_PASS_MAX + 16)

typedef struct {
    char user[AUTH_USER_MAX];       /* "" = none */
    char pass[AUTH_PASS_MAX];
    int digest;                     /* the server wants HTTP Digest */
} credentials;

typedef struct {
    char server[AUTH_SERVER_MAX];   /* canonical "scheme://host[:port]" */
    credentials now;                /* in use */
    credentials saved;              /* last ones that worked: on disk */
} login;

static char g_path[AUTH_PATH_LEN] = INKSHELF_LOGINS_PATH;
static login g_logins[AUTH_MAX];    /* most recently set first */
static int g_count;
static int g_loaded;
static char g_digest_server[AUTH_SERVER_MAX];   /* last one to ask for Digest */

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
        char *kind = strchr(pass, '\t');
        if (kind) *kind++ = '\0';

        login *l = &g_logins[g_count];
        char server[AUTH_SERVER_MAX];
        if (server_of(line, server) != 0 || !valid_login(user, pass)) continue;
        if (find_server(server) >= 0) continue;
        strcpy(l->server, server);
        strcpy(l->saved.user, user);
        strcpy(l->saved.pass, pass);
        l->saved.digest = kind && strcmp(kind, "digest") == 0;
        l->now = l->saved;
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
    for (int i = 0; i < g_count; i++) {
        const credentials *c = &g_logins[i].saved;
        if (c->user[0])
            fprintf(out, "%s\t%s\t%s%s\n", g_logins[i].server, c->user, c->pass,
                    c->digest ? "\tdigest" : "");
    }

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
    if (user) strcpy(user, g_logins[i].now.user);
    if (pass) strcpy(pass, g_logins[i].now.pass);
    return 0;
}

int auth_is_digest(const char *url)
{
    ensure_loaded();
    char server[AUTH_SERVER_MAX];
    int i = server_of(url, server) == 0 ? find_server(server) : -1;
    return i >= 0 && g_logins[i].now.digest;
}

void auth_asked_for(const char *url, int digest)
{
    char server[AUTH_SERVER_MAX];
    if (server_of(url, server) != 0) return;
    if (digest) strcpy(g_digest_server, server);
    else if (strcmp(g_digest_server, server) == 0) g_digest_server[0] = '\0';
}

int auth_set(const char *url, const char *user, const char *pass)
{
    ensure_loaded();
    login l = {0};
    if (server_of(url, l.server) != 0 || !valid_login(user, pass)) return -1;
    strcpy(l.now.user, user);
    strcpy(l.now.pass, pass);
    l.now.digest = strcmp(l.server, g_digest_server) == 0;

    int at = find_server(l.server);
    if (at >= 0) l.saved = g_logins[at].saved;      /* stays until auth_save() */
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
    if (i < 0) return 0;
    login *l = &g_logins[i];
    if (strcmp(l->now.user, l->saved.user) == 0 &&
        strcmp(l->now.pass, l->saved.pass) == 0 && l->now.digest == l->saved.digest)
        return 0;
    credentials before = l->saved;
    l->saved = l->now;
    if (write_file() == 0) return 0;
    l->saved = before;
    return -1;
}

static void drop(int i)
{
    memmove(&g_logins[i], &g_logins[i + 1],
            (size_t)(g_count - i - 1) * sizeof g_logins[0]);
    g_count--;
    memset(&g_logins[g_count], 0, sizeof g_logins[0]);
}

int auth_forget(const char *url)
{
    ensure_loaded();
    char server[AUTH_SERVER_MAX];
    if (server_of(url, server) != 0) return 0;
    int i = find_server(server);
    if (i < 0) return 0;
    drop(i);
    return write_file();
}

int auth_prune(int (*keep)(const char *server))
{
    ensure_loaded();
    int before = g_count;
    for (int i = g_count - 1; i >= 0; i--)
        if (!keep(g_logins[i].server)) drop(i);
    return g_count == before ? 0 : write_file();
}

int auth_same_server(const char *a, const char *b)
{
    char sa[AUTH_SERVER_MAX], sb[AUTH_SERVER_MAX];
    return server_of(a, sa) == 0 && server_of(b, sb) == 0 && strcmp(sa, sb) == 0;
}

/* Cut a canonical server down to its host: "https://nas:80" -> "nas". */
static const char *host_of(char *server)
{
    char *host = strstr(server, "://") + 3;
    char *port = strrchr(host, ':');
    if (port && !strchr(port, ']')) *port = '\0';   /* not inside "[::1]" */
    return host;
}

int auth_same_host(const char *a, const char *b)
{
    char sa[AUTH_SERVER_MAX], sb[AUTH_SERVER_MAX];
    return server_of(a, sa) == 0 && server_of(b, sb) == 0 &&
           strcmp(host_of(sa), host_of(sb)) == 0;
}

void auth_strip_url(char *url)
{
    char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = strcspn(p, "/?#");
    for (size_t i = n; i > 0; i--)
        if (p[i - 1] == '@') { memmove(p, p + i, strlen(p + i) + 1); return; }
}
