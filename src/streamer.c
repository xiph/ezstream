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

#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "child.h"
#include "log.h"
#include "mdata.h"
#include "process.h"
#include "reencode.h"
#include "streamer.h"
#include "streamer_private.h"
#include "track.h"
#include "worker.h"
#include "xalloc.h"

#define STREAMER_OPTION 	"-S"
#define STREAMER_NUM_ARGS	4

static pid_t		streamer_pid;
static pid_t		streamer_program;
static int		streamer_ended[2];
static struct imsgbuf	streamer_channel;

static void	streamer_wake_(int);
static void	streamer_child_ended_(int);
static void	streamer_handle_signals_(void (*)(int));
static void	streamer_handle_children_(void (*)(int));
static void	streamer_open_(struct imsgbuf *);
static int	streamer_start_(struct child *, const char *);
static int	streamer_encodes_(void);
static char *	streamer_command_(mdata_t);
static void	streamer_start_program_(struct imsgbuf *, const char *);
static int	streamer_answer_(struct imsgbuf *, struct imsg *);
static int	streamer_read_(struct imsgbuf *);
static void	streamer_collect_(struct imsgbuf *);
static int	streamer_wait_(struct child *);
static int	streamer_supervise_(const char *);
static int	streamer_next_(struct imsg *);
static int	streamer_receive_(void);
static void	streamer_give_up_(void);

/* The process that streams reads the signals itself, once one wakes it. */
static void
streamer_wake_(int sig)
{
	const int	saved_errno = errno;

	(void)kill(streamer_pid, sig);
	errno = saved_errno;
}

static void
streamer_child_ended_(int sig)
{
	const int	saved_errno = errno;
	ssize_t 	written;

	(void)sig;
	written = write(streamer_ended[1], "", 1);
	(void)written;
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

static void
streamer_handle_children_(void (*handler)(int))
{
	struct sigaction	act;

	memset(&act, 0, sizeof(act));
	act.sa_handler = handler;
	(void)sigaction(SIGCHLD, &act, NULL);
}

static void
streamer_open_(struct imsgbuf *channel)
{
	imsgbuf_allow_fdpass(channel);
	(void)imsgbuf_set_maxsize(channel, STREAMER_MSG_MAX);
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

static int
streamer_encodes_(void)
{
	const cfg_stream_t	s = cfg_stream_list_find(cfg_get_streams(),
				    CFG_DEFAULT);

	return (NULL != s && NULL != cfg_stream_get_encoder(s) &&
	    NULL != cfg_encoder_list_find(cfg_get_encoders(),
	    cfg_stream_get_encoder(s)));
}

static char *
streamer_command_(mdata_t md)
{
	const char	*filename = mdata_get_filename(md);
	char		*extension, *command;

	extension = track_ext(filename);
	if (NULL == extension)
		return (NULL);
	command = reencode_build_cmd(extension, filename,
	    cfg_stream_list_find(cfg_get_streams(), CFG_DEFAULT), md);
	xfree(extension);

	return (command);
}

static void
streamer_start_program_(struct imsgbuf *channel, const char *command)
{
	const size_t	len = strlen(command) + 1;
	int		output;

	output = process_start_shell(command, cfg_get_program_quiet_stderr(),
	    &streamer_program);
	if (0 > output)
		child_send(channel, STREAMER_FAILED, (uint32_t)errno, -1,
		    command, len);
	else
		child_send(channel, STREAMER_STARTED, 0, output, command, len);
}

/*
 * The process that streams parses media files and what servers send, so it
 * never gets to choose a command.  Returns -1 for an invalid request.
 */
static int
streamer_answer_(struct imsgbuf *channel, struct imsg *msg)
{
	struct ibuf	 data;
	mdata_t 	 md;
	char		*command;

	if (0 != streamer_program ||
	    STREAMER_REENCODE != imsg_get_type(msg) ||
	    !streamer_encodes_() ||
	    0 > imsg_get_ibuf(msg, &data))
		return (-1);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	if (NULL == md)
		return (-1);

	command = streamer_command_(md);
	mdata_destroy(&md);
	if (NULL == command)
		child_send(channel, STREAMER_REFUSED, 0, -1, NULL, 0);
	else
		streamer_start_program_(channel, command);
	xfree(command);

	return (1);
}

/* Returns 1, 0 when the process that streams has ended, or -1. */
static int
streamer_read_(struct imsgbuf *channel)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(channel);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(channel, &msg)) {
		ret = streamer_answer_(channel, &msg);
		imsg_free(&msg);
	}

	return (ret);
}

