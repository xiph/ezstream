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
#define STREAMER_VARIABLE	"EZSTREAM_INTAKE"

extern char	**environ;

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

struct streamer_programme {
	cfg_intake_t		 intake;
	int			 is_live;
	const char *const	*streams;
	cfg_encoder_t		*encoders;
	size_t			 num_streams;
	struct child		*children;
	size_t			 num_children;
	int			 signals_fd;
	pid_t			*programs;
	size_t			 num_programs;
	char			**environment;
	int			 reads_tags;
	pid_t			*let_go;
	size_t			 num_let_go;
	struct progress 	 progress;
	int			 is_over;
	int			 has_failed;
	struct timespec 	 over_since;
	int			 is_due;
	struct pollfd		*fds;
	size_t			 num_left;
};

struct streamer_worker {
	struct streamer_programme	*programmes;
	size_t				 num;
	struct pollfd			*fds;
	size_t				 num_fds;
	struct pollfd			*control;
	struct pollfd			*ended;
};

static const char	*streamer_path;
static int		 streamer_ended[2];

static void	streamer_child_ended_(int);
static void	streamer_handle_children_(void (*)(int));
static void	streamer_find_intake_(struct streamer_programme *);
static const char *
		streamer_intake_name_(const struct streamer_programme *);
static void	streamer_find_encoders_(struct streamer_programme *);
static void	streamer_prepare_(struct streamer_programme *,
		    const struct programme *);
static void	streamer_forget_(struct streamer_programme *);
static size_t	streamer_num_reencoded_(const struct streamer_programme *);
static size_t	streamer_num_files_(const struct streamer_worker *);
static int	streamer_check_files_(const struct streamer_worker *);
static void	streamer_open_(struct imsgbuf *);
static int	streamer_start_child_(struct streamer_programme *, size_t,
		    const char *const [], int);
static int	streamer_start_intake_(struct streamer_programme *);
static int	streamer_start_(struct streamer_programme *);
static void	streamer_kill_(struct streamer_programme *);
static void	streamer_send_settings_(struct streamer_programme *);
static void	streamer_forget_password_(cfg_stream_t, void *);
static int	streamer_introduce_(struct streamer_programme *);
static int	streamer_drop_stdin_(void);
static int	streamer_start_all_(struct streamer_worker *);
static int	streamer_encodes_(const struct streamer_programme *,
		    struct imsg *);
static int	streamer_build_codec_(const struct streamer_programme *,
		    struct imsg *, char **);
static int	streamer_build_metadata_(struct imsg *, char **);
static int	streamer_build_playlist_(const struct streamer_programme *,
		    char **);
static int	streamer_copy_filename_(struct imsg *, char **);
static int	streamer_build_(const struct streamer_programme *,
		    struct imsg *, char **);
static size_t	streamer_number_(struct imsg *);
static int	streamer_needs_input_(const struct streamer_programme *,
		    struct imsg *);
static int	streamer_input_(const struct streamer_programme *,
		    struct imsg *);
static void	streamer_start_program_(struct streamer_programme *, size_t,
		    const char *, int);
static void	streamer_let_go_(struct streamer_programme *, size_t);
static int	streamer_answer_(struct streamer_programme *, struct imsg *);
static int	streamer_note_finish_(struct streamer_programme *, size_t,
		    struct imsg *);
static int	streamer_obey_(struct streamer_programme *, size_t,
		    struct imsg *);
static int	streamer_read_(struct streamer_programme *, size_t);
static void	streamer_log_fault_(const struct streamer_programme *, size_t,
		    const char *);
