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
#include <imsg.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cfg_msg.h"
#include "child.h"
#include "log.h"
#include "streamer.h"
#include "worker.h"

#define STREAMER_OPTION 	"-S"
#define STREAMER_NUM_ARGS	4

static pid_t		streamer_pid;
static struct imsgbuf	streamer_channel;

static void	streamer_wake_(int);
static void	streamer_handle_signals_(void (*)(int));
static int	streamer_start_(struct child *, const char *);
static int	streamer_wait_(struct child *);
static int	streamer_receive_(void);

/* The process that streams reads the signals itself, once one wakes it. */
static void
streamer_wake_(int sig)
{
	const int	saved_errno = errno;

	(void)kill(streamer_pid, sig);
	errno = saved_errno;
}

static void
streamer_handle_signals_(void (*handler)(int))
{
	static const int	signals[] = { SIGHUP, SIGUSR1, SIGUSR2 };
	struct sigaction	act;
	size_t			i;

	memset(&act, 0, sizeof(act));
	act.sa_handler = handler;
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
		(void)sigaction(signals[i], &act, NULL);
}

static int
streamer_start_(struct child *c, const char *path)
{
	const int	fd = worker_signals_fd();
	char		signals[16];
	int		ret;

	(void)snprintf(signals, sizeof(signals), "%d", fd);
	(void)fcntl(fd, F_SETFD, 0);
	ret = child_start(c, path, "stream", STREAMER_OPTION, signals,
	    STDIN_FILENO);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);

	return (ret);
}

/*
 * Returns 0 when the process that streams has ended, or -1.  Without control,
 * nobody could end ezstream any more, so everything ends.
 */
static int
streamer_wait_(struct child *c)
{
	struct pollfd	fds[2];
	int		ret;

	fds[0].fd = c->channel.fd;
	fds[0].events = POLLIN;
	fds[1].fd = worker_signals_fd();
	/* Needed on macOS, which reports only what it is asked for. */
	fds[1].events = POLLHUP;
	do {
		ret = poll(fds, 2, -1);
		if (0 < ret && fds[1].revents & POLLHUP)
			(void)kill(0, SIGKILL);
	} while (0 >= ret || 0 == fds[0].revents);

	ret = imsgbuf_read(&c->channel);

	return (0 == ret || (0 > ret && ECONNRESET == errno) ? 0 : -1);
}

static int
streamer_receive_(void)
{
	struct imsg	msg;
	int		ret;

	do {
		while (1 != imsgbuf_get(&streamer_channel, &msg)) {
			if (1 != imsgbuf_read(&streamer_channel))
				return (-1);
		}
		ret = cfg_msg_receive(&msg);
		imsg_free(&msg);
	} while (0 == ret);

	return (0 < ret ? 0 : -1);
}

int
streamer_run(const char *path)
{
	struct child	c;
	int		ret;

	if (0 > streamer_start_(&c, path))
		return (1);
	streamer_pid = c.pid;
	streamer_handle_signals_(streamer_wake_);

	cfg_msg_compose_program(&c.channel);
	cfg_msg_compose(&c.channel);
	ret = 0 > imsgbuf_flush(&c.channel) ? 0 : streamer_wait_(&c);
	streamer_handle_signals_(SIG_IGN);
	if (0 == ret)
		return (child_end(&c));
	child_kill(&c);
	log_error("stream process sent an invalid message");

	return (1);
}

int
streamer_is_requested(int argc, char *argv[])
{
	return (STREAMER_NUM_ARGS == argc &&
	    0 == strcmp(argv[1], STREAMER_OPTION));
}

int
streamer_init(char *argv[])
{
	if (0 > child_init(argv, &streamer_channel))
		return (-1);
	if (0 > worker_take_signals(argv[3])) {
		log_error("%s: only ezstream itself uses this option",
		    STREAMER_OPTION);
		return (-1);
	}
	if (0 > streamer_receive_()) {
		log_error("cannot read the settings");
		return (-1);
	}

	return (0);
}
