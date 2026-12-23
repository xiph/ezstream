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

static const struct {
	const char	*name;
	const char	*option;
	int		 argc;
}			streamer_roles[] = {
	{ "intake", "-I", 4 },
	{ "stream", "-S", 3 }
};

static pid_t		streamer_programs[STREAMER_NUM_KINDS];
static pid_t		*streamer_let_go;
static size_t		streamer_num_let_go;
static int		streamer_ended[2];
static struct imsgbuf	streamer_channel;
static int		streamer_running[STREAMER_NUM_KINDS];
static int		streamer_status[STREAMER_NUM_KINDS];
static char		*streamer_codec;

static void	streamer_child_ended_(int);
static void	streamer_handle_children_(void (*)(int));
static void	streamer_open_(struct imsgbuf *);
static int	streamer_start_(struct child [], const char *);
static int	streamer_introduce_(struct child []);
static int	streamer_encodes_(void);
static int	streamer_build_reencode_(struct imsg *, char **);
static int	streamer_build_metadata_(struct imsg *, char **);
static int	streamer_build_playlist_(char **);
static int	streamer_build_(struct imsg *, char **);
static void	streamer_start_program_(struct imsgbuf *, enum streamer_kind,
		    const char *);
static void	streamer_let_go_(void);
static int	streamer_answer_(struct imsgbuf *, struct imsg *);
static int	streamer_read_(struct imsgbuf *, enum streamer_role);
static int	streamer_end_child_(struct child *, int);
static void	streamer_collect_(struct imsgbuf *);
static int	streamer_wait_(struct child []);
static int	streamer_supervise_(const char *);
static int	streamer_wait_until_(const struct timespec *);
static int	streamer_next_(struct imsg *, const struct timespec *);
static int	streamer_receive_settings_(void);
static int	streamer_receive_peer_(void);
static void	streamer_give_up_(void);
static int	streamer_await_(struct imsg *, const struct timespec *);
static void	streamer_note_end_(struct imsg *);
static void	streamer_await_answer_(struct imsg *);
static int	streamer_end_(enum streamer_kind, const struct timespec *);
static int	streamer_read_line_(int, char *, size_t);
static char *	streamer_query_(enum streamer_msg, uint32_t, const char *,
		    size_t, int *);
static int	streamer_request_(enum streamer_msg, uint32_t, const char *,
		    size_t);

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

/* Only the intake process gets to know the signals. */
static int
streamer_start_(struct child c[], const char *path)
{
	const int	fd = worker_signals_fd();
	char		signals[16];
	int		i, ret = 0;

	(void)snprintf(signals, sizeof(signals), "%d", fd);
	for (i = 0; i < STREAMER_NONE && 0 == ret; i++) {
		(void)fcntl(fd, F_SETFD,
		    STREAMER_INTAKE == i ? 0 : FD_CLOEXEC);
		ret = child_start(&c[i], path, streamer_roles[i].name,
		    streamer_roles[i].option,
		    STREAMER_INTAKE == i ? signals : NULL, STDIN_FILENO);
	}
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (0 > ret && STREAMER_STREAM == i - 1)
		child_kill(&c[STREAMER_INTAKE]);

	return (ret);
}

