/*
 * batch_ui.h — download every book of an OPDS list in one go.
 *
 * The browse screen offers "Download all N books" when its list shows more
 * than one book. That opens this screen, which first says what will happen,
 * then downloads the books one after another and ends with a summary.
 */

#ifndef INKSHELF_BATCH_UI_H
#define INKSHELF_BATCH_UI_H

#include "app.h"
#include "opds.h"

/* A screen that downloads the `count` entries of `feed` listed in `entries`
 * (indices into feed->entries). Entries without a download link are left out.
 * Links are resolved against `base_url`. Everything needed is copied, so the
 * feed may be freed afterwards. Returns NULL when out of memory or when no
 * entry can be downloaded. */
screen_t *make_batch_download(const opds_feed *feed, const int *entries, int count,
                              const char *base_url);

#endif /* INKSHELF_BATCH_UI_H */
