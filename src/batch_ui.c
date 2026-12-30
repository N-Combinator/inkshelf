/*
 * batch_ui.c — the "download all books of this list" screen (see batch_ui.h).
 *
 * One book is transferred at a time, by the same timer-driven download job the
 * book page uses, so the reader stays responsive and Back can stop the queue
 * between two timer ticks.
 */

#define _POSIX_C_SOURCE 200809L   /* strdup */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "inkview.h"

#include "app.h"
#include "batch_ui.h"
#include "download.h"
#include "library.h"
#include "library_scan.h"
#include "opds.h"
#include "ui.h"

#define URLCAP 1024
/* A dead connection fails every book the same way, each after its own
 * timeout. Give up instead of walking through the rest of a long list. */
#define MAX_FAILS_IN_ROW 3

typedef enum { ITEM_PENDING, ITEM_SAVED, ITEM_SKIPPED, ITEM_FAILED } item_status;

typedef struct {
    char *title;
    char *url;
    char *mime;
    item_status status;
} batch_item;

typedef struct {
    char *title;                /* header: "Download 12 books" */
    batch_item *items;
    int count;
    int cur;                    /* item being transferred, -1 when idle */
    download_job *job;
    int shown_pct;
    int running;
    int ran;                    /* at least one run was started */
    int fails_in_row;
    int gave_up;                /* stopped after MAX_FAILS_IN_ROW */
    int interrupted;            /* stopped by lock / hide; say so on return */
    char last_err[DL_ERR_MAX];
} batch_state;

static screen_t *g_batch;       /* the screen whose queue the timer advances */

static void batch_tick(void);
static void batch_show(screen_t *self);

static int count_status(const batch_state *b, item_status status)
{
    int n = 0;
    for (int i = 0; i < b->count; i++)
        if (b->items[i].status == status) n++;
    return n;
}

/* Books a (further) run would try: not yet reached, or failed last time. */
static int count_left(const batch_state *b)
{
    return count_status(b, ITEM_PENDING) + count_status(b, ITEM_FAILED);
}

static int in_library(const batch_item *it)
{
    char path[DL_PATH_MAX];
    return library_target_path(it->title, it->mime, it->url, path, sizeof path) == 0 &&
           access(path, F_OK) == 0;
}

static void draw_progress(screen_t *self)
{
    batch_state *b = self->data;
    int pct = b->job ? download_percent(b->job) : 0;
    b->shown_pct = pct;
    int w = ScreenWidth();
    int cy = ui_header_height();
    int ch = ui_screen_height() - ui_header_height() - ui_footer_height();
    const ui_fonts *f = ui_get_fonts();

    ClearScreen();
    ui_draw_header(self->title);

    char msg[96];
    snprintf(msg, sizeof msg, "Book %d of %d \xC2\xB7 %d%%", b->cur + 1, b->count, pct);
    SetFont(f->item, BLACK);
    DrawTextRect(24, cy, w - 48, ch / 2 - 60, msg, ALIGN_CENTER | VALIGN_BOTTOM);
    SetFont(f->sub, DGRAY);
    DrawTextRect(24, cy + ch / 2 - 50, w - 48, 40, b->items[b->cur].title,
                 ALIGN_CENTER | VALIGN_MIDDLE);

    int bw = w - 96;
    int bx = 48;
    int by = cy + ch / 2 + 20;
    int bh = 24;
    DrawRect(bx, by, bw, bh, DGRAY);
    int fill = bw * pct / 100;
    if (fill > 0) FillArea(bx, by, fill, bh, BLACK);

    int failed = count_status(b, ITEM_FAILED);
    if (failed) {
        snprintf(msg, sizeof msg, "%d failed so far", failed);
        DrawTextRect(24, by + bh + 20, w - 48, 40, msg, ALIGN_CENTER | VALIGN_MIDDLE);
    }

    ui_draw_footer("Back to stop");
    PartialUpdate(0, 0, w, ui_screen_height());
}

