/*
 * client_cert.c — TLS client certificates per server (see client_cert.h).
 *
 * How curl takes a certificate depends on its TLS library, and PocketBook ships
 * two (see BUILDING.md):
 *   - OpenSSL (RK3566) reads a .p12 file directly.
 *   - NSS (every other reader) only takes the nickname of a certificate in an
 *     NSS database; the module that would let it read files is not part of the
 *     firmware. So the .p12 is imported into a private, temporary database
 *     first, with the functions of the NSS that curl has loaded anyway.
 * NSS is looked up at run time because the RK3566 firmware does not have it.
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "auth.h"
#include "client_cert.h"

#ifndef INKSHELF_CERTS_PATH
#define INKSHELF_CERTS_PATH "/mnt/ext1/system/config/inkshelf-certs.txt"
#endif

#define CERTS_LINE_MAX 1024
#define P12_MAX_SIZE   (1024 * 1024)

static char g_path[CLIENT_CERT_PATH_MAX] = INKSHELF_CERTS_PATH;

void client_cert_set_path(const char *path)
{
    snprintf(g_path, sizeof g_path, "%s",
             (path && path[0]) ? path : INKSHELF_CERTS_PATH);
}

/* ---- the text file ------------------------------------------------- */

/* End of the file name at `s`: it may contain spaces, so it runs up to the
 * first ".p12" or ".pfx" that is followed by a space or the end of the line. */
static char *file_name_end(char *s)
{
    for (; *s; s++)
        if ((strncasecmp(s, ".p12", 4) == 0 || strncasecmp(s, ".pfx", 4) == 0) &&
            (s[4] == '\0' || s[4] == ' ' || s[4] == '\t'))
            return s + 4;
    return NULL;
}

