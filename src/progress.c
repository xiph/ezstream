/*
 * Copyright (C) 2026        Moritz Grimm <mgrimm@mrsserver.net>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <imsg.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "child.h"
#include "log.h"
#include "progress.h"
#include "progress_private.h"
#include "streamer.h"
#include "xalloc.h"

#define PROGRESS_PATIENCE_MS	10000
#define PROGRESS_TEXT_SIZE	(PATH_MAX + 64)

#ifndef EZ_TEST_HOOKS
static const
#endif
struct progress_libc	 progress_libc = {
	clock_gettime
};

static long long
		progress_elapsed_(const struct progress_wait *);
static void	progress_set_(struct progress_wait *, const char *,
		    const struct timespec *);
static int	progress_is_silent_(const struct progress *);
static void	progress_note_(struct progress *, size_t, const char *,
		    uint32_t);

/*
 * Tells the worker what comes next: a wait for something outside ezstream, a
 * pause of so many ms, or with an empty text, a wait for the other process.
 */
void
progress_report(struct imsgbuf *worker, int pause, const char *kind,
    const char *name)
{
	char	text[PROGRESS_TEXT_SIZE];

	(void)snprintf(text, sizeof(text), "%s%s", kind, name);
	child_compose(worker, STREAMER_WAITS, (uint32_t)pause, -1, text,
	    strlen(text) + 1);
	(void)imsgbuf_write(worker);
}

/* In ms, and below 0 during a pause. */
static long long
progress_elapsed_(const struct progress_wait *w)
{
	struct timespec now;

	(void)progress_libc.clock_gettime(CLOCK_MONOTONIC, &now);

	return ((long long)(now.tv_sec - w->since.tv_sec) * 1000 +
	    (now.tv_nsec - w->since.tv_nsec) / 1000000);
}

static void
progress_set_(struct progress_wait *w, const char *what,
    const struct timespec *since)
{
	if (w->is_late)
		log_warning("waited %ld seconds for %s",
		    (long)(progress_elapsed_(w) / 1000), w->what);
	xfree(w->what);
	w->what = NULL != what ? xstrdup(what) : NULL;
	w->since = *since;
	w->is_late = 0;
}

static int
progress_is_silent_(const struct progress *p)
{
	size_t	i;

	for (i = 0; i < p->num - 1; i++) {
		if (NULL != p->waits[i].what)
			return (0);
	}

	return (1);
}

static void
progress_note_(struct progress *p, size_t who, const char *what,
    uint32_t pause)
{
	struct timespec since, now;

	(void)progress_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	since.tv_sec = now.tv_sec + (time_t)(pause / 1000);
	since.tv_nsec = now.tv_nsec + (long)(pause % 1000) * 1000000L;
	progress_set_(&p->waits[who], what, &since);
	progress_set_(&p->waits[p->num - 1],
	    progress_is_silent_(p) ? "the next track" : NULL, &now);
}

void
progress_start(struct progress *p, size_t num)
{
	p->num = num + 1;
	p->waits = xcalloc(p->num, sizeof(*p->waits));
	progress_note_(p, 0, NULL, 0);
}

/* Returns 1, or -1 for an invalid message. */
int
progress_receive(struct progress *p, size_t who, struct imsg *msg)
{
	struct ibuf	 data;
	const char	*what;

	if (0 > imsg_get_ibuf(msg, &data))
		return (-1);
	what = ibuf_data(&data);
	if ('\0' != what[ibuf_size(&data) - 1])
		return (-1);
	progress_note_(p, who, '\0' != what[0] ? what : NULL,
	    imsg_get_id(msg));

	return (1);
}

void
progress_note_end(struct progress *p, size_t who)
{
	progress_note_(p, who, NULL, 0);
}

/* How long nothing will be late, in ms, or -1. */
int
progress_timeout(const struct progress *p)
{
	long long	left, least = -1;
	size_t		i;

	for (i = 0; i < p->num; i++) {
		if (NULL == p->waits[i].what || p->waits[i].is_late)
			continue;
		left = PROGRESS_PATIENCE_MS - progress_elapsed_(&p->waits[i]);
		if (0 > left)
			left = 0;
		if (0 > least || left < least)
			least = left;
	}

	return (INT_MAX < least ? INT_MAX : (int)least);
}

/* Warns once about everything that is late. */
void
progress_check(struct progress *p)
{
	size_t	i;

	for (i = 0; i < p->num; i++) {
		if (NULL == p->waits[i].what || p->waits[i].is_late ||
		    PROGRESS_PATIENCE_MS > progress_elapsed_(&p->waits[i]))
			continue;
		log_warning("still waiting for %s", p->waits[i].what);
		p->waits[i].is_late = 1;
	}
}

void
progress_stop(struct progress *p)
{
	size_t	i;

	for (i = 0; i < p->num; i++)
		xfree(p->waits[i].what);
	xfree(p->waits);
	memset(p, 0, sizeof(*p));
}
