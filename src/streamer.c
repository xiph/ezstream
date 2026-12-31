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
#include "intake.h"
#include "log.h"
#include "mdata.h"
#include "playlist.h"
#include "process.h"
#include "progress.h"
#include "reencode.h"
#include "streamer.h"
#include "streamer_private.h"
#include "tags.h"
#include "track.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define STREAMER_PIPE_ENDS	2

#ifndef EZ_TEST_HOOKS
static const
#endif
struct streamer_libc	 streamer_libc = {
	kill,
	poll,
	clock_gettime,
	sysconf
};

static const struct {
	const char	*name;
	const char	*option;
	int		 argc;
}			streamer_roles[] = {
	{ "intake", "-I", 5 },
	{ "stream", "-S", 3 }
};

static const char		*streamer_path;
static const char *const	*streamer_streams;
static size_t		streamer_num_streams;
static size_t		streamer_num_children;
static cfg_encoder_t	*streamer_encoders;
static pid_t		*streamer_programs;
static size_t		streamer_num_programs;
static int		streamer_reads_tags;
static pid_t		*streamer_let_go;
static size_t		streamer_num_let_go;
static int		streamer_ended[2];
static struct progress	streamer_progress;
static struct {
	int		 is_over;
	int		 status;
	struct timespec  since;
}			streamer_programme;

static void	streamer_child_ended_(int);
static void	streamer_handle_children_(void (*)(int));
static void	streamer_find_encoders_(void);
static void	streamer_forget_programs_(void);
static size_t	streamer_num_files_(void);
static int	streamer_check_files_(void);
static void	streamer_open_(struct imsgbuf *);
static int	streamer_start_(struct child [], const char *);
static void	streamer_forget_password_(cfg_stream_t, void *);
static int	streamer_introduce_(struct child []);
static int	streamer_encodes_(struct imsg *);
static int	streamer_build_codec_(struct imsg *, char **);
static int	streamer_build_metadata_(struct imsg *, char **);
static int	streamer_build_playlist_(char **);
static int	streamer_copy_filename_(struct imsg *, char **);
static int	streamer_build_(struct imsg *, char **);
static size_t	streamer_number_(struct imsg *);
static int	streamer_needs_input_(struct imsg *);
static int	streamer_input_(struct imsg *);
static void	streamer_start_program_(struct imsgbuf *, size_t,
		    const char *, int);
static void	streamer_let_go_(size_t);
static int	streamer_answer_(struct imsgbuf *, struct imsg *);
static int	streamer_note_finish_(struct imsg *);
static int	streamer_obey_(struct imsgbuf *, size_t, struct imsg *);
static int	streamer_read_(struct imsgbuf *, size_t);
static int	streamer_end_child_(struct child *, int);
static void	streamer_collect_(struct imsgbuf *);
static int	streamer_ms_left_(void);
static int	streamer_timeout_(void);
static int	streamer_give_up_(const struct pollfd []);
static int	streamer_wait_(struct child [], struct pollfd []);
static int	streamer_supervise_(struct child [], const char *);
static int	streamer_next_(struct imsgbuf *, struct imsg *);
static int	streamer_receive_settings_(struct imsgbuf *);
static int	streamer_receive_peer_(struct imsgbuf *,
		    struct streamer_peer **, int);
static void	streamer_forget_peers_(struct streamer_peer *, int);
static int	streamer_receive_peers_(struct imsgbuf *,
		    struct streamer_peer **);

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
streamer_find_encoders_(void)
{
	cfg_stream_t	 s;
	const char	*name;
	size_t		 i;

	streamer_encoders = xcalloc(streamer_num_streams,
	    sizeof(*streamer_encoders));
	for (i = 0; i < streamer_num_streams; i++) {
		s = cfg_stream_list_find(cfg_get_streams(),
		    streamer_streams[i]);
		name = NULL != s ? cfg_stream_get_encoder(s) : NULL;
		if (NULL != name)
			streamer_encoders[i] = cfg_encoder_list_find(
			    cfg_get_encoders(), name);
	}
}