int client_cert_get(const char *url, char path[CLIENT_CERT_PATH_MAX],
                    char pass[CLIENT_CERT_PASS_MAX])
{
    FILE *f = fopen(g_path, "r");
    if (!f) return -1;

    int found = -1;
    char line[CERTS_LINE_MAX];
    while (found != 0 && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (n > 0 && line[n - 1] != '\n' && !feof(f)) {
            /* over-long line: skip the rest of it too */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';

        char *server = line;
        if (strncmp(server, "\xEF\xBB\xBF", 3) == 0) server += 3;  /* Windows editors */
        while (isspace((unsigned char)*server)) server++;
        if (!*server || *server == '#') continue;

        char *name = server + strcspn(server, " \t");
        if (!*name) continue;
        *name++ = '\0';
        while (*name == ' ' || *name == '\t') name++;
        char *end = file_name_end(name);
        if (!end || !auth_same_server(server, url)) continue;
        char *pw = end;
        while (*pw == ' ' || *pw == '\t') pw++;
        *end = '\0';

        const char *slash = strrchr(g_path, '/');
        int dir = name[0] == '/' || !slash ? 0 : (int)(slash + 1 - g_path);
        int len = snprintf(path, CLIENT_CERT_PATH_MAX, "%.*s%s", dir, g_path, name);
        if (len >= CLIENT_CERT_PATH_MAX || strlen(pw) >= CLIENT_CERT_PASS_MAX) continue;
        strcpy(pass, pw);
        found = 0;
    }
    fclose(f);
    return found;
}

/* ---- NSS ----------------------------------------------------------- */

/* The few NSS types and functions needed here, declared by hand: the build for
 * RK3566 has no NSS headers. All of this is NSS's stable public ABI. */
typedef struct { int type; unsigned char *data; unsigned int len; } nss_item;
typedef int (*nss_rename_cb)(const void *cert, const nss_item *def, nss_item **out, void *arg);
typedef nss_item *(*nss_collision_cb)(nss_item *old, int *cancel, void *arg);

static struct {
    int   (*IsInitialized)(void);
    int   (*NoDB_Init)(const char *);
    void *(*OpenUserDB)(const char *);
    int   (*NeedUserInit)(void *slot);
    int   (*InitPin)(void *slot, const char *so, const char *user);
    void *(*FindCert)(const char *nickname, void *wincx);
    void *(*FindKey)(void *cert, void *wincx);
    void  (*FreeCert)(void *cert);
    void  (*FreeKey)(void *key);
    nss_item *(*AllocItem)(void *arena, nss_item *item, unsigned int len);
    int   (*EnableCipher)(long which, int on);
    void *(*Start)(nss_item *pw, void *slot, void *wincx, void *, void *, void *, void *, void *);
    int   (*Update)(void *ctx, unsigned char *data, unsigned long len);
    int   (*Verify)(void *ctx);
    int   (*Rename)(void *ctx, nss_rename_cb cb, void *arg);
    int   (*Validate)(void *ctx, nss_collision_cb cb);
    int   (*Import)(void *ctx);
    void  (*Finish)(void *ctx);
} nss;

static int nss_load(void)
{
    static int state;                   /* 0 = not tried, 1 = ok, -1 = failed */
    if (state) return state;
    state = -1;
    void *n = dlopen("libnss3.so", RTLD_NOW | RTLD_GLOBAL);
    void *s = dlopen("libsmime3.so", RTLD_NOW | RTLD_GLOBAL);
    if (!n || !s) return state;
    /* POSIX's way around ISO C having no cast from void * to a function. */
#define SYM(lib, field, name) \
    if (!(*(void **)&nss.field = dlsym(lib, name))) return state
    SYM(n, IsInitialized, "NSS_IsInitialized");
    SYM(n, NoDB_Init,     "NSS_NoDB_Init");
    SYM(n, OpenUserDB,    "SECMOD_OpenUserDB");
    SYM(n, NeedUserInit,  "PK11_NeedUserInit");
    SYM(n, InitPin,       "PK11_InitPin");
    SYM(n, FindCert,      "PK11_FindCertFromNickname");
    SYM(n, FindKey,       "PK11_FindKeyByAnyCert");
    SYM(n, FreeCert,      "CERT_DestroyCertificate");
    SYM(n, FreeKey,       "SECKEY_DestroyPrivateKey");
    SYM(n, AllocItem,     "SECITEM_AllocItem");
    SYM(s, EnableCipher,  "SEC_PKCS12EnableCipher");
    SYM(s, Start,         "SEC_PKCS12DecoderStart");
    SYM(s, Update,        "SEC_PKCS12DecoderUpdate");
    SYM(s, Verify,        "SEC_PKCS12DecoderVerify");
    SYM(s, Rename,        "SEC_PKCS12DecoderRenameCertNicknames");
    SYM(s, Validate,      "SEC_PKCS12DecoderValidateBags");
    SYM(s, Import,        "SEC_PKCS12DecoderImportBags");
    SYM(s, Finish,        "SEC_PKCS12DecoderFinish");
#undef SYM
    return state = 1;
}

/* The temporary databases hold private keys, so they go when the app does. Every
 * import gets a database of its own, "<g_db_dir>/<n>": within one, NSS would
 * keep the old nickname of a certificate it already knows, or of one with the
 * same subject. */
#define DB_DIR_PREFIX "inkshelf-nss-"
static char g_db_dir[64];
static int g_db_count;
static pid_t g_db_owner;

static void remove_db_dir(const char *dir, int count)
{
    static const char *const files[] = { "cert9.db", "key4.db", "pkcs11.txt",
                                         "cert9.db-journal", "key4.db-journal" };
    char p[128];
    for (int n = 0; n < count; n++) {
        for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
            snprintf(p, sizeof p, "%s/%d/%s", dir, n, files[i]);
            unlink(p);
        }
        snprintf(p, sizeof p, "%s/%d", dir, n);
        if (rmdir(p) != 0 && errno == ENOENT) break;
    }
    rmdir(dir);
}

static void nss_remove_dbs(void)
{
    if (!g_db_dir[0] || getpid() != g_db_owner) return;
    remove_db_dir(g_db_dir, g_db_count);
    g_db_dir[0] = '\0';
}

/* Remove what an inkshelf that crashed or was killed left behind. The name has
 * the process id, so a running one is left alone. */
static void remove_stale_dbs(void)
{
    DIR *d = opendir("/tmp");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        int pid = 0;
        if (sscanf(e->d_name, DB_DIR_PREFIX "%d-", &pid) != 1 || pid <= 0) continue;
        if (kill(pid, 0) == 0 || errno != ESRCH) continue;
        char dir[64];
        int n = snprintf(dir, sizeof dir, "/tmp/%.50s", e->d_name);
        struct stat st;
        if (n < (int)sizeof dir && lstat(dir, &st) == 0 && S_ISDIR(st.st_mode) &&
            st.st_uid == getuid())
            remove_db_dir(dir, 1000);
    }
    closedir(d);
}

