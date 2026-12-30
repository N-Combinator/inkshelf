/*
 * client_cert.h — TLS client certificates (mTLS) for OPDS servers.
 *
 * A certificate and its key are copied to the reader as a .p12 / .pfx file and
 * assigned to a server in a text file, by default
 *   /mnt/ext1/system/config/inkshelf-certs.txt
 * with one certificate per line, the password last (it may be left out):
 *   https://books.example.com  my-reader.p12  password
 * A relative file name is looked up next to that text file. The certificate is
 * offered to exactly that server (see auth.h). The app never writes the file.
 */

#ifndef INKSHELF_CLIENT_CERT_H
#define INKSHELF_CLIENT_CERT_H

#include <stddef.h>

#include <curl/curl.h>

#define CLIENT_CERT_PATH_MAX 512
#define CLIENT_CERT_PASS_MAX 256

/* Look up the certificate for the server of `url`. Returns 0 and fills in both
 * values, or -1 if none is configured. */
int client_cert_get(const char *url, char path[CLIENT_CERT_PATH_MAX],
                    char pass[CLIENT_CERT_PASS_MAX]);

/* Make the handle offer the certificate for the server of `url`, or none.
 * Returns 0, or -1 with a message in `err` if it cannot be used. */
int client_cert_apply(CURL *curl, const char *url, char *err, size_t errsz);

/* Override the text file's path (used by host tests); NULL resets it. */
void client_cert_set_path(const char *path);

#endif /* INKSHELF_CLIENT_CERT_H */
