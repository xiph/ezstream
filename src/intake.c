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

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "child.h"
#include "intake.h"
#include "intake_private.h"
#include "log.h"
#include "mdata.h"
#include "playlist.h"
#include "sender.h"
#include "streamer.h"
#include "track.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define INTAKE_MAX_ERRORS	100

#ifndef EZ_TEST_HOOKS
static const
#endif
struct intake_libc	 intake_libc = {
	clock_gettime,
	poll
};

#ifndef EZ_TEST_HOOKS
static const
#endif
struct intake_programs	 intake_programs = {
	streamer_reencode,
	streamer_reencode_end,
	streamer_metadata,
	streamer_playlist
};

/* Alone: the stream process or control has gone, so nothing matters now. */
enum intake_result {
	INTAKE_OK,
	INTAKE_FAILED,
	INTAKE_INVALID,
	INTAKE_ALONE
};

struct intake {
	struct imsgbuf	*stream;
	cfg_intake_t	 cfg;
	int		 is_stdin;
	int		 is_encoded;
	int		 is_refreshed;
	playlist_t	 playlist;
	unsigned int	 errors;

	/* As far as the stream process has told. */
	int		 is_connected;
	int		 is_open;
	int		 stdin_ended;

	/* From the choice of a track until it is over. */
	int		 has_track;
	int		 has_failed;
	int		 skip;

	int		 reread;
	int		 query;
	struct timespec  query_started;
	struct timespec  query_ended;
};

static int	intake_ms_until_(const struct timespec *);
static int	intake_until_query_(const struct intake *);
static void	intake_take_signal_(struct intake *, int);
static enum intake_result
		intake_take_signals_(struct intake *);
static int	intake_note_answer_(struct intake *, uint32_t);
static enum intake_result
		intake_receive_(struct intake *);
static enum intake_result
		intake_turn_(struct intake *, int);
static enum intake_result
		intake_wait_for_(struct intake *, const int *, int);
static mdata_t	intake_ask_(const char *);
static mdata_t	intake_mdata_(struct intake *, const char *);
static void	intake_query_(struct intake *, const char *);
static int	intake_open_(struct intake *, const char *, mdata_t *, int *);
static void	intake_describe_position_(struct intake *, char *, size_t);
static void	intake_log_track_(struct intake *, const char *, mdata_t);
static int	intake_start_(struct intake *, const char *, mdata_t, int);
static enum intake_result
		intake_follow_(struct intake *, const char *);
static enum intake_result
		intake_note_error_(struct intake *);
static enum intake_result
		intake_stream_(struct intake *, const char *, mdata_t, int);
static enum intake_result
		intake_play_(struct intake *, const char *);
static int	intake_prepare_playlist_(struct intake *);
static int	intake_reread_(struct intake *, const char *);
static enum intake_result
		intake_play_entry_(struct intake *, const char *);
static const char *
		intake_next_(struct intake *);
static enum intake_result
		intake_walk_(struct intake *);
static void	intake_wait_for_end_(struct intake *);

static int
intake_ms_until_(const struct timespec *due)
{
	struct timespec now;
	long long	ns;

	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	ns = (long long)(due->tv_sec - now.tv_sec) * 1000000000LL +
	    (due->tv_nsec - now.tv_nsec);
	if (0 >= ns)
		return (0);
	if (INT_MAX * 1000000LL < ns)
		return (INT_MAX);

	return ((int)((ns + 999999LL) / 1000000LL));
}

/* In ms, or -1 if there is no reason to ask the metadata program. */
static int
intake_until_query_(const struct intake *s)
{
	const int	interval = cfg_get_metadata_refresh_interval();
	struct timespec due;

	if (s->query)
		return (0);
	if (!s->is_refreshed || 0 > interval)
		return (-1);
	due = 0 < interval ? s->query_ended : s->query_started;
	due.tv_sec += 0 < interval ? interval : 1;

	return (intake_ms_until_(&due));
}

static void
intake_take_signal_(struct intake *s, int sig)
{
	switch (sig) {
	case SIGHUP:
		s->reread = 1;
		log_info("HUP signal received: playlist re-read scheduled");
		break;
	case SIGUSR1:
		if (!s->has_track || s->skip) {
			log_notice("USR1 signal received: no track to skip");
			break;
		}
		s->skip = 1;
		if (!s->is_stdin)
			log_notice("USR1 signal received: skipping current track");
		break;
	default:
		s->query = s->is_refreshed;
		break;
	}
}

