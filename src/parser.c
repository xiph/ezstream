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
#include <imsg.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "child.h"
#include "log.h"
#include "parser.h"
#include "parser_private.h"

#define PARSER_OPTION		"-P"
#define PARSER_NUM_ARGS 	4
#define PARSER_PATIENCE_MS	10000

#ifndef EZ_TEST_HOOKS
static const
#endif
struct parser_libc	 parser_libc = {
	clock_gettime,
	poll
};

static void	parser_wait_(const struct child *);
static int	parser_next_(struct child *, struct imsg *);
static int	parser_receive_(struct child *);
static int	parser_send_(struct imsgbuf *);

static void
parser_wait_(const struct child *parser)
{
	struct pollfd	fds;
	struct timespec start, now;

	fds.fd = parser->channel.fd;
	fds.events = POLLIN;
	(void)parser_libc.clock_gettime(CLOCK_MONOTONIC, &start);
	if (0 != parser_libc.poll(&fds, 1, PARSER_PATIENCE_MS))
		return;
	log_warning("still waiting for parser process %ld to read %s",
	    (long)parser->pid, cfg_get_program_config_file());
	(void)parser_libc.poll(&fds, 1, -1);
	(void)parser_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	log_warning("waited %ld seconds for parser process %ld",
	    (long)(now.tv_sec - start.tv_sec), (long)parser->pid);
}

static int
parser_next_(struct child *parser, struct imsg *msg)
{
	int	ret;

	while (0 == (ret = imsgbuf_get(&parser->channel, msg))) {
		parser_wait_(parser);
		ret = imsgbuf_read(&parser->channel);
		if (0 >= ret)
			break;
	}

	return (ret);
}

static int
parser_receive_(struct child *parser)
{
	struct imsg	msg;
	int		complete = 0, ret;

	while (0 < (ret = parser_next_(parser, &msg))) {
		ret = complete ? -1 : cfg_msg_receive(&msg);
		imsg_free(&msg);
		if (0 > ret)
			break;
		complete = ret;
	}

	return (0 > ret ? -1 : complete);
}

static int
parser_send_(struct imsgbuf *channel)
{
	if (0 > cfg_file_reload(STDIN_FILENO))
		return (-1);
	imsgbuf_allow_fdpass(channel);
	cfg_msg_compose(channel);
	if (0 > child_flush(channel)) {
		log_syserr(ERROR, errno, "cannot send the settings");
		return (-1);
	}

	return (0);
}

int
parser_load(const char *path, int cfg_fd)
{
	const char	*const args[] = {
		cfg_get_program_config_file(), NULL
	};
	struct child	 parser;
	int		 ret, complete, status = 0;

	ret = child_start(&parser, path, "parser", PARSER_OPTION, args,
	    cfg_fd);
	(void)close(cfg_fd);
	if (0 > ret)
		return (-1);

	imsgbuf_allow_fdpass(&parser.channel);
	complete = parser_receive_(&parser);
	if (0 > complete)
		child_kill(&parser);
	else
		status = child_end(&parser);
	if (0 > status)
		log_error("%s: parser process ended by signal %d",
		    cfg_get_program_config_file(), -status);
	if (0 != status)
		return (-1);
	if (1 == complete)
		return (0);
	log_error("parser process sent invalid settings");

	return (-1);
}

int
parser_is_requested(int argc, char *argv[])
{
	return (PARSER_NUM_ARGS == argc &&
	    0 == strcmp(argv[1], PARSER_OPTION));
}

int
parser_run(char *argv[])
{
	struct imsgbuf	channel;
	int		ret;

	if (0 > child_init(argv, &channel))
		return (1);
	(void)cfg_set_program_config_file(argv[3], NULL);
	ret = parser_send_(&channel);
	imsgbuf_clear(&channel);

	return (0 > ret ? 1 : 0);
}
