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

#include <limits.h>

#include "rate.h"

/*
 * MP3 encoders add up to 0.2 s to a track. So a short one tells its rate only
 * roughly, and further into another track, that adds up.
 */
#define RATE_REACH		2
#define RATE_COMPARED_MS	10000
#define RATE_TOLERANCE_PERCENT	5

static int	rate_differs_(const struct rate *, const struct rate *);

unsigned long long
rate_per_second(const struct rate *r)
{
	const unsigned long long	ms = (unsigned long long)r->ms;

	if (0 == r->ms || r->is_mixed)
		return (0);

	return ((r->bytes * 1000 + ms / 2) / ms);
}

static int
rate_differs_(const struct rate *a, const struct rate *b)
{
	const unsigned long long	x = rate_per_second(a);
	const unsigned long long	y = rate_per_second(b);

	return (RATE_COMPARED_MS <= a->ms && RATE_COMPARED_MS <= b->ms &&
	    RATE_TOLERANCE_PERCENT * x < 100 * (x < y ? y - x : x - y));
}

enum rate_news
rate_note_track(struct rate *r, unsigned long long bytes, long long ms)
{
	const struct rate		track = { bytes, ms, 0 };
	const unsigned long long	before = rate_per_second(r);

	if (r->is_mixed || 0 == bytes)
		return (RATE_SAME);
	if (rate_differs_(r, &track)) {
		r->is_mixed = 1;
		return (RATE_MIXED);
	}
	if (ms > r->ms)
		*r = track;

	return (before == rate_per_second(r) ? RATE_SAME : RATE_CHANGED);
}

/* ULLONG_MAX if it isn't known. */
unsigned long long
rate_bytes_at(const struct rate *r, long long ms)
{
	const unsigned long long	all = (unsigned long long)r->ms;
	const unsigned long long	at = 0 < ms ?
					    (unsigned long long)ms : 0;

	if (0 == r->ms || r->is_mixed || RATE_REACH * all < at)
		return (ULLONG_MAX);

	return (r->bytes / all * at + r->bytes % all * at / all);
}

/* -1 if it isn't known. */
long long
rate_ms_at(const struct rate *r, unsigned long long bytes)
{
	if (0 == r->ms || r->is_mixed)
		return (-1);

	return ((long long)((double)bytes * (double)r->ms /
	    (double)r->bytes + 0.5));
}
