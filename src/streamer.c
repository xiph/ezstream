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
#include "playlist.h"
#include "process.h"
#include "reencode.h"
#include "streamer.h"
#include "streamer_private.h"
#include "track.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define STREAMER_OPTION 	"-S"
#define STREAMER_NUM_ARGS	4
#define STREAMER_PATIENCE_MS	2000

#ifndef EZ_TEST_HOOKS
static const
#endif
struct streamer_libc	 streamer_libc = {
	clock_gettime,
	poll
};

/* One program of each kind may run, besides those that were let go. */
enum streamer_kind {
	STREAMER_CODEC,
	STREAMER_QUERY,
	STREAMER_NUM_KINDS
};

static pid_t		streamer_pid;
static pid_t		streamer_programs[STREAMER_NUM_KINDS];
static pid_t		*streamer_let_go;
static size_t		streamer_num_let_go;
static int		streamer_ended[2];
static struct imsgbuf	streamer_channel;
static int		streamer_running[STREAMER_NUM_KINDS];
static int		streamer_status[STREAMER_NUM_KINDS];
static char		*streamer_codec;

static void	streamer_wake_(int);
static void	streamer_child_ended_(int);
static void	streamer_handle_signals_(void (*)(int));
static void	streamer_handle_children_(void (*)(int));
static void	streamer_open_(struct imsgbuf *);
static int	streamer_start_(struct child *, const char *);
static int	streamer_encodes_(void);
static int	streamer_build_reencode_(struct imsg *, char **);
static int	streamer_build_metadata_(struct imsg *, char **);
static int	streamer_build_playlist_(char **);
static int	streamer_build_(struct imsg *, char **);
static void	streamer_start_program_(struct imsgbuf *, enum streamer_kind,
		    const char *);
static void	streamer_let_go_(void);
static int	streamer_answer_(struct imsgbuf *, struct imsg *);
static int	streamer_read_(struct imsgbuf *);
static void	streamer_collect_(struct imsgbuf *);
static int	streamer_wait_(struct child *);
static int	streamer_supervise_(const char *);
static int	streamer_wait_until_(const struct timespec *);
static int	streamer_next_(struct imsg *, const struct timespec *);
static int	streamer_receive_(void);
static void	streamer_give_up_(void);
static int	streamer_await_(struct imsg *, const struct timespec *);
static void	streamer_note_end_(struct imsg *);
static void	streamer_await_answer_(struct imsg *);
static int	streamer_end_(enum streamer_kind, const struct timespec *);
static int	streamer_request_(enum streamer_msg, uint32_t, const char *,
		    size_t);
static FILE *	streamer_query_(enum streamer_msg, uint32_t);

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

/*
 * The process that streams parses media files and what servers send, so it
 * never gets to choose a command.  These functions return -1 for an invalid
 * request.  A command that must not run is NULL, and has been logged.
 */
static int
streamer_build_reencode_(struct imsg *msg, char **command)
{
	struct ibuf	 data;
	mdata_t 	 md;
	char		*extension;

	if (!streamer_encodes_() || 0 > imsg_get_ibuf(msg, &data))
		return (-1);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	if (NULL == md)
		return (-1);
	if (NULL == mdata_get_filename(md)) {
		mdata_destroy(&md);
		return (-1);
	}

	extension = track_ext(mdata_get_filename(md));
	if (NULL != extension)
		*command = reencode_build_cmd(extension,
		    mdata_get_filename(md),
		    cfg_stream_list_find(cfg_get_streams(), CFG_DEFAULT), md);
	xfree(extension);
	mdata_destroy(&md);

	return (0);
}

static int
streamer_build_metadata_(struct imsg *msg, char **command)
{
	const char	*program = cfg_get_metadata_program();

	if (NULL == program || MDATA_SONGINFO < imsg_get_id(msg))
		return (-1);
	*command = mdata_build_cmd(program,
	    (enum mdata_request)imsg_get_id(msg));

	return (0);
}

static int
streamer_build_playlist_(char **command)
{
	const cfg_stream_t	 s = cfg_stream_list_find(cfg_get_streams(),
				    CFG_DEFAULT);
	const char		*name;
	cfg_intake_t		 i;

	if (NULL == s)
		return (-1);
	name = cfg_stream_get_intake(s);
	i = cfg_intake_list_find(cfg_get_intakes(),
	    NULL != name ? name : CFG_DEFAULT);
	if (NULL == i || CFG_INTAKE_PROGRAM != cfg_intake_get_type(i) ||
	    NULL == cfg_intake_get_filename(i))
		return (-1);
	*command = playlist_build_cmd(cfg_intake_get_filename(i));

	return (0);
}