/* An event without a signal is the end of control. */
static enum intake_result
intake_take_signals_(struct intake *s)
{
	int	sig = worker_next_signal();

	if (0 == sig)
		return (INTAKE_ALONE);
	for (; 0 != sig; sig = worker_next_signal())
		intake_take_signal_(s, sig);

	return (INTAKE_OK);
}

static int
intake_note_answer_(struct intake *s, uint32_t answer)
{
	switch (answer) {
	case SENDER_CONNECTED:
		s->is_connected = 1;
		return (0);
	case SENDER_ENDED:
		s->stdin_ended = s->is_stdin;
		break;
	case SENDER_REFUSED:
		s->has_failed = 1;
		break;
	case SENDER_LOST:
		s->is_connected = 0;
		break;
	default:
		return (-1);
	}
	s->is_open = 0;
	s->has_track = 0;

	return (0);
}

static enum intake_result
intake_receive_(struct intake *s)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(s->stream);
	if (0 == ret || (0 > ret && ECONNRESET == errno))
		return (INTAKE_ALONE);
	while (0 < ret && 1 == imsgbuf_get(s->stream, &msg)) {
		if (0 > intake_note_answer_(s, imsg_get_type(&msg)))
			ret = -1;
		imsg_free(&msg);
	}
	if (0 < ret)
		return (INTAKE_OK);
	log_error("the stream process sent an invalid message");

	return (INTAKE_INVALID);
}

/*
 * Waits until something happens, or for so many ms.  The stream process may
 * not read for as long as its server blocks it, so the channel must not block.
 */
static enum intake_result
intake_turn_(struct intake *s, int timeout)
{
	struct pollfd		fds[2];
	enum intake_result	ret;

	fds[0].fd = s->stream->fd;
	fds[0].events = POLLIN;
	if (0 < imsgbuf_queuelen(s->stream))
		fds[0].events |= POLLOUT;
	fds[1].fd = worker_signals_fd();
	fds[1].events = POLLIN;
	if (0 >= intake_libc.poll(fds, 2, timeout))
		return (INTAKE_OK);

	(void)imsgbuf_write(s->stream);
	ret = intake_receive_(s);
	if (INTAKE_OK == ret && 0 != fds[1].revents)
		ret = intake_take_signals_(s);

	return (ret);
}

static enum intake_result
intake_wait_for_(struct intake *s, const int *state, int value)
{
	enum intake_result	ret = INTAKE_OK;

	while (INTAKE_OK == ret && value != *state)
		ret = intake_turn_(s, -1);

	return (ret);
}

static mdata_t
intake_ask_(const char *filename)
{
	const char	*program = cfg_get_metadata_program();
	mdata_t 	 md = mdata_create();
	char		*line;
	int		 i, ret, status;

	mdata_set_normalize_strings(md,
	    cfg_get_metadata_normalize_strings());
	mdata_set_unknown(md, filename);
	for (i = 0; i < MDATA_NUM_REQUESTS; i++) {
		line = intake_programs.metadata(program,
		    (enum mdata_request)i, &status);
		ret = NULL == line ? -1 : mdata_set_answer(md, program,
		    (enum mdata_request)i, line, status);
		xfree(line);
		if (0 > ret) {
			mdata_destroy(&md);
			break;
		}
	}

	return (md);
}

static mdata_t
intake_mdata_(struct intake *s, const char *filename)
{
	mdata_t md;

	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &s->query_started);
	md = NULL != cfg_get_metadata_program() ? intake_ask_(filename) :
	    track_mdata(filename);
	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &s->query_ended);

	return (md);
}

static void
intake_query_(struct intake *s, const char *filename)
{
	mdata_t md;

	s->query = 0;
	log_info("running metadata program: %s", cfg_get_metadata_program());
	md = intake_mdata_(s, filename);
	if (NULL == md)
		log_warning("metadata update failed; keeping the current metadata");
	else
		sender_compose_metadata(s->stream, md);
	mdata_destroy(&md);
}

/* The stream process may still have standard input; then fd is -1. */
static int
intake_open_(struct intake *s, const char *filename, mdata_t *md, int *fd)
{
	char	*extension;

	*fd = -1;
	if (s->is_stdin) {
		if (NULL != cfg_get_metadata_program() &&
		    NULL == (*md = intake_mdata_(s, NULL)))
			return (-1);
		if (s->is_open)
			return (0);
		*fd = dup(STDIN_FILENO);
		if (0 > *fd)
			log_error("standard input: %s", strerror(errno));
		return (0 > *fd ? -1 : 0);
	}

	extension = track_ext(filename);
	if (NULL == extension)
		return (-1);
	xfree(extension);
	*md = intake_mdata_(s, filename);
	if (NULL == *md)
		return (-1);
	if (s->is_encoded)
		*fd = intake_programs.start(*md);
	else {
		*fd = open(filename, O_RDONLY);
		if (0 > *fd)
			log_error("%s: %s", filename, strerror(errno));
	}

	return (0 > *fd ? -1 : 0);
}