static int	streamer_end_child_(struct streamer_programme *, size_t, int);
static void	streamer_pass_signal_on_(const struct streamer_worker *);
static void	streamer_collect_(struct streamer_programme *);
static void	streamer_collect_all_(struct streamer_worker *);
static int	streamer_ms_left_(const struct streamer_programme *);
static int	streamer_sooner_(int, int);
static int	streamer_timeout_(const struct streamer_worker *);
static void	streamer_give_up_(struct streamer_programme *);
static void	streamer_end_late_(struct streamer_worker *);
static int	streamer_is_running_(const struct streamer_worker *);
static int	streamer_has_failed_(const struct streamer_worker *);
static int	streamer_receive_(struct streamer_programme *);
static void	streamer_check_progress_(struct streamer_worker *);
static int	streamer_react_(struct streamer_worker *);
static int	streamer_wait_(struct streamer_worker *);
static void	streamer_open_all_(struct streamer_worker *);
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
streamer_find_intake_(struct streamer_programme *p)
{
	const cfg_stream_t	 s = cfg_stream_list_find(cfg_get_streams(),
				    p->streams[0]);
	const char		*name = NULL != s ? cfg_stream_get_intake(s) :
				    NULL;

	p->intake = cfg_intake_list_find(cfg_get_intakes(),
	    NULL != name ? name : CFG_DEFAULT);
	p->is_live = NULL != s && cfg_is_live(s);
}

static const char *
streamer_intake_name_(const struct streamer_programme *p)
{
	return (NULL != p->intake ? cfg_intake_get_name(p->intake) :
	    CFG_DEFAULT);
}

static void
streamer_find_encoders_(struct streamer_programme *p)
{
	cfg_stream_t	 s;
	const char	*name;
	size_t		 i;

	p->encoders = xcalloc(p->num_streams, sizeof(*p->encoders));
	for (i = 0; i < p->num_streams; i++) {
		s = cfg_stream_list_find(cfg_get_streams(), p->streams[i]);
		name = NULL != s ? cfg_stream_get_encoder(s) : NULL;
		if (NULL != name)
			p->encoders[i] = cfg_encoder_list_find(
			    cfg_get_encoders(), name);
	}
}

static void
streamer_prepare_(struct streamer_programme *p, const struct programme *named)
{
	const size_t	num = named->num_streams;

	p->streams = named->streams;
	p->num_streams = num;
	streamer_find_intake_(p);
	streamer_find_encoders_(p);
	p->num_children = STREAMER_STREAM + num;
	p->children = xcalloc(p->num_children, sizeof(*p->children));
	p->signals_fd = -1;
	p->num_programs = STREAMER_ENCODER + num;
	p->programs = xcalloc(p->num_programs, sizeof(*p->programs));
	p->environment = process_environment_create(STREAMER_VARIABLE,
	    streamer_intake_name_(p));
	progress_start(&p->progress, p->num_children);
}

static void
streamer_forget_(struct streamer_programme *p)
{
	progress_stop(&p->progress);
	if (0 <= p->signals_fd)
		(void)close(p->signals_fd);
	xfree(p->children);
	xfree(p->encoders);
	xfree(p->programs);
	process_environment_destroy(p->environment);
	xfree(p->let_go);
}

static size_t
streamer_num_reencoded_(const struct streamer_programme *p)
{
	size_t	i, num = 0;

	for (i = 0; i < p->num_streams; i++) {
		if (NULL != p->encoders[i] &&
		    !cfg_encoder_reads_files(p->encoders[i]))
			num++;
	}

	return (num);
}

static size_t
streamer_num_files_(const struct streamer_worker *w)
{
	const cfg_stream_list_t		 streams = cfg_get_streams();
	const size_t			 num_passwords =
					     cfg_stream_list_nentries(streams);
	const size_t			 num_open = num_passwords +
					     STREAMER_PIPE_ENDS;
	const size_t			 num_signals = 1;
	const size_t			 num_inputs = 1;
	const struct streamer_programme	*p;
	size_t				 num_channels = 1, playing, most, i;

	for (i = 0; i < w->num; i++)
		num_channels += w->programmes[i].num_children + num_signals;
	most = num_open + num_channels + STREAMER_PIPE_ENDS + num_inputs;
	for (i = 0; i < w->num; i++) {
		p = &w->programmes[i];
		playing = intake_max_own_files(p->num_streams,
		    streamer_num_reencoded_(p));
		if (most < playing)
			most = playing;
	}

	return (most - num_open);
}