/* Both get the settings, and a channel to each other. */
static int
streamer_introduce_(struct child c[])
{
	int	pair[2], i;

	if (0 > process_channel(pair)) {
		log_syserr(ERROR, errno, "socketpair");
		return (-1);
	}
	for (i = 0; i < STREAMER_NONE; i++) {
		streamer_open_(&c[i].channel);
		cfg_msg_compose_program(&c[i].channel);
		cfg_msg_compose(&c[i].channel);
		child_send(&c[i].channel, STREAMER_PEER, 0, pair[i], NULL, 0);
	}

	return (0);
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
 * The intake process parses media files, so it never gets to choose a
 * command.  These functions return -1 for an invalid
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

/* The intake process doesn't wait for its last decoder any more. */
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

/* Returns 1, 0 when the other end has gone, or -1 for an invalid message. */
static int
streamer_read_(struct imsgbuf *channel, enum streamer_role role)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(channel);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(channel, &msg)) {
		ret = STREAMER_INTAKE == role ?
		    streamer_answer_(channel, &msg) : -1;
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

static int
streamer_end_child_(struct child *c, int is_valid)
{
	if (is_valid)
		return (child_end(c));
	child_kill(c);
	log_error("%s process sent an invalid message", c->name);

	return (1);
}

/*
 * A process that loses the other one ends with 0, so the first status that
 * isn't says what happened.  Without control, nobody could end ezstream any
 * more, so everything ends.
 */
static int
streamer_wait_(struct child c[])
{
	struct pollfd	fds[STREAMER_NONE + 2];
	struct pollfd	*const control = &fds[STREAMER_NONE];
	struct pollfd	*const ended = &fds[STREAMER_NONE + 1];
	int		i, ret, left = STREAMER_NONE, status = 0;

	for (i = 0; i < STREAMER_NONE; i++) {
		fds[i].fd = c[i].channel.fd;
		fds[i].events = POLLIN;
	}
	control->fd = worker_signals_fd();
	/* Needed on macOS, which reports only what it is asked for. */
	control->events = POLLHUP;
	ended->fd = streamer_ended[0];
	ended->events = POLLIN;
	while (0 < left && 0 == status) {
		if (0 >= poll(fds, STREAMER_NONE + 2, -1))
			continue;
		if (control->revents & POLLHUP)
			(void)kill(0, SIGKILL);
		if (0 != ended->revents)
			streamer_collect_(&c[STREAMER_INTAKE].channel);
		for (i = 0; i < STREAMER_NONE && 0 == status; i++) {
			if (0 == fds[i].revents)
				continue;
			ret = streamer_read_(&c[i].channel,
			    (enum streamer_role)i);
			if (0 < ret)
				continue;
			status = streamer_end_child_(&c[i], 0 == ret);
			fds[i].fd = -1;
			left--;
			/* Nobody is left who asked for a program. */
			if (STREAMER_INTAKE == i)
				ended->fd = -1;
		}
	}
	for (i = 0; i < STREAMER_NONE; i++) {
		if (0 <= fds[i].fd)
			child_kill(&c[i]);
	}

	return (status);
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
streamer_receive_settings_(void)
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

/* Returns the channel to the other process. */
static int
streamer_receive_peer_(void)
{
	struct imsg	msg;
	int		fd = -1;

	if (0 > streamer_next_(&msg, NULL))
		return (-1);
	if (STREAMER_PEER == imsg_get_type(&msg))
		fd = imsg_get_fd(&msg);
	imsg_free(&msg);

	return (fd);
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

/* Reads up to the end of the first line, or as much as fits. */
static int
streamer_read_line_(int output, char *line, size_t size)
{
	size_t	 len = 0;
	ssize_t  num;
	char	*end = NULL;

	do {
		num = read(output, &line[len], size - 1 - len);
		if (0 > num)
			return (-1);
		end = memchr(&line[len], '\n', (size_t)num);
		len += (size_t)num;
	} while (NULL == end && 0 < num && size - 1 > len);
	line[NULL != end ? (size_t)(end + 1 - line) : len] = '\0';

	return (0);
}

/* Returns the line that the program has written, or NULL. */
static char *
streamer_query_(enum streamer_msg type, uint32_t id, const char *name,
    size_t size, int *status)
{
	const int	 output = streamer_request_(type, id, NULL, 0);
	char		*line;

	if (0 > output)
		return (NULL);
	line = xcalloc(size, sizeof(char));
	if (0 > streamer_read_line_(output, line, size)) {
		log_error("%s: output read error: %s", name, strerror(errno));
		xfree(line);
		line = NULL;
	}
	(void)close(output);
	(void)streamer_end_(STREAMER_QUERY, NULL);
	*status = streamer_status[STREAMER_QUERY];

	return (line);
}

static int
streamer_supervise_(const char *path)
{
	struct child	c[STREAMER_NONE];
	int		i;

	if (0 > streamer_start_(c, path))
		return (1);
	if (0 == streamer_introduce_(c))
		return (streamer_wait_(c));
	for (i = 0; i < STREAMER_NONE; i++)
		child_kill(&c[i]);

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

/*
 * Which program runs is up to the worker's configuration; the name is only
 * for messages.
 */
char *
streamer_metadata(const char *name, enum mdata_request request, int *status)
{
	return (streamer_query_(STREAMER_METADATA, request, name,
	    MDATA_LINE_SIZE, status));
}

char *
streamer_playlist(const char *name, int *status)
{
	return (streamer_query_(STREAMER_PLAYLIST, 0, name,
	    PLAYLIST_LINE_SIZE, status));
}

enum streamer_role
streamer_requested(int argc, char *argv[])
{
	int	i;

	for (i = 0; i < STREAMER_NONE; i++) {
		if (streamer_roles[i].argc == argc &&
		    0 == strcmp(argv[1], streamer_roles[i].option))
			break;
	}

	return ((enum streamer_role)i);
}

int
streamer_init(char *argv[], struct imsgbuf *peer)
{
	const char	*const intake = streamer_roles[STREAMER_INTAKE].option;
	int		 fd;

	if (0 > child_init(argv, &streamer_channel))
		return (-1);
	streamer_open_(&streamer_channel);
	if (0 == strcmp(argv[1], intake) &&
	    0 > worker_take_signals(argv[3])) {
		log_error("%s: only ezstream itself uses this option",
		    argv[1]);
		return (-1);
	}
	if (0 > streamer_receive_settings_() ||
	    0 > (fd = streamer_receive_peer_())) {
		log_error("cannot read the settings");
		return (-1);
	}
	child_open(peer, fd);
	streamer_open_(peer);

	return (0);
}
