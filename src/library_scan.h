#ifndef INKSHELF_LIBRARY_SCAN_H
#define INKSHELF_LIBRARY_SCAN_H

#include <time.h>

/* 1 when this binary is the hard-float build for RK3566 readers (InkPad One,
 * ...). Only GCC's hard-float ABI defines __ARM_PCS_VFP, so the soft-float
 * B288 build and the host test build both get 0. */
#if defined(__ARM_PCS_VFP)
#define LIBRARY_SCAN_RK3566 1
#else
#define LIBRARY_SCAN_RK3566 0
#endif

/* 1 if firmware `fw` (GetSoftwareVersion(), e.g. "U740.6.8.4473") needs the
 * scanner to list new books, 0 if BookReady is enough. BookReady alone is
 * confirmed only on RK3566 readers with 6.11 or a later 6.x (InkPad One). A
 * B288 reader on 6.11 (InkPad 4, PB743G, issue #99) and an RK3566 reader on
 * 7.0 (PocketBook Q, issue #103) still need the scan, so every other reader
 * and firmware gets it. */
int library_scan_needed(const char *fw, int rk3566);

/* Enable or disable scan requests for this firmware and build. Call once on
 * the UI thread at startup; until then library_scan_request() does nothing. */
void library_scan_configure(const char *fw, int rk3566);

/* Call only after a book is closed and renamed to its final path. No InkView
 * calls: safe from the HTTP worker. The scanner survives closing inkshelf.
 * Does nothing where library_scan_needed() is 0. */
int library_scan_request(void);

/* Collect scan requests instead of running them: while held (1), a request
 * only leaves a note; releasing (0) runs one scan if any request came in. For
 * a run of several downloads, so the scanner starts once. UI thread only. */
void library_scan_hold(int on);

/* Handle the private supervisor mode before starting InkView. Returns -1 for
 * normal app arguments, otherwise an exit status for main(). */
int library_scan_handle_args(int argc, char **argv);

/* Supervisor core, with explicit paths so host tests use a fake scanner. */
int library_scan_run(const char *scanner, const char *lock_path,
                     const char *log_path, const struct timespec *requested,
                     int debounce_ms, int timeout_ms);

#endif
