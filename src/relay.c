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

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#include "relay.h"
#include "relay_private.h"

#ifndef EZ_TEST_HOOKS
static const
#endif
struct relay_libc	 relay_libc = {
	read,
	write,
	close
};

static int	relay_read_(struct relay *);
static int	relay_write_(struct relay *);

void
relay_init(struct relay *r)
{
	memset(r, 0, sizeof(*r));
	r->from = -1;
}

/* Takes over both descriptors. */
void
relay_start(struct relay *r, int from, int to)
{
	r->from = from;
	r->to = to;
	(void)fcntl(to, F_SETFL, O_NONBLOCK);
}

void
relay_watch(const struct relay *r, struct pollfd *fds)
{
	fds->fd = 0 < r->len ? r->to : r->from;
	fds->events = 0 < r->len ? POLLOUT : POLLIN;
}

static int
relay_read_(struct relay *r)
{
	ssize_t n;

	n = relay_libc.read(r->from, r->data, sizeof(r->data));
	if (0 >= n)
		return ((int)n);
	r->pos = 0;
	r->len = (size_t)n;

	return (1);
}

static int
relay_write_(struct relay *r)
{
	ssize_t n;

	n = relay_libc.write(r->to, &r->data[r->pos], r->len);
	if (0 > n)
		return (-1);
	r->pos += (size_t)n;
	r->len -= (size_t)n;

	return (1);
}

/*
 * To be called when poll() reports what relay_watch() asked for. Returns 1, 0
 * when the decoder has ended and nothing is left to pass on, or -1 with errno
 * set, which is EPIPE if the encoder has gone.
 */
int
relay_pass(struct relay *r)
{
	const int	ret = 0 < r->len ? relay_write_(r) : relay_read_(r);
	const int	error = errno;

	if (0 < ret || (0 > ret && (EINTR == error || EAGAIN == error)))
		return (1);
	relay_stop(r);
	errno = error;

	return (ret);
}

void
relay_stop(struct relay *r)
{
	if (0 <= r->from) {
		(void)relay_libc.close(r->from);
		(void)relay_libc.close(r->to);
	}
	r->from = -1;
	r->len = 0;
}
