/*
 * headers.c — extra HTTP headers per server (see headers.h).
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "auth.h"
#include "headers.h"

#ifndef INKSHELF_HEADERS_PATH
#define INKSHELF_HEADERS_PATH "/mnt/ext1/system/config/inkshelf-headers.txt"
#endif

#define HEADERS_LINE_MAX 4096       /* some proxies use whole JWTs */

static char g_path[512] = INKSHELF_HEADERS_PATH;

void headers_set_path(const char *path)
{
    snprintf(g_path, sizeof g_path, "%s",
             (path && path[0]) ? path : INKSHELF_HEADERS_PATH);
}

/* "Name: value", where the name is an HTTP token and the value is not empty
 * (curl would take an empty one as "remove this header"). */
static int valid_header(const char *h)
{
    size_t n = 0;
    while (isalnum((unsigned char)h[n]) || (h[n] && strchr("!#$%&'*+-.^_`|~", h[n]))) n++;
    if (n == 0 || h[n] != ':') return 0;
    const char *value = h + n + 1;
    while (*value == ' ' || *value == '\t') value++;
    if (!*value) return 0;
    for (; *value; value++)
        if (((unsigned char)*value < 0x20 && *value != '\t') || *value == 0x7f) return 0;
    return 1;
}

int headers_each(const char *url, void (*cb)(const char *header, void *ud), void *ud)
{
    FILE *f = fopen(g_path, "r");
    if (!f) return 0;

    int count = 0;
    char line[HEADERS_LINE_MAX];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (n > 0 && line[n - 1] != '\n' && !feof(f)) {
            /* over-long line: skip the rest of it too */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        while (n > 0 && isspace((unsigned char)line[n - 1])) line[--n] = '\0';

        char *server = line;
        if (strncmp(server, "\xEF\xBB\xBF", 3) == 0) server += 3;  /* Windows editors */
        while (isspace((unsigned char)*server)) server++;
        if (!*server || *server == '#') continue;

        char *header = server + strcspn(server, " \t");
        if (!*header) continue;
        *header++ = '\0';
        while (isspace((unsigned char)*header)) header++;

        if (!auth_same_server(server, url) || !valid_header(header)) continue;
        cb(header, ud);
        count++;
    }
    fclose(f);
    return count;
}