/* Open a new, empty database and return its slot. Its certificates are called
 * "inkshelf<*id>:<name>". */
static void *nss_new_db(int *id)
{
    static int ready;
    if (!nss.IsInitialized() && nss.NoDB_Init(NULL) != 0) return NULL;
    if (!ready) {
        remove_stale_dbs();
        char dir[sizeof g_db_dir];
        snprintf(dir, sizeof dir, "/tmp/" DB_DIR_PREFIX "%d-XXXXXX", (int)getpid());
        if (!mkdtemp(dir)) return NULL;             /* owner-only */
        strcpy(g_db_dir, dir);
        g_db_owner = getpid();
        atexit(nss_remove_dbs);
        /* Decryption is off by default. The CIPHER_FAMILYID_PKCS12 suites: RC2,
         * RC4, DES, 3DES, and AES with 128, 192 and 256 bits. */
        static const long suites[] = { 001, 002, 011, 012, 021, 022, 031, 032, 033 };
        for (size_t i = 0; i < sizeof suites / sizeof suites[0]; i++)
            nss.EnableCipher(0x20000L | suites[i], 1);
        ready = 1;
    }

    char dir[96], spec[192];
    snprintf(dir, sizeof dir, "%s/%d", g_db_dir, g_db_count);
    if (mkdir(dir, 0700) != 0) return NULL;
    *id = g_db_count++;
    snprintf(spec, sizeof spec,
             "configDir='sql:%s' tokenDescription='inkshelf%d'", dir, *id);
    void *s = nss.OpenUserDB(spec);
    if (!s || (nss.NeedUserInit(s) && nss.InitPin(s, "", "") != 0)) return NULL;
    return s;
}

/* PKCS#12 wants the password as big-endian UTF-16 with a terminating zero. */
static int utf16be(const char *s, unsigned char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t n = 0;
    for (;;) {
        unsigned c = *p++;
        if (c >= 0x80) {
            int more = c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
            if (more < 0) return -1;
            c &= more == 2 ? 0x0F : 0x1F;
            for (; more; more--, p++) {
                if ((*p & 0xC0) != 0x80) return -1;
                c = c << 6 | (*p & 0x3F);
            }
        }
        if (n + 2 > cap) return -1;
        out[n++] = (unsigned char)(c >> 8);
        out[n++] = (unsigned char)c;
        if (!c) return (int)n;
    }
}

/* Give every certificate in the file (its own and any CAs) a unique name. */
static int nss_rename(const void *cert, const nss_item *def, nss_item **out, void *arg)
{
    (void)cert; (void)def;
    int *count = arg;
    char name[32];
    int n = snprintf(name, sizeof name, "cert-%d", *count);
    if (!(*out = nss.AllocItem(NULL, NULL, (unsigned)n + 1))) return -1;
    memcpy((*out)->data, name, (size_t)n + 1);
    ++*count;
    return 0;
}

static nss_item *nss_collision(nss_item *old, int *cancel, void *arg)
{
    (void)old; (void)arg;
    *cancel = 1;
    return NULL;
}

static unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char *buf = malloc(P12_MAX_SIZE);
    *len = buf ? fread(buf, 1, P12_MAX_SIZE, f) : 0;
    fclose(f);
    if (*len == 0) { free(buf); return NULL; }
    return buf;
}