/* Before the first run: what is about to happen. Afterwards: what happened. */
static void draw_summary(screen_t *self)
{
    batch_state *b = self->data;
    int w = ScreenWidth();
    int x = 24;
    int cw = w - 48;
    int yy = ui_header_height() + 12;
    const ui_fonts *f = ui_get_fonts();
    int left = count_left(b);

    ClearScreen();
    ui_draw_header(self->title);

    char text[2048];
    size_t n = 0;
#define ADD(...) do { \
    int add_ = snprintf(text + n, sizeof text - n, __VA_ARGS__); \
    if (add_ > 0) n = (n + (size_t)add_ < sizeof text) ? n + (size_t)add_ : sizeof text - 1; \
    } while (0)
    text[0] = '\0';
    if (!b->ran) {
        ADD("The %d books of this list are downloaded one after another into "
            "your library. Books that are already there are skipped.\n\n", b->count);
        for (int i = 0; i < b->count; i++) ADD("%s\n", b->items[i].title);
    } else {
        int failed = count_status(b, ITEM_FAILED);
        int pending = count_status(b, ITEM_PENDING);
        int skipped = count_status(b, ITEM_SKIPPED);
        ADD("Saved to your library: %d\n", count_status(b, ITEM_SAVED));
        if (skipped) ADD("Already in your library: %d\n", skipped);
        if (failed) ADD("Failed: %d\n", failed);
        if (pending) ADD("Not downloaded: %d\n", pending);
        if (b->gave_up)
            ADD("\nStopped after %d downloads in a row failed.\n", MAX_FAILS_IN_ROW);
        if (failed) {
            if (b->last_err[0]) ADD("\nLast error: %s\n", b->last_err);
            ADD("\nFailed:\n");
            for (int i = 0; i < b->count; i++)
                if (b->items[i].status == ITEM_FAILED) ADD("%s\n", b->items[i].title);
        }
    }
#undef ADD

    SetFont(f->sub, BLACK);
    int bottom = left ? ui_action_button_top() : ui_screen_height() - ui_footer_height();
    if (bottom - yy - 12 > 0)
        DrawTextRect(x, yy, cw, bottom - yy - 12, text, ALIGN_LEFT | VALIGN_TOP);

    if (left && !b->ran) {
        ui_draw_download_button();
    } else if (left) {
        char label[64];
        snprintf(label, sizeof label, "Download the remaining %d", left);
        ui_draw_action_button(label);
    }
    ui_draw_footer(left ? "Tap the button or press OK  \xE2\x80\xB9 Back"
                        : "All done  \xE2\x80\xB9 Back");
    ui_flush_full();

    if (b->interrupted) {
        b->interrupted = 0;
        Message(ICON_WARNING, "inkshelf",
                "Downloads stopped because the device was locked or the app "
                "was hidden. Start again to download the remaining books.", 6000);
    }
}

/* Stop the queue: the book in transfer is dropped and stays "not downloaded".
 * Releasing the scan hold lists whatever was saved so far. Draws nothing. */
static void batch_stop(screen_t *self)
{
    batch_state *b = self->data;
    ClearTimer(batch_tick);
    if (g_batch == self) g_batch = NULL;
    download_destroy(b->job);
    b->job = NULL;
    b->cur = -1;
    if (b->running) {
        b->running = 0;
        library_scan_hold(0);
    }
}

/* Start the next book that still needs a download, or end the run. */
static void batch_next(screen_t *self)
{
    batch_state *b = self->data;
    for (int i = b->cur + 1; i < b->count; i++) {
        batch_item *it = &b->items[i];
        if (it->status != ITEM_PENDING) continue;
        if (b->fails_in_row >= MAX_FAILS_IN_ROW) { b->gave_up = 1; break; }
        if (in_library(it)) { it->status = ITEM_SKIPPED; continue; }

        char errbuf[DL_ERR_MAX];
        b->job = download_start(it->url, it->title, it->mime, errbuf);
        if (!b->job) {
            it->status = ITEM_FAILED;
            b->fails_in_row++;
            snprintf(b->last_err, sizeof b->last_err, "%s", errbuf);
            continue;
        }
        b->cur = i;
        draw_progress(self);
        SetHardTimer("batch download", batch_tick, 100);
        return;
    }
    batch_stop(self);
    draw_summary(self);
}

static void batch_tick(void)
{
    screen_t *self = g_batch;
    if (!self) return;
    batch_state *b = self->data;
    if (!b->job) return;
    char out_path[DL_PATH_MAX], errbuf[DL_ERR_MAX];
    int rc = download_step(b->job, out_path, errbuf);
    if (rc == 1) {
        if (download_percent(b->job) != b->shown_pct) draw_progress(self);
        SetHardTimer("batch download", batch_tick, 100);
        return;
    }
    download_destroy(b->job);
    b->job = NULL;
    if (rc == 0) {
        b->items[b->cur].status = ITEM_SAVED;
        b->fails_in_row = 0;
    } else {
        b->items[b->cur].status = ITEM_FAILED;
        b->fails_in_row++;
        snprintf(b->last_err, sizeof b->last_err, "%s", errbuf);
    }
    batch_next(self);
}

