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

#ifndef EZ_RELAY_H
#define EZ_RELAY_H

#include <poll.h>
#include <stddef.h>

/* About 6 s of CD audio: some encoders need seconds of it for an Ogg page. */
#define RELAY_AHEAD_MAX	(1024UL * 1024UL)

struct relay_encoder {
	int	input;
	size_t	left;	/* the end of the data it still needs */
	int	has_all;
};

/* Passes on what a decoder writes to every encoder. */
struct relay {
	int			 from;
	int			 has_ended;
	struct relay_encoder	*encoders;
	size_t			 num;
	size_t			 end;
	char			 data[RELAY_AHEAD_MAX];
};

void	relay_init(struct relay *, size_t);
void	relay_destroy(struct relay *);
void	relay_start(struct relay *, int, const int *);
void	relay_watch(const struct relay *, struct pollfd *);
int	relay_pass(struct relay *, const struct pollfd *);
void	relay_drop(struct relay *, size_t);
int	relay_has_all(const struct relay *, size_t);
void	relay_stop(struct relay *);

#endif /* EZ_RELAY_H */