static int
streamer_build_(struct imsg *msg, char **command)
{
	switch (imsg_get_type(msg)) {
	case STREAMER_REENCODE:
		return (streamer_build_reencode_(msg, command));
	case STREAMER_METADATA:
		return (streamer_build_metadata_(msg, command));
	case STREAMER_PLAYLIST:
		return (streamer_build_playlist_(command));
	default:
		return (-1);
	}
}

static void
streamer_start_program_(struct imsgbuf *channel, enum streamer_kind kind,
    const char *command)
{
	const size_t	len = strlen(command) + 1;
	int		output;

	output = process_start_shell(command,
	    STREAMER_CODEC == kind && cfg_get_program_quiet_stderr(),
	    &streamer_programs[kind]);
	if (0 > output)
		child_send(channel, STREAMER_FAILED, (uint32_t)errno, -1,
		    command, len);
	else
		child_send(channel, STREAMER_STARTED, 0, output, command, len);
}

/* The process that streams doesn't wait for its last decoder any more. */
static void
streamer_let_go_(void)
{
	if (0 == streamer_programs[STREAMER_CODEC])
		return;
	streamer_let_go = xreallocarray(streamer_let_go,
	    streamer_num_let_go + 1, sizeof(*streamer_let_go));
	streamer_let_go[streamer_num_let_go++] =
	    streamer_programs[STREAMER_CODEC];
	streamer_programs[STREAMER_CODEC] = 0;
}

