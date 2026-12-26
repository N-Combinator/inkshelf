/*
 * auth.h — logins for OPDS servers that ask for a user name and password.
 *
 * A login belongs to a server, not to a single address: it is looked up by the
 * scheme, host and port of the URL being fetched. Subfeeds, searches and book
 * downloads on the catalog's server therefore use it automatically, and a link
 * that leads to any other server never receives it.
 *
 * Saved logins live in their own file, by default
 *   /mnt/ext1/system/config/inkshelf-logins.txt
 * one per line as "SERVER<TAB>user<TAB>password", followed by "<TAB>digest" if
 * the server uses HTTP Digest instead of Basic authentication. The password is stored as
 * plain text: the reader offers no key store, and anything the app could
 * decrypt by itself, so could whoever holds the reader. It is kept out of
 * inkshelf-catalogs.txt so that file can still be shared, and so an older
 * inkshelf does not show the password as part of a catalog title.
 *
 * Writes are atomic (temp + rename).
 */

#ifndef INKSHELF_AUTH_H
#define INKSHELF_AUTH_H

#define AUTH_MAX       16
#define AUTH_USER_MAX  128
#define AUTH_PASS_MAX  256

/* (Re)read the saved logins from disk, dropping any that were not saved. */
void auth_load(void);

/*
 * Look up the login for the server `url` points at. Returns 0 and copies it to
 * `user` / `pass` (either may be NULL), or returns -1 if there is none.
 */
int auth_get(const char *url, char user[AUTH_USER_MAX], char pass[AUTH_PASS_MAX]);

/*
 * Use this login for the server of `url` from now on, for this session only
 * until auth_save() is called. Replaces an earlier one, which stays on disk
 * until then. Returns -1 if the user
 * name is empty or contains ':' (HTTP Basic cannot express that), if a value is
 * too long or has control characters, or if `url` has no host.
 */
int auth_set(const char *url, const char *user, const char *pass);

/* Record which kind of login the server of `url` just asked for: HTTP Digest or
 * Basic. The next auth_set() for it takes that over. */
void auth_asked_for(const char *url, int digest);

/* Does the login for the server of `url` use HTTP Digest? */
int auth_is_digest(const char *url);

/* Keep the login for the server of `url` across restarts. Call it once the
 * server has accepted the login. Returns 0 on success or if there is nothing to
 * write, -1 on I/O failure. */
int auth_save(const char *url);

/* Forget the login for the server of `url`, on disk as well. Returns 0 on
 * success or if there was none, -1 on I/O failure. */
int auth_forget(const char *url);

/* Forget every login whose server ("scheme://host[:port]") `keep` returns 0
 * for. Returns 0 on success, -1 on I/O failure. */
int auth_prune(int (*keep)(const char *server));

/* Do both addresses point at the same server (scheme, host and port)? */
int auth_same_server(const char *a, const char *b);

/* The same, whatever the scheme and port. */
int auth_same_host(const char *a, const char *b);

/* Remove "user:password@" from `url`. */
void auth_strip_url(char *url);

/*
 * Override the file path (used by host tests) and forget the loaded logins.
 * Pass NULL to reset to the built-in device default. The string is copied.
 */
void auth_set_path(const char *path);

#endif /* INKSHELF_AUTH_H */