static void
streamer_forget_programs_(void)
{
	xfree(streamer_encoders);
	xfree(streamer_programs);
	xfree(streamer_let_go);
	streamer_let_go = NULL;
	streamer_num_let_go = 0;
}

static size_t
streamer_num_files_(void)
{
	const size_t	num_passwords = cfg_stream_list_nentries(
			    cfg_get_streams());
	const size_t	num_open = num_passwords + STREAMER_PIPE_ENDS;
	const size_t	num_channels = streamer_num_children + 1;
	const size_t	num_inputs = 1;
	const size_t	starting = num_open + num_channels +
			    STREAMER_PIPE_ENDS + num_inputs;
	size_t		num_reencoded = 0, playing, i;

	for (i = 0; i < streamer_num_streams; i++) {
		if (NULL != streamer_encoders[i] &&
		    !cfg_encoder_reads_files(streamer_encoders[i]))
			num_reencoded++;
	}
	playing = intake_max_own_files(streamer_num_streams, num_reencoded);

	return ((starting > playing ? starting : playing) - num_open);
}

static int
streamer_check_files_(void)
{
	const size_t	num = streamer_num_files_();
	const size_t	num_free = util_count_free_files(num);
	const int	error = errno;
	long		limit = -1;

	if (num == num_free)
		return (0);
	if (EMFILE == error)
		limit = streamer_libc.sysconf(_SC_OPEN_MAX);
	if (0 > limit)
		log_error("cannot open %zu files: %s", num, strerror(error));
	else
		log_error("this configuration needs %zu open files, but only %ld are allowed",
		    (size_t)limit + num - num_free, limit);

	return (-1);
}

static void
streamer_open_(struct imsgbuf *channel)
{
	imsgbuf_allow_fdpass(channel);
	(void)imsgbuf_set_maxsize(channel, STREAMER_MSG_MAX);
}

/* The pipe that brings the signals can have only one reader. */
static int
streamer_start_(struct child c[], const char *path)
{
	const int		fd = worker_signals_fd();
	enum streamer_role	role = STREAMER_INTAKE;
	char			signals[16];
	const char		*const args[] = {
		signals, cfg_get_program_config_file(), NULL
	};
	size_t			i;
	int			ret = 0;

	(void)snprintf(signals, sizeof(signals), "%d", fd);
	for (i = 0; i < streamer_num_children && 0 == ret; i++) {
		(void)fcntl(fd, F_SETFD,
		    STREAMER_INTAKE == role ? 0 : FD_CLOEXEC);
		ret = child_start(&c[i], path, streamer_roles[role].name,
		    streamer_roles[role].option,
		    STREAMER_INTAKE == role ? args : NULL,
		    STREAMER_INTAKE == role ? STDIN_FILENO : PROCESS_NO_INPUT);
		role = STREAMER_STREAM;
	}
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	while (0 > ret && 0 < --i)
		child_kill(&c[i - 1]);

	return (ret);
}

static void
streamer_forget_password_(cfg_stream_t s, void *unused)
{
	(void)unused;
	cfg_stream_set_password_fd(s, -1);
}

static int
streamer_introduce_(struct child c[])
{
	const size_t	num = streamer_num_streams;
	size_t		i;
	int		pair[2];

	for (i = 0; i < streamer_num_children; i++) {
		streamer_open_(&c[i].channel);
		if (STREAMER_STREAM < i)
			cfg_set_program_rtstatus_output(0, NULL);
		cfg_msg_compose_program(&c[i].channel);
		if (STREAMER_INTAKE == i)
			cfg_msg_compose_intake(&c[i].channel,
			    streamer_streams, num);
		else
			cfg_msg_compose_stream(&c[i].channel,
			    streamer_streams[i - STREAMER_STREAM]);
	}
	cfg_stream_list_foreach(cfg_get_streams(), streamer_forget_password_,
	    NULL);
	for (i = 0; i < num; i++) {
		if (0 > process_channel(pair)) {
			log_syserr(ERROR, errno, "socketpair");
			return (-1);
		}
		child_send(&c[STREAMER_INTAKE].channel, STREAMER_PEER,
		    (uint32_t)num, pair[0], streamer_streams[i],
		    strlen(streamer_streams[i]) + 1);
		child_send(&c[STREAMER_STREAM + i].channel, STREAMER_PEER, 1,
		    pair[1], streamer_streams[i],
		    strlen(streamer_streams[i]) + 1);
	}

	return (0);
}