static int
streamer_answer_(struct imsgbuf *channel, struct imsg *msg)
{
	const enum streamer_kind	 kind =
	    STREAMER_REENCODE == imsg_get_type(msg) ? STREAMER_CODEC :
	    STREAMER_QUERY;
	char				*command = NULL;

	if (STREAMER_CODEC == kind)
		streamer_let_go_();
	if (0 != streamer_programs[kind] ||
	    0 > streamer_build_(msg, &command))
		return (-1);
	if (NULL == command)
		child_send(channel, STREAMER_REFUSED, 0, -1, NULL, 0);
	else
		streamer_start_program_(channel, kind, command);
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
	size_t	i = 0;
	ssize_t n;
	int	kind, status;

	n = read(streamer_ended[0], buf, sizeof(buf));
	(void)n;
	for (kind = 0; kind < STREAMER_NUM_KINDS; kind++) {
		if (0 == streamer_programs[kind] ||
		    streamer_programs[kind] != waitpid(streamer_programs[kind],
		    &status, WNOHANG))
			continue;
		streamer_programs[kind] = 0;
		child_send(channel, STREAMER_ENDED, (uint32_t)kind, -1,
		    &status, sizeof(status));
	}
	while (i < streamer_num_let_go) {
		if (streamer_let_go[i] == waitpid(streamer_let_go[i], NULL,
		    WNOHANG))
			streamer_let_go[i] =
			    streamer_let_go[--streamer_num_let_go];
		else
			i++;
	}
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

/* Returns 1 when there is something to read, or 0 some time after `start`. */
static int
streamer_wait_until_(const struct timespec *start)
{
	struct pollfd	fds;
	struct timespec now;
	long		left;
	int		ret;

	fds.fd = streamer_channel.fd;
	fds.events = POLLIN;
	do {
		(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC, &now);
		left = STREAMER_PATIENCE_MS -
		    (long)(now.tv_sec - start->tv_sec) * 1000 -
		    (now.tv_nsec - start->tv_nsec) / 1000000;
		ret = streamer_libc.poll(&fds, 1, 0 < left ? (int)left : 0);
	} while (0 > ret);

	return (0 < ret);
}

/*
 * Returns 1 with a message, or -1 if the worker has gone.  With a start time,
 * returns 0 if no message comes in time.
 */
static int
streamer_next_(struct imsg *msg, const struct timespec *start)
{
	while (1 != imsgbuf_get(&streamer_channel, msg)) {
		if (NULL != start && !streamer_wait_until_(start))
			return (0);
		if (1 != imsgbuf_read(&streamer_channel))
			return (-1);
	}

	return (1);
}

static int
streamer_receive_(void)
{
	struct imsg	msg;
	int		ret;

	do {
		if (0 > streamer_next_(&msg, NULL))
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
streamer_await_(struct imsg *msg, const struct timespec *start)
{
	const int	ret = streamer_next_(msg, start);

	if (0 > ret)
		streamer_give_up_();

	return (ret);
}

static void
streamer_note_end_(struct imsg *msg)
{
	const uint32_t	kind = imsg_get_id(msg);

	(void)imsg_get_data(msg, &streamer_status[kind],
	    sizeof(streamer_status[kind]));
	streamer_running[kind] = 0;
	imsg_free(msg);
}

/* A program may end while the answer to another request is on its way. */
static void
streamer_await_answer_(struct imsg *msg)
{
	(void)streamer_await_(msg, NULL);
	while (STREAMER_ENDED == imsg_get_type(msg)) {
		streamer_note_end_(msg);
		(void)streamer_await_(msg, NULL);
	}
}

/* Returns the program's output, or -1. */
static int
streamer_request_(enum streamer_msg type, uint32_t id, const char *data,
    size_t len)
{
	const enum streamer_kind	 kind = STREAMER_REENCODE == type ?
					     STREAMER_CODEC : STREAMER_QUERY;
	struct imsg			 msg;
	struct ibuf			 command;
	int				 output = -1;

	child_send(&streamer_channel, type, id, -1, data, len);
	streamer_await_answer_(&msg);
	if (0 > imsg_get_ibuf(&msg, &command)) {
		imsg_free(&msg);
		return (-1);
	}

	if (STREAMER_CODEC == kind)
		log_info("running command: %s", (char *)ibuf_data(&command));
	else
		log_debug("running command: %s", (char *)ibuf_data(&command));
	if (STREAMER_FAILED == imsg_get_type(&msg))
		log_error("execution error: %s: %s",
		    (char *)ibuf_data(&command),
		    strerror((int)imsg_get_id(&msg)));
	else {
		output = imsg_get_fd(&msg);
		if (0 > output)
			streamer_give_up_();
		(void)fcntl(output, F_SETFD, FD_CLOEXEC);
		streamer_running[kind] = 1;
		if (STREAMER_CODEC == kind) {
			xfree(streamer_codec);
			streamer_codec = xstrdup(ibuf_data(&command));
		}
	}
	imsg_free(&msg);

	return (output);
}

static FILE *
streamer_query_(enum streamer_msg type, uint32_t id)
{
	const int	output = streamer_request_(type, id, NULL, 0);

	return (0 > output ? NULL : fdopen(output, "r"));
}

/* Returns 1 when the program has ended, or 0 if it doesn't in time. */
static int
streamer_end_(enum streamer_kind kind, const struct timespec *start)
{
	struct imsg	msg;

	while (streamer_running[kind]) {
		if (0 == streamer_await_(&msg, start))
			return (0);
		streamer_note_end_(&msg);
	}

	return (1);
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
	streamer_handle_children_(streamer_child_ended_);
	ret = streamer_supervise_(path);
	streamer_handle_children_(SIG_DFL);
	(void)close(streamer_ended[0]);
	(void)close(streamer_ended[1]);

	return (ret);
}

int
streamer_reencode(mdata_t md)
{
	char	*data;
	size_t	 len;
	int	 output;

	data = mdata_pack(md, &len);
	if (STREAMER_MSG_MAX < len) {
		log_error("cannot reencode: %s: metadata longer than %d bytes",
		    mdata_get_filename(md), STREAMER_MSG_MAX);
		xfree(data);
		return (-1);
	}
	output = streamer_request_(STREAMER_REENCODE, 0, data, len);
	xfree(data);

	return (output);
}

/* The output must be closed. */
void
streamer_reencode_end(void)
{
	struct timespec start;

	(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC, &start);
	if (!streamer_end_(STREAMER_CODEC, &start))
		log_warning("program still running after its track: %s",
		    streamer_codec);
}

/* Which programs these are is up to the worker's configuration. */
FILE *
streamer_metadata(const char *not_used, enum mdata_request request)
{
	(void)not_used;

	return (streamer_query_(STREAMER_METADATA, request));
}

FILE *
streamer_playlist(const char *not_used)
{
	(void)not_used;

	return (streamer_query_(STREAMER_PLAYLIST, 0));
}

int
streamer_query_end(FILE *output, const char *name)
{
	(void)fclose(output);
	(void)streamer_end_(STREAMER_QUERY, NULL);

	return (util_check_status(name, streamer_status[STREAMER_QUERY]));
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
