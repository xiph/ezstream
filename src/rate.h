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

#ifndef EZ_RATE_H
#define EZ_RATE_H

/*
 * How many bytes a decoder writes for a second of its output, as the longest
 * track so far has told. All tracks have to have the same rate.
 */
struct rate {
	unsigned long long	bytes;
	long long		ms;
	int			is_mixed;
};

enum rate_news {
	RATE_SAME,
	RATE_CHANGED,
	RATE_MIXED
};

enum rate_news
	rate_note_track(struct rate *, unsigned long long, long long);
unsigned long long
	rate_per_second(const struct rate *);
unsigned long long
	rate_bytes_at(const struct rate *, long long);
long long
	rate_ms_at(const struct rate *, unsigned long long);

#endif /* EZ_RATE_H */
