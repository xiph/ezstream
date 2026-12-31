/*
 * Copyright (C) 2026 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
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
#include <limits.h>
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
static int	relay_has_encoder_(const struct relay *);
static int	relay_needs_more_(const struct relay *);
static size_t	relay_room_(const struct relay *);
static void	relay_begin_(struct relay *, int, int);
static void	relay_finish_encoder_(struct relay *, size_t);
static void	relay_end_(struct relay *);
static void	relay_keep_head_(struct relay *, size_t);
static int	relay_read_(struct relay *);
static void	relay_write_(struct relay *, size_t);

void
relay_init(struct relay *r, size_t num)
{
	size_t	i;

	memset(r, 0, sizeof(*r));
	r->from = -1;
	r->encoders = xcalloc(num, sizeof(*r->encoders));
	r->num = num;
	r->data = xmalloc(RELAY_AHEAD_MAX);
	for (i = 0; i < num; i++)
		r->encoders[i].input = -1;
}

void
relay_destroy(struct relay *r)
{
	relay_stop(r);
	xfree(r->encoders);
	xfree(r->data);
}

static void
relay_close_(int *fd)
{
	if (0 <= *fd)
		(void)relay_libc.close(*fd);
	*fd = -1;
}

static int
relay_has_encoder_(const struct relay *r)
{
	size_t	i;

	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input)
			return (1);
	}

	return (0);
}

static int
relay_needs_more_(const struct relay *r)
{
	size_t	i;

	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input && 0 == r->encoders[i].left)
			return (1);
	}

	return (!relay_has_encoder_(r));
}

static size_t
relay_room_(const struct relay *r)
{
	const unsigned long long	allowed = r->limit > r->total ?
					    r->limit - r->total : 0;
	size_t				i, room, most = 0;

	for (i = 0; i < r->num; i++) {
		if (most < r->encoders[i].left)
			most = r->encoders[i].left;
	}

	room = RELAY_AHEAD_MAX - most;

	return (allowed < room ? (size_t)allowed : room);
}

static void
relay_begin_(struct relay *r, int from, int is_live)
{
	r->from = from;
	r->has_ended = 0;
	r->is_live = is_live;
	r->total = 0;
	r->limit = ULLONG_MAX;
}

/* Takes over all descriptors. An encoder without one is left out. */
void
relay_start(struct relay *r, int from, const int *inputs)
{
	size_t	i;

	relay_begin_(r, from, 0);
	for (i = 0; i < r->num; i++) {
		r->encoders[i].input = inputs[i];
		r->encoders[i].head = 0;
		r->encoders[i].has_all = 0;
		(void)fcntl(inputs[i], F_SETFL, O_NONBLOCK);
	}
}

void
relay_start_live(struct relay *r, int from)
{
	relay_begin_(r, from, 1);
}

void
relay_limit(struct relay *r, unsigned long long limit)
{
	r->limit = limit;
}

/* Fills in one entry for the decoder and one for each encoder. */
void
relay_watch(const struct relay *r, struct pollfd *fds)
{
	size_t	i;

	fds[0].fd = (r->is_live || relay_needs_more_(r)) &&
	    0 < relay_room_(r) ? r->from : -1;
	fds[0].events = POLLIN;
	for (i = 0; i < r->num; i++) {
		fds[i + 1].fd = 0 < r->encoders[i].left ?
		    r->encoders[i].input : -1;
		fds[i + 1].events = POLLOUT;
	}
}

static void
relay_finish_encoder_(struct relay *r, size_t i)
{
	r->encoders[i].has_all = 1;
	relay_close_(&r->encoders[i].input);
}

static void
relay_end_(struct relay *r)
{
	size_t	i;

	r->has_ended = 1;
	relay_close_(&r->from);
	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input && 0 == r->encoders[i].left)
			relay_finish_encoder_(r, i);
	}
}

static void
relay_keep_head_(struct relay *r, size_t len)
{
	size_t	kept, room;

	if (RELAY_HEAD_SIZE <= r->total)
		return;
	kept = (size_t)r->total;
	room = RELAY_HEAD_SIZE - kept;
	memcpy(&r->head[kept], &r->data[r->end], len < room ? len : room);
}

