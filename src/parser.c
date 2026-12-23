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

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <imsg.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "log.h"
#include "parser.h"
#include "parser_private.h"
#include "process.h"
#include "xalloc.h"

#define PARSER_NUM_ARGS 	4
#define PARSER_PATIENCE_MS	10000

#ifndef EZ_TEST_HOOKS
static const
#endif
struct parser_libc	 parser_libc = {
	clock_gettime,
	poll,
	imsgbuf_init
};

static char	parser_name[] = "ezstream: parser";
static char	parser_option[] = "-P";
static char	parser_version[] = PACKAGE_VERSION;

static void	parser_open_(struct imsgbuf *, int);
static void	parser_wait_(int, pid_t);
static int	parser_next_(struct imsgbuf *, struct imsg *, pid_t);
static int	parser_receive_(struct imsgbuf *, pid_t);
static int	parser_result_(int, int);

static void
parser_open_(struct imsgbuf *buf, int channel)
{
	if (0 > parser_libc.imsgbuf_init(buf, channel)) {
		log_syserr(ALERT, errno, "imsgbuf_init");
		exit(1);
	}
}

static void
parser_wait_(int channel, pid_t pid)
{
	struct pollfd	fds;
	struct timespec start, now;

	fds.fd = channel;
	fds.events = POLLIN;
	(void)parser_libc.clock_gettime(CLOCK_MONOTONIC, &start);
	if (0 != parser_libc.poll(&fds, 1, PARSER_PATIENCE_MS))
		return;
	log_warning("still waiting for parser process %ld to read %s",
	    (long)pid, cfg_get_program_config_file());
	(void)parser_libc.poll(&fds, 1, -1);
	(void)parser_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	log_warning("waited %ld seconds for parser process %ld",
	    (long)(now.tv_sec - start.tv_sec), (long)pid);
}

/* Returns 1 with a message, 0 when the parser has ended, or -1. */
static int
parser_next_(struct imsgbuf *buf, struct imsg *msg, pid_t pid)
{
	int	ret;

	while (0 == (ret = imsgbuf_get(buf, msg))) {
		parser_wait_(buf->fd, pid);
		ret = imsgbuf_read(buf);
		if (0 >= ret)
			break;
	}

	return (ret);
}

/* Returns 1 for complete settings, 0 for incomplete ones, or -1. */
static int
parser_receive_(struct imsgbuf *buf, pid_t pid)
{
	struct imsg	msg;
	int		complete = 0, ret;

	while (0 < (ret = parser_next_(buf, &msg, pid))) {
		ret = complete ? -1 : cfg_msg_receive(&msg);
		imsg_free(&msg);
		if (0 > ret)
			break;
		complete = ret;
	}

	return (0 > ret ? -1 : complete);
}

/* A parser that ends with a status of its own has said why. */
static int
parser_result_(int complete, int status)
{
	if (0 > complete || (0 == complete && 0 == status)) {
		log_error("parser process sent invalid settings");
		return (-1);
	}
	if (WIFSIGNALED(status)) {
		/* Asked to end, e.g. by killall(1), before the worker is. */
		if (SIGTERM == WTERMSIG(status) || SIGINT == WTERMSIG(status))
			(void)raise(WTERMSIG(status));
		log_error("parser process ended by signal %d",
		    WTERMSIG(status));
	}

	return (0 == status ? 0 : -1);
}

int
parser_load(const char *path, int cfg_fd)
{
	struct process_child	 parser;
	struct imsgbuf		 buf;
	char			*args[PARSER_NUM_ARGS + 1];
	int			 ret, error, complete, status = 0;

	args[0] = parser_name;
	args[1] = parser_option;
	args[2] = parser_version;
	args[3] = xstrdup(cfg_get_program_config_file());
	args[4] = NULL;
	ret = process_start_child(&parser, path, args, cfg_fd);
	error = errno;
	xfree(args[3]);
	(void)close(cfg_fd);
	if (0 > ret) {
		log_syserr(ERROR, error, "cannot start the parser process");
		return (-1);
	}

	parser_open_(&buf, parser.channel);
	complete = parser_receive_(&buf, parser.pid);
	imsgbuf_clear(&buf);
	(void)close(parser.channel);
	if (0 > complete)
		(void)kill(parser.pid, SIGKILL);
	(void)waitpid(parser.pid, &status, 0);

	return (parser_result_(complete, status));
}

int
parser_is_requested(int argc, char *argv[])
{
	return (PARSER_NUM_ARGS == argc &&
	    0 == strcmp(argv[1], parser_option));
}

int
parser_run(char *argv[])
{
	struct imsgbuf	buf;
	struct stat	st;
	int		ret;

	if (0 > fstat(PROCESS_PARENT_CHANNEL, &st) || !S_ISSOCK(st.st_mode)) {
		log_error("%s: only ezstream itself uses this option",
		    parser_option);
		return (1);
	}
	if (0 != strcmp(argv[2], PACKAGE_VERSION)) {
		log_error("this is ezstream %s, but ezstream %s started it; start ezstream again",
		    PACKAGE_VERSION, argv[2]);
		return (1);
	}
	(void)cfg_set_program_config_file(argv[3], NULL);
	if (0 > cfg_file_reload(STDIN_FILENO))
		return (1);

	parser_open_(&buf, PROCESS_PARENT_CHANNEL);
	cfg_msg_compose(&buf);
	ret = imsgbuf_flush(&buf);
	if (0 > ret)
		log_syserr(ERROR, errno, "cannot send the settings");
	imsgbuf_clear(&buf);

	return (0 > ret ? 1 : 0);
}