static void
streamer_collect_(struct imsgbuf *channel)
{
	char	buf[64];
	ssize_t n;

	n = read(streamer_ended[0], buf, sizeof(buf));
	(void)n;
	if (0 == streamer_program ||
	    streamer_program != waitpid(streamer_program, NULL, WNOHANG))
		return;
	streamer_program = 0;
	child_send(channel, STREAMER_ENDED, 0, -1, NULL, 0);
}

/*
 * Returns 0 when the process that streams has ended, or -1.  Without control,
 * nobody could end ezstream any more, so everything ends.
 */
static int
streamer_wait_(struct child *c)
{
	struct pollfd	fds[3];
	int		ret = 1;

	fds[0].fd = c->channel.fd;
	fds[0].events = POLLIN;
	fds[1].fd = worker_signals_fd();
	/* Needed on macOS, which reports only what it is asked for. */
	fds[1].events = POLLHUP;
	fds[2].fd = streamer_ended[0];
	fds[2].events = POLLIN;
	while (0 < ret) {
		if (0 >= poll(fds, 3, -1))
			continue;
		if (fds[1].revents & POLLHUP)
			(void)kill(0, SIGKILL);
		if (0 != fds[2].revents)
			streamer_collect_(&c->channel);
		if (0 != fds[0].revents)
			ret = streamer_read_(&c->channel);
	}

	return (ret);
}

/* Returns -1 if the worker has gone. */
static int
streamer_next_(struct imsg *msg)
{
	while (1 != imsgbuf_get(&streamer_channel, msg)) {
		if (1 != imsgbuf_read(&streamer_channel))
			return (-1);
	}

	return (0);
}

static int
streamer_receive_(void)
{
	struct imsg	msg;
	int		ret;

	do {
		if (0 > streamer_next_(&msg))
			return (-1);
		ret = cfg_msg_receive(&msg);
		imsg_free(&msg);
	} while (0 == ret);

	return (0 < ret ? 0 : -1);
}

static void
streamer_give_up_(void)
{
	log_error("no valid answer from the worker process");
	exit(1);
}

static int
streamer_supervise_(const char *path)
{
	struct child	c;
	int		ret;

	if (0 > streamer_start_(&c, path))
		return (1);
	streamer_pid = c.pid;
	streamer_handle_signals_(streamer_wake_);
	streamer_open_(&c.channel);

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
streamer_run(const char *path)
{
	int	ret;

	if (0 > worker_pipe(streamer_ended)) {
		log_syserr(ERROR, errno, "pipe");
		return (1);
	}
	(void)fcntl(streamer_ended[0], F_SETFD, FD_CLOEXEC);
	streamer_program = 0;
	streamer_handle_children_(streamer_child_ended_);
	ret = streamer_supervise_(path);
	streamer_handle_children_(SIG_DFL);
	(void)close(streamer_ended[0]);
	(void)close(streamer_ended[1]);

	return (ret);
}

FILE *
streamer_reencode(mdata_t md)
{
	struct imsg	 msg;
	struct ibuf	 command;
	FILE		*output = NULL;
	char		*data;
	size_t		 len;

	data = mdata_pack(md, &len);
	if (STREAMER_MSG_MAX < len) {
		log_error("cannot reencode: %s: metadata longer than %d bytes",
		    mdata_get_filename(md), STREAMER_MSG_MAX);
		xfree(data);
		return (NULL);
	}
	child_send(&streamer_channel, STREAMER_REENCODE, 0, -1, data, len);
	xfree(data);
	if (0 > streamer_next_(&msg))
		streamer_give_up_();

	if (0 == imsg_get_ibuf(&msg, &command)) {
		log_info("running command: %s", (char *)ibuf_data(&command));
		if (STREAMER_FAILED == imsg_get_type(&msg))
			log_error("execution error: %s: %s",
			    (char *)ibuf_data(&command),
			    strerror((int)imsg_get_id(&msg)));
		else if (NULL == (output = fdopen(imsg_get_fd(&msg), "r")))
			streamer_give_up_();
		else
			(void)fcntl(fileno(output), F_SETFD, FD_CLOEXEC);
	}
	imsg_free(&msg);

	return (output);
}

void
streamer_reencode_end(FILE *output)
{
	struct imsg	msg;

	(void)fclose(output);
	if (0 > streamer_next_(&msg))
		streamer_give_up_();
	imsg_free(&msg);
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
	streamer_open_(&streamer_channel);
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