static void batch_start(screen_t *self)
{
    batch_state *b = self->data;
    if (b->running || !count_left(b)) return;
    for (int i = 0; i < b->count; i++)
        if (b->items[i].status == ITEM_FAILED) b->items[i].status = ITEM_PENDING;
    b->running = 1;
    b->ran = 1;
    b->fails_in_row = 0;
    b->gave_up = 0;
    b->last_err[0] = '\0';
    b->cur = -1;
    g_batch = self;
    /* One library scan for the whole run, not one per book: the firmware
     * scanner shows its own progress screen every time it starts. */
    library_scan_hold(1);
    batch_next(self);
}

static void batch_show(screen_t *self)
{
    batch_state *b = self->data;
    if (b->running && b->job) draw_progress(self);
    else draw_summary(self);
}

static void batch_suspend(screen_t *self)
{
    batch_state *b = self->data;
    if (!b->running) return;
    batch_stop(self);
    b->interrupted = 1;
}

/* Back stops a running queue and shows what was saved; Back again leaves. */
static void batch_back(screen_t *self)
{
    batch_state *b = self->data;
    if (b->running) {
        batch_stop(self);
        draw_summary(self);
    } else {
        nav_pop();
    }
}

static int batch_key(screen_t *self, int key)
{
    switch (ui_nav_classify(key)) {
    case UI_NAV_SELECT:
        batch_start(self);
        return 1;
    case UI_NAV_BACK:
        batch_back(self);
        return 1;
    default:
        return 0;
    }
}

static int batch_pointer(screen_t *self, int x, int y)
{
    if (ui_back_button_hit(x, y)) {
        batch_back(self);
        return 1;
    }
    batch_state *b = self->data;
    if (!b->running && count_left(b) && ui_action_button_hit(x, y)) {
        batch_start(self);
        return 1;
    }
    return 0;
}

static void batch_destroy(screen_t *self)
{
    batch_state *b = self->data;
    if (b) {
        batch_stop(self);
        for (int i = 0; i < b->count; i++) {
            free(b->items[i].title);
            free(b->items[i].url);
            free(b->items[i].mime);
        }
        free(b->items);
        free(b->title);
        free(b);
    }
    free(self);
}

screen_t *make_batch_download(const opds_feed *feed, const int *entries, int count,
                              const char *base_url)
{
    if (!feed || !entries || count <= 0 || !base_url) return NULL;
    screen_t *s = calloc(1, sizeof(*s));
    batch_state *b = calloc(1, sizeof(*b));
    if (s) s->data = b;
    if (b) b->items = calloc((size_t)count, sizeof(*b->items));
    if (!s || !b || !b->items) goto fail;

    for (int i = 0; i < count; i++) {
        int idx = entries[i];
        if (idx < 0 || idx >= feed->entry_count) continue;
        const opds_entry *e = &feed->entries[idx];
        const opds_link *a = opds_entry_best_acquisition(e);
        char abs[URLCAP];
        if (!a || !a->href || opds_resolve_url(base_url, a->href, abs, sizeof abs) != 0)
            continue;
        batch_item *it = &b->items[b->count];
        it->title = strdup(e->title ? e->title : "(untitled)");
        it->url = strdup(abs);
        it->mime = a->type ? strdup(a->type) : NULL;
        if (!it->title || !it->url || (a->type && !it->mime)) {
            free(it->title); free(it->url); free(it->mime);
            memset(it, 0, sizeof *it);
            goto fail;
        }
        b->count++;
    }
    if (b->count == 0) goto fail;

    char title[64];
    snprintf(title, sizeof title, "Download %d books", b->count);
    b->title = strdup(title);
    if (!b->title) goto fail;
    b->cur = -1;

    s->title = b->title;
    s->on_show = batch_show;
    s->on_suspend = batch_suspend;
    s->on_key = batch_key;
    s->on_pointer = batch_pointer;
    s->on_destroy = batch_destroy;
    return s;

fail:
    if (s && b) { batch_destroy(s); return NULL; }
    if (b) free(b->items);
    free(b);
    free(s);
    return NULL;
}
