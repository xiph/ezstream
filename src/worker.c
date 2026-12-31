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

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "worker.h"
#include "worker_private.h"
#include "xalloc.h"

#define WORKER_OPTION		"-W"
#define WORKER_NUM_ARGS 	5

#ifndef EZ_TEST_HOOKS
static const
#endif
struct worker_libc	 worker_libc = {
	write,
	pipe
};

static char	worker_name[] = "ezstream: worker";
static char	**worker_args;
static int	worker_signals = -1;

static char *	worker_fd2str_(int);
static int	worker_str2fd_(const char *, int *);

static char *
worker_fd2str_(int fd)
{
	char	str[16];

	(void)snprintf(str, sizeof(str), "%d", fd);

	return (xstrdup(str));
}

static int
worker_str2fd_(const char *str, int *fd)
{
	const char	*errstr;

	*fd = (int)strtonum(str, STDERR_FILENO + 1, INT_MAX, &errstr);
	if (NULL != errstr)
		return (-1);

	return (fcntl(*fd, F_GETFD));
}

char **
worker_argv_create(char *argv[], const char *path, int cfg_fd, int signals)
{
	char	**args;
	size_t	  num;

	for (num = 0; NULL != argv[num]; num++)
		;
	args = xcalloc(num + WORKER_NUM_ARGS + 1, sizeof(*args));
	args[0] = worker_name;
	args[1] = xstrdup(WORKER_OPTION);
	args[2] = xstrdup(PACKAGE_VERSION);
	args[3] = xstrdup(path);
	args[4] = worker_fd2str_(cfg_fd);
	args[5] = worker_fd2str_(signals);
	memcpy(&args[WORKER_NUM_ARGS + 1], &argv[1],
	    (num - 1) * sizeof(*args));

	return (args);
}

void
worker_argv_destroy(char *args[])
{
	int	i;

	for (i = 1; i <= WORKER_NUM_ARGS; i++)
		xfree(args[i]);
	xfree(args);
}

int
worker_init(int *argc, char **argv[], const char **path, int *cfg_fd)
{
	char	**args = *argv;

	if (WORKER_NUM_ARGS >= *argc || 0 != strcmp(args[1], WORKER_OPTION))
		return (0);
	if (0 != strcmp(args[2], PACKAGE_VERSION)) {
		log_error("this is ezstream %s, but ezstream %s started it; use the full path to start ezstream",
		    PACKAGE_VERSION, args[2]);
		return (-1);
	}
	if (0 > worker_str2fd_(args[4], cfg_fd) ||
	    0 > worker_str2fd_(args[5], &worker_signals)) {
		log_error("%s: only ezstream itself uses this option",
		    WORKER_OPTION);
		return (-1);
	}
	(void)fcntl(worker_signals, F_SETFD, FD_CLOEXEC);
	*path = args[3];

	*argc -= WORKER_NUM_ARGS;
	worker_args = xcalloc((size_t)*argc + 1, sizeof(*worker_args));
	worker_args[0] = args[0];
	memcpy(&worker_args[1], &args[WORKER_NUM_ARGS + 1],
	    (size_t)(*argc - 1) * sizeof(*worker_args));
	*argv = worker_args;

	return (1);
}

int
worker_pipe(int fds[2])
{
	if (0 > worker_libc.pipe(fds))
		return (-1);
	(void)fcntl(fds[0], F_SETFL, O_NONBLOCK);
	(void)fcntl(fds[1], F_SETFL, O_NONBLOCK);
	(void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);

	return (0);
}

int
worker_send_signal(int fd, int sig)
{
	unsigned char	c = (unsigned char)sig;

	return (1 == worker_libc.write(fd, &c, sizeof(c)) ? 0 : -1);
}

int
worker_signals_fd(void)
{
	return (worker_signals);
}

int
worker_take_signals(const char *str)
{
	if (0 > worker_str2fd_(str, &worker_signals))
		return (-1);
	(void)fcntl(worker_signals, F_SETFD, FD_CLOEXEC);

	return (0);
}

int
worker_next_signal(void)
{
	unsigned char	c;

	return (1 == read(worker_signals, &c, sizeof(c)) ? c : 0);
}