static void
intake_describe_position_(struct intake *s, char *buf, size_t size)
{
	char	*path;

	buf[0] = '\0';
	if (NULL == s->playlist)
		return;
	if (CFG_INTAKE_PROGRAM == cfg_intake_get_type(s->cfg)) {
		path = xstrdup(cfg_intake_get_filename(s->cfg));
		(void)snprintf(buf, size, "%s", basename(path));
		xfree(path);
	} else
		(void)snprintf(buf, size, "%4lu/%-4lu",
		    playlist_get_position(s->playlist),
		    playlist_get_num_items(s->playlist));
}

static void
intake_log_track_(struct intake *s, const char *filename, mdata_t md)
{
	char	*name;

	if (NULL == md) {
		log_notice("streaming: standard input");
		return;
	}
	name = util_utf82char(NULL != mdata_get_songinfo(md) ?
	    mdata_get_songinfo(md) : mdata_get_name(md));
	log_notice("streaming: %s (%s)", name,
	    s->is_stdin ? "stdin" : filename);
	xfree(name);
}

static int
intake_start_(struct intake *s, const char *filename, mdata_t md, int fd)
{
	char	position[PATH_MAX];

	intake_describe_position_(s, position, sizeof(position));
	if (0 > sender_compose_track(s->stream, fd, position, md)) {
		(void)close(fd);
		return (-1);
	}
	s->is_open = 1;
	intake_log_track_(s, filename, md);

	return (0);
}

/* Standard input goes on after a skip, and the next track goes on with it. */
static enum intake_result
intake_follow_(struct intake *s, const char *filename)
{
	enum intake_result	ret;

	while (s->has_track && !s->skip) {
		ret = intake_turn_(s, intake_until_query_(s));
		if (INTAKE_OK != ret)
			return (ret);
		if (s->has_track && !s->skip && 0 == intake_until_query_(s))
			intake_query_(s, filename);
	}
	if (s->is_stdin)
		return (INTAKE_OK);
	if (s->is_open)
		child_compose(s->stream, SENDER_SKIP, 0, -1, NULL, 0);

	return (intake_wait_for_(s, &s->is_open, 0));
}

static enum intake_result
intake_note_error_(struct intake *s)
{
	s->has_track = 0;
	if (INTAKE_MAX_ERRORS >= ++s->errors)
		return (INTAKE_OK);
	log_error("too many errors; giving up");

	return (INTAKE_FAILED);
}

static enum intake_result
intake_stream_(struct intake *s, const char *filename, mdata_t md, int fd)
{
	enum intake_result	ret;

	ret = intake_turn_(s, 0);
	if (INTAKE_OK != ret || s->skip || s->stdin_ended) {
		if (0 <= fd)
			(void)close(fd);
		return (ret);
	}
	if (0 > intake_start_(s, filename, md, fd)) {
		s->has_failed = 1;
		return (INTAKE_OK);
	}

	return (intake_follow_(s, filename));
}

static enum intake_result
intake_play_(struct intake *s, const char *filename)
{
	mdata_t 		md = NULL;
	enum intake_result	ret;
	int			fd;

	/* What has been waiting is not about this track. */
	ret = intake_turn_(s, 0);
	if (INTAKE_OK != ret)
		return (ret);
	s->has_track = 1;
	s->skip = 0;
	s->has_failed = 0;
	if (0 > intake_open_(s, filename, &md, &fd)) {
		mdata_destroy(&md);
		return (intake_note_error_(s));
	}
	ret = intake_stream_(s, filename, md, fd);
	mdata_destroy(&md);
	if (INTAKE_OK != ret)
		return (ret);

	if (s->is_encoded)
		intake_programs.end();
	if (s->has_failed)
		return (intake_note_error_(s));
	s->errors = 0;

	return (intake_wait_for_(s, &s->is_connected, 1));
}