static int
relay_read_(struct relay *r)
{
	const size_t	room = relay_room_(r), size = RELAY_AHEAD_MAX - r->end;
	const ssize_t	n = relay_libc.read(r->from, &r->data[r->end],
			    room < size ? room : size);
	const int	error = errno;
	size_t		i;

	if (0 > n && (EINTR == error || EAGAIN == error))
		return (0);
	if (0 >= n) {
		relay_end_(r);
		errno = error;
		return ((int)n);
	}
	relay_keep_head_(r, (size_t)n);
	r->end = (r->end + (size_t)n) % RELAY_AHEAD_MAX;
	r->total += (size_t)n;
	for (i = 0; i < r->num; i++) {
		if (0 <= r->encoders[i].input)
			r->encoders[i].left += (size_t)n;
	}

	return (0);
}

static void
relay_write_(struct relay *r, size_t i)
{
	struct relay_encoder	*const e = &r->encoders[i];
	const size_t		 start = (r->end + RELAY_AHEAD_MAX -
				     e->left) % RELAY_AHEAD_MAX;
	const size_t		 size = RELAY_AHEAD_MAX - start;
	ssize_t 		 n;

	if (0 < e->head)
		n = relay_libc.write(e->input,
		    &r->head[RELAY_HEAD_SIZE - e->head], e->head);
	else
		n = relay_libc.write(e->input, &r->data[start],
		    e->left < size ? e->left : size);

	if (0 <= n) {
		e->left -= (size_t)n;
		e->head -= 0 < e->head ? (size_t)n : 0;
		if (r->has_ended && 0 == e->left)
			relay_finish_encoder_(r, i);
	} else if (EINTR != errno && EAGAIN != errno)
		relay_drop(r, i);
}

/*
 * Returns 1, 0 when the decoder has ended and nothing is left to pass on, or -1
 * with errno set if its output can't be read.
 */
int
relay_pass(struct relay *r, const struct pollfd *fds)
{
	size_t	i;

	for (i = 0; i < r->num; i++) {
		if (0 != fds[i + 1].revents)
			relay_write_(r, i);
	}

	if (0 != fds[0].revents && 0 > relay_read_(r))
		return (-1);

	return (!r->has_ended || relay_has_encoder_(r));
}

void
relay_drop(struct relay *r, size_t i)
{
	relay_close_(&r->encoders[i].input);
	r->encoders[i].left = 0;
}

void
relay_stop_unused(struct relay *r)
{
	if (!relay_has_encoder_(r))
		relay_close_(&r->from);
}

int
relay_is_reading(const struct relay *r)
{
	return (0 <= r->from);
}

int
relay_is_full(const struct relay *r, size_t i)
{
	return (RELAY_AHEAD_MAX == r->encoders[i].left);
}

int
relay_is_waiting(const struct relay *r, size_t i)
{
	return (0 <= r->encoders[i].input && 0 == r->encoders[i].left);
}

int
relay_is_held_up(const struct relay *r, size_t i, size_t by)
{
	return (0 <= r->encoders[i].input && 0 == r->encoders[i].left &&
	    RELAY_AHEAD_MAX == r->encoders[by].left);
}

int
relay_has_all(const struct relay *r, size_t i)
{
	return (r->encoders[i].has_all);
}

int
relay_can_join(const struct relay *r, unsigned long long position)
{
	return (0 <= r->from || (r->has_ended && position < r->total));
}

/* Takes over the descriptor. */
unsigned long long
relay_join(struct relay *r, size_t i, int input, unsigned long long position)
{
	struct relay_encoder		*const e = &r->encoders[i];
	const unsigned long long	 oldest = RELAY_AHEAD_MAX < r->total ?
					     r->total - RELAY_AHEAD_MAX : 0;
	const unsigned long long	 newest = RELAY_HEAD_SIZE < r->total ?
					     r->total - RELAY_HEAD_SIZE : 0;
	unsigned long long		 start;

	start = (position < newest ? position : newest) / RELAY_STEP;
	if (oldest > start * RELAY_STEP)
		start = (oldest + RELAY_STEP - 1) / RELAY_STEP;
	start *= RELAY_STEP;
	(void)fcntl(input, F_SETFL, O_NONBLOCK);
	e->input = input;
	e->left = (size_t)(r->total - start);
	e->head = 0 < start ? RELAY_HEAD_SIZE : 0;
	e->has_all = 0;
	if (r->has_ended && 0 == e->left)
		relay_finish_encoder_(r, i);

	return (start);
}

void
relay_stop(struct relay *r)
{
	size_t	i;

	r->has_ended = 0;
	for (i = 0; i < r->num; i++)
		relay_drop(r, i);
	relay_stop_unused(r);
}
