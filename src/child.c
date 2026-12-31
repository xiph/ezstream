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

#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "child.h"
#include "child_private.h"
#include "log.h"
#include "process.h"
#include "xalloc.h"

#define CHILD_NUM_ARGS	3
#define CHILD_MAX_ARGS	(CHILD_NUM_ARGS + 2)
#define CHILD_MAX_TRIES	200
#define CHILD_PAUSE_NS	50000000L

#ifndef EZ_TEST_HOOKS
static const
#endif
struct child_libc	 child_libc = {
	imsgbuf_init,
	imsg_compose,
	imsgbuf_flush,
	imsgbuf_write,
	nanosleep,
	waitpid
};

static void	child_close_(struct child *);
static int	child_wait_(const struct child *);
static int	child_is_gone_(int);
static int	child_retry_(int *);

void
child_open(struct imsgbuf *channel, int fd)
{
	if (0 > child_libc.imsgbuf_init(channel, fd)) {
		log_syserr(ALERT, errno, "imsgbuf_init");
		exit(1);
	}
}

static void
child_close_(struct child *c)
{
	(void)close(c->channel.fd);
	imsgbuf_clear(&c->channel);
}

int
child_start(struct child *c, const char *path, const char *name,
    const char *option, const char *const more[], int in)
{
	struct process_child	 started;
	char			 title[32];
	char			*args[CHILD_MAX_ARGS + 1];
	int			 ret, error, i, num = CHILD_NUM_ARGS;

	(void)snprintf(title, sizeof(title), "ezstream: %s", name);
	args[0] = xstrdup(title);
	args[1] = xstrdup(option);
	args[2] = xstrdup(PACKAGE_VERSION);
	for (i = 0; NULL != more && NULL != more[i]; i++)
		args[num++] = xstrdup(more[i]);
	args[num] = NULL;
	ret = process_start_child(&started, path, args, in);
	error = errno;
	for (i = 0; i < num; i++)
		xfree(args[i]);
	if (0 > ret) {
		log_error("cannot start the %s process: %s", name,
		    strerror(error));
		return (-1);
	}

	c->name = name;
	c->pid = started.pid;
	child_open(&c->channel, started.channel);

	return (0);
}

/* On some systems, a child's SIGCHLD interrupts the wait for its end. */
static int
child_wait_(const struct child *c)
{
	pid_t	ret;
	int	status;

	do {
		status = 0;
		ret = child_libc.waitpid(c->pid, &status, 0);
	} while (0 > ret && EINTR == errno);

	return (status);
}

/* A child that ends with a status of its own has said why. */
int
child_end(struct child *c)
{
	int	status;

	child_close_(c);
	status = child_wait_(c);
	if (!WIFSIGNALED(status))
		return (WEXITSTATUS(status));

	/* Asked to end, e.g. by killall(1), before its parent is. */
	if (SIGTERM == WTERMSIG(status) || SIGINT == WTERMSIG(status))
		(void)raise(WTERMSIG(status));
	log_error("%s process ended by signal %d", c->name, WTERMSIG(status));

	return (1);
}

void
child_kill(struct child *c)
{
	(void)kill(c->pid, SIGKILL);
	(void)child_wait_(c);
	child_close_(c);
}

int
child_init(char *argv[], struct imsgbuf *channel)
{
	struct stat	st;

	if (0 > fstat(PROCESS_PARENT_CHANNEL, &st) || !S_ISSOCK(st.st_mode)) {
		log_error("%s: only ezstream itself uses this option", argv[1]);
		return (-1);
	}
	if (0 != strcmp(argv[2], PACKAGE_VERSION)) {
		log_error("this is ezstream %s, but ezstream %s started it; start ezstream again",
		    PACKAGE_VERSION, argv[2]);
		return (-1);
	}
	(void)fcntl(PROCESS_PARENT_CHANNEL, F_SETFD, FD_CLOEXEC);
	child_open(channel, PROCESS_PARENT_CHANNEL);

	return (0);
}

void
child_compose(struct imsgbuf *channel, uint32_t type, uint32_t id, int fd,
    const void *data, size_t len)
{
	if (1 != child_libc.imsg_compose(channel, type, id, 0, fd, data,
	    len)) {
		log_syserr(ALERT, errno, "imsg_compose");
		exit(1);
	}
}

static int
child_is_gone_(int error)
{
	return (EPIPE == error || ECONNRESET == error || ENOTCONN == error);
}

/*
 * sendmsg(2) fails while too many descriptors are in flight. Linux counts those
 * of all processes of a user.
 */
static int
child_retry_(int *tries)
{
	const struct timespec	pause = { 0, CHILD_PAUSE_NS };

	if (CHILD_MAX_TRIES <= ++*tries)
		return (-1);
	(void)child_libc.nanosleep(&pause, NULL);

	return (0);
}

int
child_flush(struct imsgbuf *channel)
{
	int	tries = 0;

	while (0 > child_libc.imsgbuf_flush(channel)) {
		if (child_is_gone_(errno) || 0 > child_retry_(&tries))
			return (-1);
	}

	return (0);
}

int
child_push(struct imsgbuf *channel, int *tries)
{
	if (0 == imsgbuf_queuelen(channel))
		return (0);
	if (0 == child_libc.imsgbuf_write(channel)) {
		*tries = 0;
		return (0);
	}
	if (child_is_gone_(errno) || 0 == child_retry_(tries))
		return (0);
	log_syserr(ALERT, errno, "sendmsg");

	return (-1);
}

/* If nobody is at the other end, reading from the channel tells. */
void
child_send(struct imsgbuf *channel, uint32_t type, uint32_t id, int fd,
    const void *data, size_t len)
{
	child_compose(channel, type, id, fd, data, len);
	if (0 > child_flush(channel) && !child_is_gone_(errno)) {
		log_syserr(ALERT, errno, "sendmsg");
		exit(1);
	}
}
