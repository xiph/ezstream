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
#include "xalloc.h"

#ifndef EZ_TEST_HOOKS
static const
#endif
struct relay_libc	 relay_libc = {
	read,
	write,
	close
};

static void	relay_close_(int *);
static void	relay_stop_unused_(struct relay *);
static int	relay_read_(struct relay *);
static void	relay_write_(struct relay *, size_t);

/* For so many encoders, at least one. */
void
relay_init(struct relay *r, size_t num)
{
	size_t	i;

	memset(r, 0, sizeof(*r));
	r->from = -1;
	r->encoders = xcalloc(num, sizeof(*r->encoders));
	r->num = num;
	for (i = 0; i < num; i++)
		r->encoders[i].input = -1;
}

void
relay_destroy(struct relay *r)
{
	relay_stop(r);
	xfree(r->encoders);
}

static void
relay_close_(int *fd)
{
	if (0 <= *fd)
		(void)relay_libc.close(*fd);
	*fd = -1;
}

/* Without an encoder, nobody needs the decoder. */
static void
relay_stop_unused_(struct relay *r)
{
	size_t	i;

	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input)
			return;
	}
	relay_close_(&r->from);
}

/* Takes over all descriptors. An encoder without one is left out. */
void
relay_start(struct relay *r, int from, const int *inputs)
{
	size_t	i;

	r->from = from;
	for (i = 0; i < r->num; i++) {
		r->encoders[i].input = inputs[i];
		r->encoders[i].has_all = 0;
		(void)fcntl(inputs[i], F_SETFL, O_NONBLOCK);
	}
	relay_stop_unused_(r);
}

/* Fills in one entry for the decoder and one for each encoder. */
void
relay_watch(const struct relay *r, struct pollfd *fds)
{
	size_t	i;

	fds[0].fd = r->from;
	fds[0].events = POLLIN;
	for (i = 0; i < r->num; i++) {
		fds[i + 1].fd = -1;
		fds[i + 1].events = POLLOUT;
		if (0 < r->encoders[i].left) {
			fds[i + 1].fd = r->encoders[i].input;
			fds[0].fd = -1;
		}
	}
}

static int
relay_read_(struct relay *r)
{
	const ssize_t	n = relay_libc.read(r->from, r->data,
			    sizeof(r->data));
	const int	error = errno;
	size_t		i;

	if (0 > n && (EINTR == error || EAGAIN == error))
		return (1);
	if (0 >= n) {
		for (i = 0; i < r->num; i++)
			r->encoders[i].has_all = 0 <= r->encoders[i].input;
		relay_stop(r);
		errno = error;
		return ((int)n);
	}
	r->len = (size_t)n;
	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input)
			r->encoders[i].left = r->len;
	}

	return (1);
}

static void
relay_write_(struct relay *r, size_t i)
{
	struct relay_encoder	*const e = &r->encoders[i];
	const ssize_t		 n = relay_libc.write(e->input,
				     &r->data[r->len - e->left], e->left);

	if (0 <= n)
		e->left -= (size_t)n;
	else if (EINTR != errno && EAGAIN != errno)
		relay_drop(r, i);
}

/*
 * To be called with what poll() reports for relay_watch(). Returns 1, 0 when
 * the decoder has ended and nothing is left to pass on, or -1 with errno set
 * if its output can't be read. An encoder that has gone is dropped.
 */
int
relay_pass(struct relay *r, const struct pollfd *fds)
{
	size_t	i;

	for (i = 0; i < r->num; i++) {
		if (0 != fds[i + 1].revents)
			relay_write_(r, i);
	}

	return (0 != fds[0].revents ? relay_read_(r) : 1);
}

void
relay_drop(struct relay *r, size_t i)
{
	relay_close_(&r->encoders[i].input);
	r->encoders[i].left = 0;
	relay_stop_unused_(r);
}

/* Whether an encoder was still there when the decoder's output ended. */
int
relay_has_all(const struct relay *r, size_t i)
{
	return (r->encoders[i].has_all);
}

void
relay_stop(struct relay *r)
{
	size_t	i;

	for (i = 0; i < r->num; i++)
		relay_drop(r, i);
}
