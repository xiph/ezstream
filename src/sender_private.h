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

#ifndef EZ_SENDER_PRIVATE_H
#define EZ_SENDER_PRIVATE_H

#include <sys/types.h>

#include <poll.h>
#include <time.h>

/* As much as the worker takes for a decoder and an encoder. */
#define SENDER_MSG_MAX	(1024 * 1024)

/*
 * An encoder stops while its output isn't read, and blocks the others that
 * share its decoder. This is enough for 8 s at 4 Mbit/s.
 */
#define SENDER_AHEAD_MAX	(4UL * 1024UL * 1024UL)

struct sender_libc {
	int	(*clock_gettime)(clockid_t, struct timespec *);
	int	(*poll)(struct pollfd *, nfds_t, int);
	ssize_t (*read)(int, void *, size_t);
};

#ifdef EZ_TEST_HOOKS
extern struct sender_libc	sender_libc;
#endif

#endif /* EZ_SENDER_PRIVATE_H */
