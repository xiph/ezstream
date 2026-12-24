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

/* Passes on what a decoder writes, as fast as its encoder reads. */
struct relay {
	int	from;
	int	to;
	size_t	pos;
	size_t	len;
	char	data[65536];
};

void	relay_init(struct relay *);
void	relay_start(struct relay *, int, int);
void	relay_watch(const struct relay *, struct pollfd *);
int	relay_pass(struct relay *);
void	relay_stop(struct relay *);

#endif /* EZ_RELAY_H */