static int
streamer_check_files_(const struct streamer_worker *w)
{
	const size_t	num = streamer_num_files_(w);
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

static int
streamer_start_child_(struct streamer_programme *p, size_t number,
    const char *const args[], int in)
{
	const enum streamer_role	 role = STREAMER_INTAKE == number ?
					     STREAMER_INTAKE : STREAMER_STREAM;
	struct child			*const c = &p->children[number];

	if (0 > child_start(c, streamer_path, streamer_roles[role].name,
	    streamer_roles[role].option, args, in))
		return (-1);
	p->fds[number].fd = c->channel.fd;
	p->num_left++;

	return (0);
}

static int
streamer_start_intake_(struct streamer_programme *p)
{
	char		signals[16];
	const char	*const args[] = {
		signals, cfg_get_program_config_file(), NULL
	};
	int		fds[2], ret;

	if (0 > worker_pipe(fds)) {
		log_syserr(ERROR, errno, "pipe");
		return (-1);
	}
	p->signals_fd = fds[1];
	(void)snprintf(signals, sizeof(signals), "%d", fds[0]);
	ret = streamer_start_child_(p, STREAMER_INTAKE, args, STDIN_FILENO);
	(void)close(fds[0]);

	return (ret);
}

static int
streamer_start_(struct streamer_programme *p)
{
	size_t	i;
	int	ret = streamer_start_intake_(p);

	for (i = STREAMER_STREAM; i < p->num_children && 0 == ret; i++)
		ret = streamer_start_child_(p, i, NULL, PROCESS_NO_INPUT);

	return (ret);
}

static void
streamer_kill_(struct streamer_programme *p)
{
	size_t	i;

	for (i = 0; i < p->num_children; i++) {
		if (0 > p->fds[i].fd)
			continue;
		child_kill(&p->children[i]);
		p->fds[i].fd = -1;
		p->num_left--;
	}
}

static void
streamer_send_settings_(struct streamer_programme *p)
{
	struct child	*const c = p->children;
	size_t		 i;

	for (i = 0; i < p->num_children; i++) {
		streamer_open_(&c[i].channel);
		cfg_msg_compose_program(&c[i].channel);
		if (STREAMER_INTAKE == i) {
			cfg_msg_compose_intake(&c[i].channel, p->streams,
			    p->num_streams);
			continue;
		}
		cfg_msg_compose_stream(&c[i].channel,
		    p->streams[i - STREAMER_STREAM]);
		cfg_set_program_rtstatus_output(0, NULL);
	}
}

static void
streamer_forget_password_(cfg_stream_t s, void *unused)
{
	(void)unused;
	cfg_stream_set_password_fd(s, -1);
}

static int
streamer_introduce_(struct streamer_programme *p)
{
	const size_t	 num = p->num_streams;
	struct child	*const c = p->children;
	size_t		 i;
	int		 pair[2];

	for (i = 0; i < num; i++) {
		if (0 > process_channel(pair)) {
			log_syserr(ERROR, errno, "socketpair");
			return (-1);
		}
		child_send(&c[STREAMER_INTAKE].channel, STREAMER_PEER,
		    (uint32_t)num, pair[0], p->streams[i],
		    strlen(p->streams[i]) + 1);
		child_send(&c[STREAMER_STREAM + i].channel, STREAMER_PEER, 1,
		    pair[1], p->streams[i],
		    strlen(p->streams[i]) + 1);
	}

	return (0);
}

static int
streamer_drop_stdin_(void)
{
	const int	null = util_open_null();

	if (0 > null) {
		log_syserr(ERROR, errno, "/dev/null");
		return (-1);
	}
	(void)dup2(null, STDIN_FILENO);
	(void)close(null);

	return (0);
}

static int
streamer_start_all_(struct streamer_worker *w)
{
	size_t	i;
	int	ret = 0;

	for (i = 0; i < w->num && 0 == ret; i++)
		ret = streamer_start_(&w->programmes[i]);
	if (0 > ret || 0 > streamer_drop_stdin_())
		return (-1);
	for (i = 0; i < w->num; i++)
		streamer_send_settings_(&w->programmes[i]);
	cfg_stream_list_foreach(cfg_get_streams(), streamer_forget_password_,
	    NULL);
	for (i = 0; i < w->num && 0 == ret; i++)
		ret = streamer_introduce_(&w->programmes[i]);

	return (ret);
}

static int
streamer_encodes_(const struct streamer_programme *p, struct imsg *msg)
{
	const int	is_decoder = STREAMER_DECODE == imsg_get_type(msg);
	cfg_encoder_t	e;
	size_t		i;

	for (i = 0; i < p->num_streams; i++) {
		e = p->encoders[i];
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
streamer_build_codec_(const struct streamer_programme *p, struct imsg *msg,
    char **command)
{
	struct ibuf	 data;
	mdata_t 	 md;
	const char	*filename;
	char		*extension = NULL;

	if (!streamer_encodes_(p, msg) || 0 > imsg_get_ibuf(msg, &data))
		return (-1);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	if (NULL == md)
		return (-1);
	filename = mdata_get_filename(md);
	if (p->is_live == (NULL != filename)) {
		mdata_destroy(&md);
		return (-1);
	}

	if (NULL != filename)
		extension = track_ext(filename);
	if (NULL != extension || NULL == filename)
		*command = STREAMER_DECODE == imsg_get_type(msg) ?
		    reencode_build_decoder(extension, filename,
		    p->encoders, p->num_streams, md) :
		    reencode_build_encoder(extension, filename,
		    p->encoders[imsg_get_id(msg)], md);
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
streamer_build_playlist_(const struct streamer_programme *p, char **command)
{
	const cfg_intake_t	i = p->intake;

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
streamer_build_(const struct streamer_programme *p, struct imsg *msg,
    char **command)
{
	switch (imsg_get_type(msg)) {
	case STREAMER_DECODE:
	case STREAMER_ENCODE:
		return (streamer_build_codec_(p, msg, command));
	case STREAMER_METADATA:
		return (streamer_build_metadata_(msg, command));
	case STREAMER_PLAYLIST:
		return (streamer_build_playlist_(p, command));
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
streamer_needs_input_(const struct streamer_programme *p, struct imsg *msg)
{
	if (STREAMER_DECODE == imsg_get_type(msg))
		return (p->is_live);

	return (STREAMER_ENCODE == imsg_get_type(msg) &&
	    !cfg_encoder_reads_files(p->encoders[imsg_get_id(msg)]));
}

static int
streamer_input_(const struct streamer_programme *p, struct imsg *msg)
{
	const int	fd = imsg_get_fd(msg);

	if (0 <= fd) {
		(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
		return (fd);
	}
	if (streamer_needs_input_(p, msg)) {
		errno = EMFILE;
		return (-1);
	}

	return (STDIN_FILENO);
}

static void
streamer_start_program_(struct streamer_programme *p, size_t number,
    const char *command, int in)
{
	struct imsgbuf	*const channel = &p->children[STREAMER_INTAKE].channel;
	const size_t	 len = strlen(command) + 1;
	int		 output;

	if (STREAMER_QUERY == number && p->reads_tags)
		output = tags_start(streamer_path, command,
		    &p->programs[number]);
	else
		output = process_start_shell(command, in,
		    STREAMER_QUERY != number && cfg_get_program_quiet_stderr(),
		    STREAMER_QUERY == number ? p->environment : environ,
		    &p->programs[number]);
	if (0 > output)
		child_send(channel, STREAMER_FAILED, (uint32_t)errno, -1,
		    command, len);
	else
		child_send(channel, STREAMER_STARTED, 0, output, command, len);
}

/* The intake process doesn't wait for the last one any more. */
static void
streamer_let_go_(struct streamer_programme *p, size_t number)
{
	if (0 == p->programs[number])
		return;
	if (STREAMER_QUERY == number && p->reads_tags)
		(void)streamer_libc.kill(p->programs[number], SIGKILL);
	p->let_go = xreallocarray(p->let_go, p->num_let_go + 1,
	    sizeof(*p->let_go));
	p->let_go[p->num_let_go++] = p->programs[number];
	p->programs[number] = 0;
}

static int
streamer_answer_(struct streamer_programme *p, struct imsg *msg)
{
	struct imsgbuf	*const channel = &p->children[STREAMER_INTAKE].channel;
	char		*command = NULL;
	size_t		 number;
	int		 in;

	if (0 > streamer_build_(p, msg, &command))
		return (-1);
	number = streamer_number_(msg);
	streamer_let_go_(p, number);
	if (STREAMER_QUERY == number)
		p->reads_tags = STREAMER_TAGS == imsg_get_type(msg);
	if (NULL == command)
		child_send(channel, STREAMER_REFUSED, 0, -1, NULL, 0);
	else {
		in = streamer_input_(p, msg);
		if (0 > in)
			child_send(channel, STREAMER_FAILED, (uint32_t)errno,
			    -1, command, strlen(command) + 1);
		else
			streamer_start_program_(p, number, command, in);
		if (STDIN_FILENO < in)
			(void)close(in);
	}
	xfree(command);

	return (1);
}

static int
streamer_note_finish_(struct streamer_programme *p, size_t who,
    struct imsg *msg)
{
	if (0 != imsg_get_id(msg))
		p->has_failed = 1;
	if (STREAMER_INTAKE != who)
		return (1);
	p->is_over = 1;
	(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC, &p->over_since);

	return (1);
}

static int
streamer_obey_(struct streamer_programme *p, size_t who, struct imsg *msg)
{
	if (STREAMER_WAITS == imsg_get_type(msg) ||
	    STREAMER_MEANWHILE == imsg_get_type(msg))
		return (progress_receive(&p->progress, who, msg));
	if (STREAMER_FINISHED == imsg_get_type(msg))
		return (streamer_note_finish_(p, who, msg));
	if (STREAMER_INTAKE != who)
		return (-1);
	if (STREAMER_LET_GO == imsg_get_type(msg)) {
		streamer_let_go_(p, STREAMER_QUERY);
		return (1);
	}

	return (streamer_answer_(p, msg));
}

static int
streamer_read_(struct streamer_programme *p, size_t who)
{
	struct imsgbuf	*const channel = &p->children[who].channel;
	struct imsg	 msg;
	int		 ret;

	ret = imsgbuf_read(channel);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(channel, &msg)) {
		ret = streamer_obey_(p, who, &msg);
		imsg_free(&msg);
	}

	return (ret);
}

static void
streamer_pass_signal_on_(const struct streamer_worker *w)
{
	const int	sig = worker_next_signal();
	size_t		i;

	for (i = 0; 0 != sig && i < w->num; i++) {
		if (0 > worker_send_signal(w->programmes[i].signals_fd, sig) &&
		    EAGAIN == errno)
			log_warning("signal %d lost: the intake process does not respond",
			    sig);
	}
}

static void
streamer_collect_(struct streamer_programme *p)
{
	size_t	i;
	int	status;

	for (i = 0; i < p->num_programs; i++) {
		if (0 == p->programs[i] || p->programs[i] !=
		    waitpid(p->programs[i], &status, WNOHANG))
			continue;
		p->programs[i] = 0;
		if (0 <= p->fds[STREAMER_INTAKE].fd)
			child_send(&p->children[STREAMER_INTAKE].channel,
			    STREAMER_ENDED, (uint32_t)i, -1, &status,
			    sizeof(status));
	}
	i = 0;
	while (i < p->num_let_go) {
		if (p->let_go[i] == waitpid(p->let_go[i], NULL, WNOHANG))
			p->let_go[i] = p->let_go[--p->num_let_go];
		else
			i++;
	}
}

static void
streamer_collect_all_(struct streamer_worker *w)
{
	char	buf[64];
	size_t	i;
	ssize_t n;

	n = read(streamer_ended[0], buf, sizeof(buf));
	(void)n;
	for (i = 0; i < w->num; i++)
		streamer_collect_(&w->programmes[i]);
}

static void
streamer_log_fault_(const struct streamer_programme *p, size_t who,
    const char *fault)
{
	const int	 is_intake = STREAMER_INTAKE == who;
	char		*input = progress_last_input(&p->progress, who);

	log_error("%s: %s: process %s%s%s", is_intake ? "intake" : "stream",
	    is_intake ? streamer_intake_name_(p) :
	    p->streams[who - STREAMER_STREAM], fault,
	    NULL != input ? "; last input: " : "", NULL != input ? input : "");
	xfree(input);
}

static int
streamer_end_child_(struct streamer_programme *p, size_t who, int is_valid)
{
	struct child	*const c = &p->children[who];
	char		 fault[32];
	int		 status;

	if (!is_valid) {
		child_kill(c);
		streamer_log_fault_(p, who, "sent an invalid message");
		return (1);
	}
	status = child_end(c);
	if (0 <= status)
		return (status);
	(void)snprintf(fault, sizeof(fault), "ended by signal %d", -status);
	streamer_log_fault_(p, who, fault);

	return (1);
}

static int
streamer_ms_left_(const struct streamer_programme *p)
{
	const struct timespec	*const since = &p->over_since;
	struct timespec 	 now;
	long long		 ms;

	if (!p->is_over)
		return (-1);
	(void)streamer_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	ms = (long long)(now.tv_sec - since->tv_sec) * 1000 +
	    (now.tv_nsec - since->tv_nsec) / 1000000;

	return (STREAMER_LAG_S * 1000 > ms ?
	    (int)(STREAMER_LAG_S * 1000 - ms) : 0);
}

static int
streamer_sooner_(int a, int b)
{
	return (0 > a || (0 <= b && b < a) ? b : a);
}

static int
streamer_timeout_(const struct streamer_worker *w)
{
	const struct streamer_programme	*p;
	size_t				 i;
	int				 timeout = -1;

	for (i = 0; i < w->num; i++) {
		p = &w->programmes[i];
		if (0 == p->num_left)
			continue;
		timeout = streamer_sooner_(timeout, streamer_ms_left_(p));
		timeout = streamer_sooner_(timeout,
		    progress_timeout(&p->progress));
	}

	return (timeout);
}

static void
streamer_give_up_(struct streamer_programme *p)
{
	size_t	i;

	for (i = 0; i < p->num_streams; i++) {
		if (0 <= p->fds[STREAMER_STREAM + i].fd)
			log_warning("stream: %s: not done after %d seconds; ending without it",
			    p->streams[i], STREAMER_LAG_S);
	}
	streamer_kill_(p);
}

/*
 * After SIGSTOP and SIGCONT, there may be unread messages although the time is
 * up.
 */
static void
streamer_end_late_(struct streamer_worker *w)
{
	struct streamer_programme	*p;
	size_t				 i;

	for (i = 0; i < w->num; i++) {
		p = &w->programmes[i];
		if (p->is_due)
			streamer_give_up_(p);
		p->is_due = 0 == streamer_ms_left_(p);
	}
}

static int
streamer_is_running_(const struct streamer_worker *w)
{
	size_t	i;

	for (i = 0; i < w->num; i++) {
		if (0 < w->programmes[i].num_left)
			return (1);
	}

	return (0);
}

static int
streamer_has_failed_(const struct streamer_worker *w)
{
	size_t	i;

	for (i = 0; i < w->num; i++) {
		if (w->programmes[i].has_failed)
			return (1);
	}

	return (0);
}

/*
 * A process exits with 0 if it loses its peer or gives up, so the first other
 * status is the cause.
 */
static int
streamer_receive_(struct streamer_programme *p)
{
	size_t	i;
	int	ret, status = 0;

	for (i = 0; i < p->num_children && 0 == status; i++) {
		if (0 == p->fds[i].revents)
			continue;
		ret = streamer_read_(p, i);
		if (0 < ret)
			continue;
		progress_note_end(&p->progress, i);
		status = streamer_end_child_(p, i, 0 == ret);
		p->fds[i].fd = -1;
		p->num_left--;
	}

	return (status);
}

static void
streamer_check_progress_(struct streamer_worker *w)
{
	size_t	i;

	for (i = 0; i < w->num; i++) {
		if (0 < w->programmes[i].num_left)
			progress_check(&w->programmes[i].progress);
	}
}

static int
streamer_react_(struct streamer_worker *w)
{
	size_t	i;
	int	status = 0;

	if (w->control->revents & POLLHUP)
		(void)streamer_libc.kill(0, SIGKILL);
	if (0 != w->control->revents)
		streamer_pass_signal_on_(w);
	if (0 != w->ended->revents)
		streamer_collect_all_(w);
	for (i = 0; i < w->num && 0 == status; i++)
		status = streamer_receive_(&w->programmes[i]);

	return (status);
}

static int
streamer_wait_(struct streamer_worker *w)
{
	int	ret, status = 0;

	while (0 == status && streamer_is_running_(w)) {
		ret = streamer_libc.poll(w->fds, (nfds_t)w->num_fds,
		    streamer_timeout_(w));
		if (0 > util_check_poll(ret))
			return (1);
		if (0 == ret)
			streamer_check_progress_(w);
		if (0 < ret)
			status = streamer_react_(w);
		if (0 == status)
			streamer_end_late_(w);
	}

	return (0 == status ? streamer_has_failed_(w) : status);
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

static void
streamer_open_all_(struct streamer_worker *w)
{
	size_t	i, n, num = 0;

	for (i = 0; i < w->num; i++)
		num += w->programmes[i].num_children;
	w->num_fds = num + 2;
	w->fds = xcalloc(w->num_fds, sizeof(*w->fds));
	for (n = 0; n < num; n++) {
		w->fds[n].fd = -1;
		w->fds[n].events = POLLIN;
	}
	w->control = &w->fds[num];
	w->control->fd = worker_signals_fd();
	/* Needed on macOS, which reports only what it is asked for. */
	w->control->events = POLLIN | POLLHUP;
	w->ended = &w->fds[num + 1];
	w->ended->fd = streamer_ended[0];
	w->ended->events = POLLIN;
	num = 0;
	for (i = 0; i < w->num; i++) {
		w->programmes[i].fds = &w->fds[num];
		num += w->programmes[i].num_children;
	}
}

int
streamer_run(const char *path, const struct programme programmes[], size_t num)
{
	struct streamer_worker	w;
	size_t			i;
	int			ret = 1;

	if (0 > worker_pipe(streamer_ended)) {
		log_syserr(ERROR, errno, "pipe");
		return (1);
	}
	(void)fcntl(streamer_ended[0], F_SETFD, FD_CLOEXEC);
	streamer_handle_children_(streamer_child_ended_);
	streamer_path = path;
	w.num = num;
	w.programmes = xcalloc(num, sizeof(*w.programmes));
	for (i = 0; i < num; i++)
		streamer_prepare_(&w.programmes[i], &programmes[i]);
	streamer_open_all_(&w);
	if (0 == streamer_check_files_(&w) && 0 == streamer_start_all_(&w))
		ret = streamer_wait_(&w);
	for (i = 0; i < num; i++)
		streamer_kill_(&w.programmes[i]);
	streamer_handle_children_(SIG_DFL);
	for (i = 0; i < num; i++)
		streamer_forget_(&w.programmes[i]);
	xfree(w.programmes);
	xfree(w.fds);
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