static int
streamer_encodes_(struct imsg *msg)
{
	const int	is_decoder = STREAMER_DECODE == imsg_get_type(msg);
	cfg_encoder_t	e;
	size_t		i;

	for (i = 0; i < streamer_num_streams; i++) {
		e = streamer_encoders[i];
		if (NULL != e && (is_decoder ? !cfg_encoder_reads_files(e) :
		    i == imsg_get_id(msg)))
			return (1);
	}

	return (0);
}

/*
 * The intake process parses media files, so it never gets to choose a
 * command. These functions return -1 for an invalid request. A command that
 * must not run is NULL, and has been logged.
 */
static int
streamer_build_codec_(struct imsg *msg, char **command)
{
	struct ibuf	 data;
	mdata_t 	 md;
	const char	*filename;
	char		*extension;

	if (!streamer_encodes_(msg) || 0 > imsg_get_ibuf(msg, &data))
		return (-1);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	if (NULL == md)
		return (-1);
	filename = mdata_get_filename(md);
	if (NULL == filename) {
		mdata_destroy(&md);
		return (-1);
	}

	extension = track_ext(filename);
	if (NULL != extension)
		*command = STREAMER_DECODE == imsg_get_type(msg) ?
		    reencode_build_decoder(extension, filename,
		    streamer_encoders, streamer_num_streams, md) :
		    reencode_build_encoder(extension, filename,
		    streamer_encoders[imsg_get_id(msg)], md);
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

/* All streams share one intake. */
static int
streamer_build_playlist_(char **command)
{
	const cfg_stream_t	 s = cfg_stream_list_find(cfg_get_streams(),
				    streamer_streams[0]);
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
streamer_copy_filename_(struct imsg *msg, char **filename)
{
	struct ibuf	 data;
	const char	*name;

	if (0 > imsg_get_ibuf(msg, &data))
		return (-1);
	name = ibuf_data(&data);
	if ('\0' != name[ibuf_size(&data) - 1])
		return (-1);
	*filename = xstrdup(name);

	return (0);
}

static int
streamer_build_(struct imsg *msg, char **command)
{
	switch (imsg_get_type(msg)) {
	case STREAMER_DECODE:
	case STREAMER_ENCODE:
		return (streamer_build_codec_(msg, command));
	case STREAMER_METADATA:
		return (streamer_build_metadata_(msg, command));
	case STREAMER_PLAYLIST:
		return (streamer_build_playlist_(command));
	case STREAMER_TAGS:
		return (streamer_copy_filename_(msg, command));
	default:
		return (-1);
	}
}

static size_t
streamer_number_(struct imsg *msg)
{
	switch (imsg_get_type(msg)) {
	case STREAMER_DECODE:
		return (STREAMER_DECODER);
	case STREAMER_ENCODE:
		return (STREAMER_ENCODER + (size_t)imsg_get_id(msg));
	default:
		return (STREAMER_QUERY);
	}
}

static int
streamer_needs_input_(struct imsg *msg)
{
	return (STREAMER_ENCODE == imsg_get_type(msg) &&
	    !cfg_encoder_reads_files(streamer_encoders[imsg_get_id(msg)]));
}

static int
streamer_input_(struct imsg *msg)
{
	const int	fd = imsg_get_fd(msg);

	if (0 > fd)
		return (streamer_needs_input_(msg) ? -1 : STDIN_FILENO);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);

	return (fd);
}

static void
streamer_start_program_(struct imsgbuf *channel, size_t number,
    const char *command, int in)
{
	const size_t	len = strlen(command) + 1;
	int		output;

	if (STREAMER_QUERY == number && streamer_reads_tags)
		output = tags_start(streamer_path, command,
		    &streamer_programs[number]);
	else
		output = process_start_shell(command, in,
		    STREAMER_QUERY != number && cfg_get_program_quiet_stderr(),
		    &streamer_programs[number]);
	if (0 > output)
		child_send(channel, STREAMER_FAILED, (uint32_t)errno, -1,
		    command, len);
	else
		child_send(channel, STREAMER_STARTED, 0, output, command, len);
}

/* The intake process doesn't wait for the last one any more. */
static void
streamer_let_go_(size_t number)
{
	if (0 == streamer_programs[number])
		return;
	if (STREAMER_QUERY == number && streamer_reads_tags)
		(void)streamer_libc.kill(streamer_programs[number], SIGKILL);
	streamer_let_go = xreallocarray(streamer_let_go,
	    streamer_num_let_go + 1, sizeof(*streamer_let_go));
	streamer_let_go[streamer_num_let_go++] = streamer_programs[number];
	streamer_programs[number] = 0;
}

static int
streamer_answer_(struct imsgbuf *channel, struct imsg *msg)
{
	char	*command = NULL;
	size_t	 number;
	int	 in;

	if (0 > streamer_build_(msg, &command))
		return (-1);
	number = streamer_number_(msg);
	streamer_let_go_(number);
	if (STREAMER_QUERY == number)
		streamer_reads_tags = STREAMER_TAGS == imsg_get_type(msg);
	if (NULL == command)
		child_send(channel, STREAMER_REFUSED, 0, -1, NULL, 0);
	else {
		in = streamer_input_(msg);
		if (0 > in)
			child_send(channel, STREAMER_FAILED, EMFILE, -1,
			    command, strlen(command) + 1);
		else
			streamer_start_program_(channel, number, command, in);
		if (STDIN_FILENO < in)
			(void)close(in);
	}
	xfree(command);

	return (1);
}

static int
streamer_note_finish_(struct imsg *msg)
{
	streamer_programme.is_over = 1;
	streamer_programme.status = 0 != imsg_get_id(msg);
	(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC,
	    &streamer_programme.since);

	return (1);
}

static int
streamer_obey_(struct imsgbuf *channel, size_t who, struct imsg *msg)
{
	if (STREAMER_WAITS == imsg_get_type(msg) ||
	    STREAMER_MEANWHILE == imsg_get_type(msg))
		return (progress_receive(&streamer_progress, who, msg));
	if (STREAMER_INTAKE != who)
		return (-1);
	if (STREAMER_FINISHED == imsg_get_type(msg))
		return (streamer_note_finish_(msg));
	if (STREAMER_LET_GO == imsg_get_type(msg)) {
		streamer_let_go_(STREAMER_QUERY);
		return (1);
	}

	return (streamer_answer_(channel, msg));
}

static int
streamer_read_(struct imsgbuf *channel, size_t who)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(channel);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(channel, &msg)) {
		ret = streamer_obey_(channel, who, &msg);
		imsg_free(&msg);
	}

	return (ret);
}

