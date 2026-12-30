/*
 * headers.h — extra HTTP headers for OPDS servers behind an access proxy.
 *
 * Proxies such as Pangolin or Cloudflare Access let an app in by a secret
 * header. Those tokens are too long for the on-screen keyboard, so they are
 * read from a text file that is edited over USB, by default
 *   /mnt/ext1/system/config/inkshelf-headers.txt
 * with one header per line:
 *   https://books.example.com  P-Access-Token-Id: abc123
 *
 * Like a login (see auth.h), a header belongs to a server: only requests to
 * that scheme, host and port carry it. The app never writes the file.
 */

#ifndef INKSHELF_HEADERS_H
#define INKSHELF_HEADERS_H

/* Call `cb` with every header ("Name: value") meant for the server of `url`.
 * The file is read each time, so an edit applies to the next request. Lines
 * that are not valid are skipped. Returns the number of headers. */
int headers_each(const char *url, void (*cb)(const char *header, void *ud), void *ud);

/* Override the file path (used by host tests); NULL resets it. */
void headers_set_path(const char *path);

#endif /* INKSHELF_HEADERS_H */