/* Import a .p12 and return the nickname of the certificate that has a key. */
static int nss_import(const char *path, const char *pass, char *nick, size_t nicksz,
                      char *err, size_t errsz)
{
    if (nss_load() != 1) {
        snprintf(err, errsz, "This firmware cannot use client certificates");
        return -1;
    }
    int db = 0, count = 0;
    void *slot = nss_new_db(&db);
    if (!slot) {
        snprintf(err, errsz, "Cannot create a certificate database in /tmp");
        return -1;
    }
    unsigned char pw[2 * CLIENT_CERT_PASS_MAX];
    int pwlen = utf16be(pass, pw, sizeof pw);
    size_t len = 0;
    unsigned char *data = read_file(path, &len);

    nss_item pwitem = { 0, pw, pwlen > 0 ? (unsigned)pwlen : 0 };
    void *ctx = data && pwlen > 0
        ? nss.Start(&pwitem, slot, NULL, NULL, NULL, NULL, NULL, NULL) : NULL;
    const char *problem = NULL;
    if (!ctx || nss.Update(ctx, data, (unsigned long)len) != 0 || nss.Verify(ctx) != 0)
        problem = "Client certificate: wrong password or damaged .p12 file";
    else if (nss.Rename(ctx, nss_rename, &count) != 0 ||
             nss.Validate(ctx, nss_collision) != 0 || nss.Import(ctx) != 0)
        /* The password was right. NSS 3.30 cannot import keys encrypted the way
         * OpenSSL 3 does it by default. */
        problem = "Client certificate: this reader does not support the "
                  "encryption of the .p12 file. Export it again as described "
                  "in the README.";
    if (ctx) nss.Finish(ctx);
    free(data);
    memset(pw, 0, sizeof pw);
    if (problem) {
        snprintf(err, errsz, "%s", problem);
        return -1;
    }

    for (int i = 0; i < count; i++) {
        snprintf(nick, nicksz, "inkshelf%d:cert-%d", db, i);
        void *cert = nss.FindCert(nick, NULL);
        void *key = cert ? nss.FindKey(cert, NULL) : NULL;
        if (key) nss.FreeKey(key);
        if (cert) nss.FreeCert(cert);
        if (key) return 0;
    }
    snprintf(err, errsz, "The client certificate file has no private key");
    return -1;
}

/* Import each file once per run, and again only if it was replaced. */
static int nss_nickname(const char *path, const char *pass, char *nick, size_t nicksz,
                        char *err, size_t errsz)
{
    static struct {
        char path[CLIENT_CERT_PATH_MAX], pass[CLIENT_CERT_PASS_MAX], nick[48];
        time_t mtime;
        off_t size;
    } cache[4];
    static int next;

    struct stat st;
    if (stat(path, &st) != 0) return -1;    /* checked by the caller */
    for (size_t i = 0; i < sizeof cache / sizeof cache[0]; i++)
        if (cache[i].nick[0] && strcmp(cache[i].path, path) == 0 &&
            strcmp(cache[i].pass, pass) == 0 && cache[i].mtime == st.st_mtime &&
            cache[i].size == st.st_size) {
            snprintf(nick, nicksz, "%s", cache[i].nick);
            return 0;
        }
    if (nss_import(path, pass, nick, nicksz, err, errsz) != 0) return -1;
    int at = next++ % (int)(sizeof cache / sizeof cache[0]);
    snprintf(cache[at].path, sizeof cache[at].path, "%s", path);
    snprintf(cache[at].pass, sizeof cache[at].pass, "%s", pass);
    snprintf(cache[at].nick, sizeof cache[at].nick, "%s", nick);
    cache[at].mtime = st.st_mtime;
    cache[at].size = st.st_size;
    return 0;
}

/* ---- curl ---------------------------------------------------------- */

int client_cert_apply(CURL *curl, const char *url, char *err, size_t errsz)
{
    char path[CLIENT_CERT_PATH_MAX], pass[CLIENT_CERT_PASS_MAX], nick[48];

    curl_easy_setopt(curl, CURLOPT_SSLCERT, NULL);
    curl_easy_setopt(curl, CURLOPT_SSLCERTTYPE, NULL);
    curl_easy_setopt(curl, CURLOPT_KEYPASSWD, NULL);
    curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
    int is_nss = v && v->ssl_version && strncmp(v->ssl_version, "NSS", 3) == 0;
    if (strncasecmp(url, "https://", 8) != 0) return 0;
    if (client_cert_get(url, path, pass) != 0) {
        /* Without a name, NSS offers any certificate that it has imported and
         * the server would accept. With one that does not exist it offers none. */
        if (is_nss && g_db_count > 0)
            curl_easy_setopt(curl, CURLOPT_SSLCERT, "inkshelf:none");
        return 0;
    }

    if (access(path, R_OK) != 0) {
        const char *name = strrchr(path, '/');
        snprintf(err, errsz, "Client certificate not found: %.80s", name ? name + 1 : path);
        return -1;
    }
    if (is_nss) {
        if (nss_nickname(path, pass, nick, sizeof nick, err, errsz) != 0) return -1;
        curl_easy_setopt(curl, CURLOPT_SSLCERT, nick);
    } else {
        curl_easy_setopt(curl, CURLOPT_SSLCERTTYPE, "P12");
        curl_easy_setopt(curl, CURLOPT_SSLCERT, path);
        curl_easy_setopt(curl, CURLOPT_KEYPASSWD, pass);
    }
    return 0;
}