static void
streamer_collect_(struct imsgbuf *channel)
{
	char	buf[64];
	size_t	i;
	ssize_t n;
	int	status;

	n = read(streamer_ended[0], buf, sizeof(buf));
	(void)n;
	for (i = 0; i < streamer_num_programs; i++) {
		if (0 == streamer_programs[i] || streamer_programs[i] !=
		    waitpid(streamer_programs[i], &status, WNOHANG))
			continue;
		streamer_programs[i] = 0;
		child_send(channel, STREAMER_ENDED, (uint32_t)i, -1, &status,
		    sizeof(status));
	}
	i = 0;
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

static int
streamer_ms_left_(void)
{
	const struct timespec	*const since = &streamer_programme.since;
	struct timespec 	 now;
	long long		 ms;

	if (!streamer_programme.is_over)
		return (-1);
	(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	ms = (long long)(now.tv_sec - since->tv_sec) * 1000 +
	    (now.tv_nsec - since->tv_nsec) / 1000000;

	return (STREAMER_LAG_S * 1000 > ms ?
	    (int)(STREAMER_LAG_S * 1000 - ms) : 0);
}

static int
streamer_timeout_(void)
{
	const int	left = streamer_ms_left_();
	const int	timeout = progress_timeout(&streamer_progress);

	return (0 > left || (0 <= timeout && timeout < left) ? timeout :
	    left);
}

static int
streamer_give_up_(const struct pollfd fds[])
{
	size_t	i;

	for (i = 0; i < streamer_num_streams; i++) {
		if (0 <= fds[STREAMER_STREAM + i].fd)
			log_warning("stream: %s: not done after %d seconds; ending without it",
			    streamer_streams[i], STREAMER_LAG_S);
	}

	return (streamer_programme.status);
}

/*
 * A process exits with 0 if it loses its peer, so the first other status is the
 * cause. After SIGSTOP and SIGCONT, there may be unread messages although the
 * time is up.
 */
static int
streamer_wait_(struct child c[], struct pollfd fds[])
{
	const size_t	num = streamer_num_children;
	struct pollfd	*const control = &fds[num];
	struct pollfd	*const ended = &fds[num + 1];
	size_t		i, left = num;
	int		ret, status = 0, is_due = 0;

	for (i = 0; i < num; i++) {
		fds[i].fd = c[i].channel.fd;
		fds[i].events = POLLIN;
	}
	control->fd = worker_signals_fd();
	/* Needed on macOS, which reports only what it is asked for. */
	control->events = POLLHUP;
	ended->fd = streamer_ended[0];
	ended->events = POLLIN;
	while (0 < left && 0 == status) {
		if (is_due) {
			status = streamer_give_up_(fds);
			break;
		}
		is_due = 0 == streamer_ms_left_();
		ret = streamer_libc.poll(fds, (nfds_t)(num + 2),
		    streamer_timeout_());
		if (0 > util_check_poll(ret)) {
			status = 1;
			break;
		}
		if (0 == ret)
			progress_check(&streamer_progress);
		if (0 >= ret)
			continue;
		if (control->revents & POLLHUP)
			(void)streamer_libc.kill(0, SIGKILL);
		if (0 != ended->revents)
			streamer_collect_(&c[STREAMER_INTAKE].channel);
		for (i = 0; i < num && 0 == status; i++) {
			if (0 == fds[i].revents)
				continue;
			ret = streamer_read_(&c[i].channel, i);
			if (0 < ret)
				continue;
			progress_note_end(&streamer_progress, i);
			status = streamer_end_child_(&c[i], 0 == ret);
			fds[i].fd = -1;
			left--;
			/* Nobody is left who asked for a program. */
			if (STREAMER_INTAKE == i)
				ended->fd = -1;
		}
	}
	for (i = 0; i < num; i++) {
		if (0 <= fds[i].fd)
			child_kill(&c[i]);
	}

	return (status);
}

static int
streamer_next_(struct imsgbuf *worker, struct imsg *msg)
{
	while (1 != imsgbuf_get(worker, msg)) {
		if (1 != imsgbuf_read(worker))
			return (-1);
	}

	return (0);
}

static int
streamer_receive_settings_(struct imsgbuf *worker)
{
	struct imsg	msg;
	int		ret;

	do {
		if (0 > streamer_next_(worker, &msg))
			return (-1);
		ret = cfg_msg_receive(&msg);
		imsg_free(&msg);
	} while (0 == ret);

	return (0 < ret ? 0 : -1);
}

static int
streamer_receive_peer_(struct imsgbuf *worker, struct streamer_peer **peers,
    int i)
{
	struct imsg	msg;
	struct ibuf	name;
	int		fd, num = -1;

	if (0 > streamer_next_(worker, &msg))
		return (-1);
	if (STREAMER_PEER == imsg_get_type(&msg) &&
	    0 <= (fd = imsg_get_fd(&msg))) {
		num = (int)imsg_get_id(&msg);
		if (0 == i)
			*peers = xcalloc((size_t)num, sizeof(**peers));
		child_open(&(*peers)[i].channel, fd);
		streamer_open_(&(*peers)[i].channel);
		(void)imsg_get_ibuf(&msg, &name);
		(*peers)[i].stream = xstrdup(ibuf_data(&name));
	}
	imsg_free(&msg);

	return (num);
}

static void
streamer_forget_peers_(struct streamer_peer *peers, int num)
{
	int	i;

	for (i = 0; i < num; i++) {
		imsgbuf_clear(&peers[i].channel);
		xfree(peers[i].stream);
	}
	xfree(peers);
}

static int
streamer_receive_peers_(struct imsgbuf *worker, struct streamer_peer **peers)
{
	int	i, num = 1;

	*peers = NULL;
	for (i = 0; i < num; i++) {
		num = streamer_receive_peer_(worker, peers, i);
		if (0 > num)
			streamer_forget_peers_(*peers, i);
	}

	return (num);
}

static int
streamer_supervise_(struct child c[], const char *path)
{
	struct pollfd	*fds;
	size_t		 i;
	int		 ret;

	if (0 > streamer_check_files_() || 0 > streamer_start_(c, path))
		return (1);
	if (0 > streamer_introduce_(c)) {
		for (i = 0; i < streamer_num_children; i++)
			child_kill(&c[i]);
		return (1);
	}
	fds = xcalloc(streamer_num_children + 2, sizeof(*fds));
	ret = streamer_wait_(c, fds);
	xfree(fds);

	return (ret);
}

int
streamer_run(const char *path, const char *const *streams, size_t num)
{
	struct child	*c;
	int		 ret;

	if (0 > worker_pipe(streamer_ended)) {
		log_syserr(ERROR, errno, "pipe");
		return (1);
	}
	(void)fcntl(streamer_ended[0], F_SETFD, FD_CLOEXEC);
	streamer_handle_children_(streamer_child_ended_);
	streamer_path = path;
	streamer_streams = streams;
	streamer_num_streams = num;
	streamer_num_children = num + 1;
	streamer_find_encoders_();
	streamer_num_programs = STREAMER_ENCODER + num;
	streamer_programs = xcalloc(streamer_num_programs,
	    sizeof(*streamer_programs));
	c = xcalloc(streamer_num_children, sizeof(*c));
	progress_start(&streamer_progress, streamer_num_children);
	streamer_programme.is_over = 0;
	ret = streamer_supervise_(c, path);
	progress_stop(&streamer_progress);
	xfree(c);
	streamer_handle_children_(SIG_DFL);
	streamer_forget_programs_();
	(void)close(streamer_ended[0]);
	(void)close(streamer_ended[1]);

	return (ret);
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
streamer_init(char *argv[], struct imsgbuf *worker,
    struct streamer_peer **peers)
{
	const char	*const intake = streamer_roles[STREAMER_INTAKE].option;
	int		 num;

	if (0 > child_init(argv, worker))
		return (-1);
	streamer_open_(worker);
	if (0 == strcmp(argv[1], intake) &&
	    0 > worker_take_signals(argv[3])) {
		log_error("%s: only ezstream itself uses this option",
		    argv[1]);
		imsgbuf_clear(worker);
		return (-1);
	}
	if (0 > streamer_receive_settings_(worker) ||
	    0 > cfg_msg_read_passwords() ||
	    0 > (num = streamer_receive_peers_(worker, peers))) {
		log_error("cannot read the settings");
		imsgbuf_clear(worker);
		return (-1);
	}

	return (num);
}

void
streamer_exit(struct imsgbuf *worker, struct streamer_peer *peers, int num)
{
	streamer_forget_peers_(peers, num);
	imsgbuf_clear(worker);
}
