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

#include <stdio.h>

#include "status.h"
#include "xalloc.h"

static void	status_print_time_(long);

static void
status_print_time_(long seconds)
{
	(void)printf("%ldh%02ldm%02lds", seconds / 3600, seconds / 60 % 60,
	    seconds % 60);
}

void
status_start(struct status *st, const char *position, long length,
    const struct timespec *now)
{
	status_clear(st);
	if (NULL != position && '\0' != position[0])
		st->position = xstrdup(position);
	st->length = length;
	st->start = *now;
	st->measured = *now;
	st->bytes = 0;
	st->kbps = -1.0;
}

void
status_sent(struct status *st, size_t bytes, const struct timespec *now)
{
	const double	elapsed = (double)(now->tv_sec - st->measured.tv_sec) +
			    (double)(now->tv_nsec - st->measured.tv_nsec) / 1e9;

	st->bytes += bytes;
	if (1.0 <= elapsed) {
		st->kbps = (double)st->bytes / elapsed * 8.0 / 1000.0;
		st->measured = *now;
		st->bytes = 0;
	}

	if (NULL != st->position)
		(void)printf("  [%s]", st->position);
	(void)printf("  [ ");
	status_print_time_((long)(now->tv_sec - st->start.tv_sec));
	if (0 < st->length) {
		(void)printf("/");
		status_print_time_(st->length);
	}
	(void)printf("]");
	if (0 > st->kbps)
		(void)printf("                 ");
	else
		(void)printf("  [%8.2f kbps]", st->kbps);
	(void)printf("  \r");
	(void)fflush(stdout);
}

void
status_clear(struct status *st)
{
	xfree(st->position);
	st->position = NULL;
}