static int
intake_prepare_playlist_(struct intake *s)
{
	const char	*filename = cfg_intake_get_filename(s->cfg);

	if (NULL != s->playlist)
		playlist_rewind(s->playlist);
	else if (CFG_INTAKE_PROGRAM == cfg_intake_get_type(s->cfg))
		s->playlist = playlist_program(filename);
	else {
		s->playlist = playlist_read(filename);
		if (NULL == s->playlist)
			return (-1);
		if (0 == playlist_get_num_items(s->playlist))
			log_warning("%s: playlist empty", filename);
	}
	if (cfg_intake_get_shuffle(s->cfg))
		playlist_shuffle(s->playlist);

	return (0);
}

static int
intake_reread_(struct intake *s, const char *previous)
{
	s->reread = 0;
	if (CFG_INTAKE_PROGRAM == cfg_intake_get_type(s->cfg))
		return (0);

	log_notice("rereading playlist");
	if (!playlist_reread(&s->playlist))
		return (-1);
	if (cfg_intake_get_shuffle(s->cfg))
		playlist_shuffle(s->playlist);
	else if (playlist_goto_entry(s->playlist, previous))
		playlist_skip_next(s->playlist);
	else
		log_notice("%s: no longer in playlist; starting from the top",
		    previous);

	return (0);
}

static enum intake_result
intake_play_entry_(struct intake *s, const char *entry)
{
	char			*path;
	enum intake_result	 ret;

	path = playlist_entry_path(s->playlist, entry,
	    cfg_intake_get_rel_to_list(s->cfg));
	ret = intake_play_(s, path);
	xfree(path);
	if (INTAKE_OK == ret && s->reread && 0 > intake_reread_(s, entry))
		return (INTAKE_FAILED);

	return (ret);
}

static const char *
intake_next_(struct intake *s)
{
	const char	*next = NULL;
	char		*line;
	int		 status;

	if (CFG_INTAKE_PROGRAM != cfg_intake_get_type(s->cfg))
		return (playlist_get_next(s->playlist));
	line = intake_programs.playlist(cfg_intake_get_filename(s->cfg),
	    &status);
	if (NULL != line)
		next = playlist_take_answer(s->playlist, line, status);
	xfree(line);

	return (next);
}

static enum intake_result
intake_walk_(struct intake *s)
{
	const char		*next;
	char			*entry;
	int			 has_entry = 0;
	enum intake_result	 ret;

	if (0 > intake_prepare_playlist_(s))
		return (INTAKE_FAILED);
	while (NULL != (next = intake_next_(s))) {
		has_entry = 1;
		entry = xstrdup(next);
		ret = intake_play_entry_(s, entry);
		xfree(entry);
		if (INTAKE_OK != ret)
			return (ret);
	}
	if (has_entry)
		return (INTAKE_OK);
	log_error("%s: nothing to stream; giving up",
	    cfg_intake_get_filename(s->cfg));

	return (INTAKE_FAILED);
}

/*
 * The worker kills the stream process as soon as this one ends with an error.
 * It has no track, so it disconnects at once if the channel ends before.
 */
static void
intake_wait_for_end_(struct intake *s)
{
	(void)shutdown(s->stream->fd, SHUT_WR);
	while (INTAKE_OK == intake_turn_(s, -1))
		;
}

int
intake_run(struct imsgbuf *stream)
{
	const cfg_stream_t	 cfg_stream = cfg_stream_list_get(
				     cfg_get_streams(), CFG_DEFAULT);
	const char		*name = cfg_stream_get_intake(cfg_stream);
	struct intake		*s = xcalloc(1UL, sizeof(*s));
	enum intake_result	 ret;

	s->stream = stream;
	s->cfg = cfg_intake_list_get(cfg_get_intakes(),
	    NULL != name ? name : CFG_DEFAULT);
	s->is_stdin = cfg_intake_reads_stdin(s->cfg);
	s->is_encoded = NULL != cfg_stream_get_encoder(cfg_stream);
	s->is_refreshed = NULL != cfg_get_metadata_program() &&
	    !cfg_get_metadata_no_updates();
	(void)fcntl(stream->fd, F_SETFL, O_NONBLOCK);

	ret = intake_wait_for_(s, &s->is_connected, 1);
	while (INTAKE_OK == ret && !s->stdin_ended) {
		if (cfg_intake_reads_playlist(s->cfg))
			ret = intake_walk_(s);
		else
			ret = intake_play_(s,
			    cfg_intake_get_filename(s->cfg));
		if (cfg_intake_get_stream_once(s->cfg))
			break;
	}
	if (INTAKE_FAILED == ret && !s->is_open)
		intake_wait_for_end_(s);
	playlist_free(&s->playlist);
	xfree(s);

	return (INTAKE_FAILED == ret || INTAKE_INVALID == ret);
}
