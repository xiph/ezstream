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

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>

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
#include "program.h"
#include "progress.h"
#include "rate.h"
#include "relay.h"
#include "sender.h"
#include "streamer.h"
#include "track.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define INTAKE_MAX_ERRORS	100
#define INTAKE_QUICK_ERRORS	2
#define INTAKE_AT_ONCE_MS	1000
#define INTAKE_PATIENCE_S	2
#define INTAKE_ASK_MS		100
#define INTAKE_SYNC_MS		500
#define INTAKE_LEAD_MS		10000
#define INTAKE_NEED_MS		1000
#define INTAKE_PAUSE_MS		8000

/* By default, Icecast drops a source that is silent for 10 s. */
#define INTAKE_SILENCE_MS	9000
#define INTAKE_FAILING_MS	10000

/* 8 channels, 32 bit, 192 kHz: anything above must be video. */
#define INTAKE_RATE_MAX		(8 * 4 * 192000)

#define INTAKE_NUM_FDS(num)	((num) + 4 + (num))

#ifndef EZ_TEST_HOOKS
static const
#endif
struct intake_libc	 intake_libc = {
	clock_gettime,
	poll,
	pipe
};

enum intake_result {
	INTAKE_OK,
	INTAKE_FAILED,
	INTAKE_INVALID,
	INTAKE_PEER_GONE
};

enum intake_who {
	INTAKE_PLAYED_ALL,
	INTAKE_DECODED_ALL,
	INTAKE_JOINED_LATE
};

#define INTAKE_END_UNKNOWN	0
#define INTAKE_END_PENDING	(-1)

struct intake_stream_track {
	int		 fd;
	int		 encoder_input;
	int		 needs_raw_audio;
	int		 encoder_failed;
	int		 has_no_encoder;

	int		 relay_end;
	int		 is_joining;
	int		 has_joined;
	int		 has_logged_why;

	int		 was_lost;
	int		 has_played_all;
	long long	 ends_at;
};

struct intake_stream {
	const char	*name;
	struct imsgbuf	*channel;
	int		 num_refused;
	cfg_encoder_t	 encoder;

	int		 is_connected;
	int		 has_gone;

	int		 has_track;
	int		 is_waited_for;
	int		 is_skipped;
	long long	 asked_at;
	long long	 encoder_late_since;
	int		 needs_title;

	long long	 away_since;
	long long	 may_join_at;
	int		 has_begun;
	long long	 failed_since;

	struct intake_stream_track	 track;
};

struct intake_track {
	int		 is_playing;
	int		 has_started;
	int		 has_failed;
	int		 is_skipped;
	int		 is_cut;
	int		 has_ended_at_once;

	long long	 began_at;
	long long	 start;
	long long	 stream_waits_since;
	long long	 lead_ms;

	const char	*entry;
	const char	*next_entry;
	int		 must_look_ahead;
	int		 has_looked_ahead;

	mdata_t 	 md;
	int		 has_new_title;
};

struct intake {
	struct intake_stream	*streams;
	size_t		 num_streams;
	struct pollfd	*fds;
	int		*relay_inputs;
	int		 is_ending;
	struct programs  programs;
	struct relay	 relay;
	cfg_intake_t	 cfg;
	int		 copies_stdin;
	int		 is_live;
	int		 is_refreshed;
	playlist_t	 playlist;
	unsigned int	 errors;
	int		 num_refused;

	int		 stdin_ended;

	struct intake_track	 track;
	long long	 next_start;
	long long	 last_question_at;
	struct rate	 rate;

	int		 reread;
	mdata_t 	 newest_title;
	int		 query;
	struct timespec  query_started;
	struct timespec  query_ended;
};

static long long
		intake_now_(void);
static int	intake_ms_until_(const struct timespec *);
static int	intake_ms_until_query_(const struct intake *);
static int	intake_gets_raw_audio_(const struct intake_stream *);
static int	intake_encoder_ended_early_(const struct intake_stream *);
static int	intake_leaves_late_out_(const struct intake *);
static int	intake_is_left_out_(const struct intake_stream *);
static int	intake_can_play_(const struct intake_stream *);
static int	intake_may_connect_(const struct intake_stream *);
static int	intake_has_stream_(const struct intake *);
static void	intake_skip_(struct intake_stream *);
static void	intake_note_absence_(struct intake_stream *);
static void	intake_note_failure_(struct intake_stream *);
static void	intake_take_signal_(struct intake *, int);
static enum intake_result
		intake_take_signals_(struct intake *);
static long long
		intake_ms_played_(const struct intake *, long long);
static unsigned long long
		intake_raw_limit_(const struct intake *, long long);
static void	intake_extend_lead_(struct intake *, size_t);
static void	intake_note_playing_(struct intake *);
static void	intake_stop_waiting_for_(struct intake *, size_t);
static void	intake_note_short_(struct intake_stream *, long long);
static void	intake_end_hold_up_(struct intake *, size_t);
static int	intake_note_answer_(struct intake *, size_t, struct imsg *);
static enum intake_result
		intake_receive_(struct intake *, size_t);
static enum intake_result
		intake_receive_programs_(struct intake *);
static enum intake_result
		intake_push_all_(struct intake *);
static void	intake_watch_(struct pollfd *, struct imsgbuf *);
static void	intake_feed_(struct intake *, const struct pollfd *);
static enum intake_result
		intake_poll_(struct intake *, int);
static long long
		intake_waits_since_(const struct intake *);
static int	intake_ms_until_question_(const struct intake *);
static void	intake_leave_out_(struct intake *, size_t);
static void	intake_go_on_without_(struct intake *, size_t);
static void	intake_give_up_encoder_(struct intake *, size_t);
static int	intake_is_program_(const struct intake *);
static int	intake_is_followed_(const struct intake *);
static int	intake_can_look_(const struct intake *);
static int	intake_is_held_up_(const struct intake *);
static int	intake_has_waited_(struct intake *, long long);
static void	intake_cut_(struct intake *, size_t);
static void	intake_question_(struct intake *);
static void	intake_send_titles_(struct intake *);
static const char *
		intake_why_not_(const struct intake *,
		    const struct intake_stream *, long long);
static int	intake_awaits_return_(const struct intake *);
static int	intake_can_start_late_(const struct intake *,
		    const struct intake_stream *, long long);
static int	intake_can_join_(const struct intake *,
		    struct intake_stream *, long long);
static void	intake_start_late_(struct intake *, struct intake_stream *);
static int	intake_awaits_cause_(struct intake *, size_t, long long);
static int	intake_no_encoder_works_(const struct intake *);
static void	intake_join_(struct intake *, size_t, long long);
static void	intake_move_join_on_(struct intake *, size_t);
static enum intake_result
		intake_turn_(struct intake *, int);
static enum intake_result
		intake_wait_for_(struct intake *, const int *, int);
static enum intake_result
		intake_wait_for_connections_(struct intake *);
static int	intake_has_connection_(const struct intake *);
static int	intake_can_go_on_(const struct intake *);
static int	intake_lacks_connection_(const struct intake *);
static enum intake_result
		intake_wait_for_answers_(struct intake *);
static void	intake_report_(struct intake *, const char *, const char *);
static int	intake_is_over_(const struct intake *);
static int	intake_must_end_query_(const struct intake *);
static enum intake_result
		intake_wait_for_end_of_(struct intake *, struct program *,
		    const struct timespec *);
static enum intake_result
		intake_let_go_(struct intake *, size_t, size_t);
static void	intake_check_encoder_(struct intake *, size_t,
		    const char *);
static void	intake_check_ended_(struct intake *, const char *);
static enum intake_result
		intake_wait_for_worker_(struct intake *);
static enum intake_result
		intake_wait_for_query_(struct intake *, int);
static enum intake_result
		intake_ask_(struct intake *, const char *, mdata_t *);
static void	intake_ask_for_tags_(struct intake *, const char *);
static enum intake_result
		intake_take_tags_(struct intake *, const char *, mdata_t);
static enum intake_result
		intake_read_tags_(struct intake *, const char *, mdata_t);
static enum intake_result
		intake_describe_(struct intake *, const char *, mdata_t *);
static enum intake_result
		intake_query_(struct intake *, const char *);
static int	intake_open_input_(struct intake_stream *);
static enum intake_result
		intake_decode_(struct intake *);
static int	intake_ask_for_encoder_(struct intake *, size_t);
static void	intake_take_output_(struct intake *, size_t);
static enum intake_result
		intake_encode_(struct intake *, size_t);
static enum intake_result
		intake_reencode_(struct intake *);
static void	intake_open_copy_(struct intake *, struct intake_stream *,
		    const char *);
static enum intake_result
		intake_open_file_(struct intake *, size_t, const char *);
static enum intake_result
		intake_open_(struct intake *, const char *);
static enum intake_result
		intake_prepare_(struct intake *, const char *);
static void	intake_describe_position_(struct intake *, char *, size_t);
static void	intake_log_track_(struct intake *, const char *);
static long long
		intake_start_time_(const struct intake *);
static mdata_t	intake_newest_(const struct intake *);
static void	intake_note_return_(struct intake_stream *);
static int	intake_start_(struct intake *, struct intake_stream *,
		    long long);
static enum intake_result
		intake_ask_for_next_(struct intake *);
static int	intake_reread_(struct intake *, const char *);
static enum intake_result
		intake_look_ahead_(struct intake *);
static enum intake_result
		intake_follow_(struct intake *, const char *);
static enum intake_result
		intake_note_error_(struct intake *);
static enum intake_result
		intake_stream_(struct intake *, const char *);
static void	intake_note_rate_(struct intake *, const char *, long long);
static int	intake_counts_(const struct intake_stream *, enum intake_who);
static long long
		intake_first_due_(const struct intake *, enum intake_who);
static void	intake_note_next_(struct intake *, const char *);
static void	intake_close_(int *);
static int	intake_has_ended_at_once_(const struct intake *);
static enum intake_result
		intake_pause_(struct intake *);
static void	intake_forget_stream_track_(struct intake_stream *);
static void	intake_forget_track_(struct intake *);
static const char *
		intake_track_name_(const struct intake *);
static enum intake_result
		intake_end_track_(struct intake *, enum intake_result,
		    const char *);
static enum intake_result
		intake_play_(struct intake *, const char *, const char *);
static int	intake_prepare_playlist_(struct intake *);
static enum intake_result
		intake_play_entry_(struct intake *, const char *);
static enum intake_result
		intake_next_(struct intake *, const char **);
static enum intake_result
		intake_walk_(struct intake *);
static int	intake_has_rest_(const struct intake_stream *);
static enum intake_result
		intake_wait_for_late_(struct intake *);
static void	intake_wait_for_end_(struct intake *);
static void	intake_init_stream_(struct intake *, struct intake_stream *,
		    struct streamer_peer *);

static long long
intake_now_(void)
{
	struct timespec now;

	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &now);

	return ((long long)now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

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

static int
intake_ms_until_query_(const struct intake *s)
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

static int
intake_gets_raw_audio_(const struct intake_stream *stream)
{
	return (NULL != stream->encoder &&
	    !cfg_encoder_reads_files(stream->encoder));
}

static int
intake_encoder_ended_early_(const struct intake_stream *stream)
{
	return (stream->track.needs_raw_audio || stream->track.encoder_failed);
}

static int
intake_leaves_late_out_(const struct intake *s)
{
	return (s->is_live || 1 < s->num_streams);
}

static int
intake_is_left_out_(const struct intake_stream *stream)
{
	return (stream->has_track && !stream->is_waited_for);
}

static int
intake_can_play_(const struct intake_stream *stream)
{
	return (stream->is_connected && !intake_is_left_out_(stream));
}

static int
intake_may_connect_(const struct intake_stream *stream)
{
	return (!stream->is_connected && !stream->has_gone);
}

static int
intake_has_stream_(const struct intake *s)
{
	size_t	i;

	for (i = 0; i < s->num_streams; i++) {
		if (!s->streams[i].has_gone)
			return (1);
	}

	return (0);
}

static void
intake_skip_(struct intake_stream *stream)
{
	if (stream->is_skipped)
		return;
	stream->is_skipped = 1;
	stream->needs_title = 0;
	child_compose(stream->channel, SENDER_SKIP, 0, -1, NULL, 0);
}

static void
intake_note_absence_(struct intake_stream *stream)
{
	if (0 == stream->away_since)
		stream->away_since = intake_now_();
}

static void
intake_note_failure_(struct intake_stream *stream)
{
	if (0 == stream->failed_since)
		stream->failed_since = intake_now_();
	intake_note_absence_(stream);
}

static void
intake_take_signal_(struct intake *s, int sig)
{
	size_t	i;

	switch (sig) {
	case SIGHUP:
		s->reread = 1;
		if (!intake_is_program_(s))
			s->track.has_looked_ahead = 0;
		log_info("HUP signal received: playlist re-read scheduled");
		break;
	case SIGUSR1:
		if (!s->track.is_playing || s->track.is_skipped ||
		    s->is_live) {
			log_notice("USR1 signal received: no track to skip");
			break;
		}
		s->track.is_skipped = 1;
		/* It goes on, and so does the next track with it. */
		if (s->copies_stdin)
			break;
		log_notice("USR1 signal received: skipping current track");
		for (i = 0; i < s->num_streams; i++) {
			if (s->streams[i].is_waited_for)
				intake_skip_(&s->streams[i]);
		}
		break;
	default:
		s->query = s->is_refreshed;
		break;
	}
}

static enum intake_result
intake_take_signals_(struct intake *s)
{
	int	sig = worker_next_signal();

	if (0 == sig)
		return (INTAKE_PEER_GONE);
	for (; 0 != sig; sig = worker_next_signal())
		intake_take_signal_(s, sig);

	return (INTAKE_OK);
}

static long long
intake_ms_played_(const struct intake *s, long long now)
{
	return (0 == s->track.start ? 0 : now - s->track.start);
}

static unsigned long long
intake_raw_limit_(const struct intake *s, long long now)
{
	return (rate_bytes_at(&s->rate,
	    s->track.lead_ms + intake_ms_played_(s, now)));
}

static void
intake_extend_lead_(struct intake *s, size_t i)
{
	if (relay_is_waiting(&s->relay, i) &&
	    s->relay.total >= intake_raw_limit_(s,
	    s->last_question_at - INTAKE_ASK_MS))
		s->track.lead_ms *= 2;
}

static void
intake_note_playing_(struct intake *s)
{
	size_t	i;

	s->track.is_playing = s->is_live && relay_is_reading(&s->relay);
	for (i = 0; i < s->num_streams; i++)
		s->track.is_playing |= s->streams[i].is_waited_for;
}

static void
intake_stop_waiting_for_(struct intake *s, size_t i)
{
	s->streams[i].is_waited_for = 0;
	relay_drop(&s->relay, i);
	intake_note_playing_(s);
}

static void
intake_note_short_(struct intake_stream *stream, long long due)
{
	const long long now = intake_now_();

	stream->asked_at = 0;
	if (NULL == stream->encoder || 0 == due ||
	    now - STREAMER_LAG_S * 1000 < due)
		stream->encoder_late_since = 0;
	else if (0 == stream->encoder_late_since)
		stream->encoder_late_since = now;
}

static void
intake_end_hold_up_(struct intake *s, size_t i)
{
	const long long 		 since = intake_now_() - INTAKE_SYNC_MS;
	const struct intake_stream	*stream;
	size_t				 by;

	for (by = 0; by < s->num_streams; by++) {
		stream = &s->streams[by];
		if (!relay_is_held_up(&s->relay, i, by))
			continue;
		if (0 != stream->asked_at && since >= stream->asked_at) {
			intake_go_on_without_(s, by);
			intake_skip_(&s->streams[by]);
		} else if (0 != stream->encoder_late_since &&
		    since >= stream->encoder_late_since)
			intake_give_up_encoder_(s, by);
	}
}

static int
intake_note_answer_(struct intake *s, size_t i, struct imsg *msg)
{
	struct intake_stream	*const stream = &s->streams[i];
	long long		 due;

	switch (imsg_get_type(msg)) {
	case SENDER_CONNECTED:
		stream->is_connected = 1;
		return (0);
	case SENDER_NOT_CONNECTED:
		intake_note_absence_(stream);
		return (0);
	case SENDER_ON_TIME:
		stream->asked_at = stream->encoder_late_since = 0;
		return (0);
	case SENDER_SHORT:
		if (0 > imsg_get_data(msg, &due, sizeof(due)))
			return (-1);
		intake_note_short_(stream, due);
		if (intake_now_() + INTAKE_NEED_MS > due)
			intake_extend_lead_(s, i);
		intake_end_hold_up_(s, i);
		return (0);
	case SENDER_ENDED:
		s->stdin_ended = s->copies_stdin;
		stream->track.has_played_all = !stream->is_skipped;
		if (stream->is_skipped || 0 != imsg_get_id(msg))
			stream->failed_since = 0;
		if (s->is_live && !stream->is_skipped)
			intake_note_failure_(stream);
		break;
	case SENDER_REFUSED:
		s->track.has_failed = 1;
		break;
	case SENDER_LOST:
		stream->is_connected = 0;
		stream->track.needs_raw_audio = 0;
		stream->track.was_lost = 1;
		stream->failed_since = 0;
		intake_note_absence_(stream);
		break;
	default:
		return (-1);
	}
	if (0 > imsg_get_data(msg, &due, sizeof(due)))
		return (-1);
	stream->has_track = 0;
	if (!stream->is_waited_for)
		return (0);
	stream->track.ends_at = due;
	intake_stop_waiting_for_(s, i);

	return (0);
}

/* A stream gives up only without a connection, so any other end is a fault. */
static enum intake_result
intake_receive_(struct intake *s, size_t i)
{
	struct intake_stream	*const stream = &s->streams[i];
	struct imsgbuf		*const channel = stream->channel;
	struct imsg		 msg;
	int			 ret;

	ret = imsgbuf_read(channel);
	if (0 == ret || (0 > ret && ECONNRESET == errno)) {
		stream->has_gone = 1;
		return (s->is_ending || (!stream->is_connected &&
		    intake_has_stream_(s)) ? INTAKE_OK : INTAKE_PEER_GONE);
	}
	while (0 < ret && 1 == imsgbuf_get(channel, &msg)) {
		if (0 > intake_note_answer_(s, i, &msg))
			ret = -1;
		imsg_free(&msg);
	}
	if (0 < ret)
		return (INTAKE_OK);
	log_error("the stream process sent an invalid message");

	return (INTAKE_INVALID);
}

static enum intake_result
intake_receive_programs_(struct intake *s)
{
	const int	ret = program_receive(&s->programs);

	if (0 < ret)
		return (INTAKE_OK);
	if (0 == ret)
		return (INTAKE_PEER_GONE);
	if (PROGRAM_FATAL != ret)
		log_error("the worker process sent an invalid message");

	return (INTAKE_INVALID);
}

static enum intake_result
intake_push_all_(struct intake *s)
{
	int	ret = 0, is_refused = 0;
	size_t	i;

	for (i = 0; 0 <= ret && i < s->num_streams; i++) {
		ret = child_push(s->streams[i].channel,
		    &s->streams[i].num_refused);
		is_refused |= 0 < ret;
	}
	if (0 <= ret) {
		ret = child_push(s->programs.worker, &s->num_refused);
		is_refused |= 0 < ret;
	}
	if (0 > ret)
		return (INTAKE_INVALID);
	if (is_refused)
		child_pause();

	return (INTAKE_OK);
}

static void
intake_watch_(struct pollfd *fds, struct imsgbuf *channel)
{
	fds->fd = channel->fd;
	fds->events = POLLIN;
	if (0 < imsgbuf_queuelen(channel))
		fds->events |= POLLOUT;
}

static void
intake_feed_(struct intake *s, const struct pollfd *fds)
{
	const int	ret = relay_pass(&s->relay, fds);
	size_t		i;

	if (0 > ret)
		log_error("%s: output read error: %s",
		    s->programs.kinds[STREAMER_DECODER].command,
		    strerror(errno));
	for (i = 0; i < s->num_streams; i++) {
		if (relay_has_all(&s->relay, i))
			s->streams[i].track.needs_raw_audio = 0;
		if (s->is_live && relay_is_full(&s->relay, i)) {
			intake_go_on_without_(s, i);
			intake_skip_(&s->streams[i]);
		}
	}
	if (s->is_live)
		intake_note_playing_(s);
}

/*
 * Nothing else in this process may wait: a stream process may not read for as
 * long as its server blocks it, and a program may need any time.
 */
static enum intake_result
intake_poll_(struct intake *s, int timeout)
{
	const size_t		 num = s->num_streams;
	struct pollfd		*const worker = &s->fds[num];
	struct pollfd		*const signals = &s->fds[num + 1];
	struct pollfd		*const answer = &s->fds[num + 2];
	struct pollfd		*const relay = &s->fds[num + 3];
	struct program		*const query =
				    &s->programs.kinds[STREAMER_QUERY];
	enum intake_result	 ret = INTAKE_OK;
	size_t			 i;
	int			 num_ready;

	for (i = 0; i < num; i++) {
		intake_watch_(&s->fds[i], s->streams[i].channel);
		if (s->streams[i].has_gone)
			s->fds[i].fd = -1;
		/* poll() reports a socket that is shut down as writable. */
		if (s->is_ending)
			s->fds[i].events = POLLIN;
	}
	intake_watch_(worker, s->programs.worker);
	signals->fd = worker_signals_fd();
	signals->events = POLLIN;
	answer->fd = query->output;
	answer->events = POLLIN;
	if (1 < num)
		relay_limit(&s->relay, intake_raw_limit_(s, intake_now_()));
	relay_watch(&s->relay, relay);
	num_ready = intake_libc.poll(s->fds, (nfds_t)INTAKE_NUM_FDS(num),
	    timeout);
	if (0 > util_check_poll(num_ready))
		return (INTAKE_INVALID);
	if (0 >= num_ready)
		return (INTAKE_OK);

	intake_feed_(s, relay);
	ret = intake_push_all_(s);
	for (i = 0; INTAKE_OK == ret && i < num; i++)
		ret = intake_receive_(s, i);
	if (INTAKE_OK == ret)
		ret = intake_receive_programs_(s);
	if (INTAKE_OK == ret && 0 != signals->revents)
		ret = intake_take_signals_(s);
	if (INTAKE_OK == ret && 0 != answer->revents)
		program_read(query);

	return (ret);
}

static long long
intake_waits_since_(const struct intake *s)
{
	const struct intake_stream	*stream;
	long long			 since = LLONG_MAX;
	size_t				 i;

	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (!stream->is_connected || stream->has_track ||
		    since <= stream->track.ends_at)
			continue;
		if (s->track.is_skipped ||
		    (0 < stream->track.ends_at &&
		    !intake_encoder_ended_early_(stream)))
			since = stream->track.ends_at;
	}

	return (since);
}

static int
intake_ms_until_question_(const struct intake *s)
{
	long long	left;

	if (!intake_leaves_late_out_(s) || !s->track.is_playing)
		return (-1);
	left = s->last_question_at + INTAKE_ASK_MS - intake_now_();

	return (0 < left ? (int)left : 0);
}

static void
intake_leave_out_(struct intake *s, size_t i)
{
	program_forget(&s->programs.kinds[STREAMER_ENCODER + i]);
	s->streams[i].track.ends_at = INTAKE_END_UNKNOWN;
	intake_note_absence_(&s->streams[i]);
	intake_stop_waiting_for_(s, i);
}

static void
intake_go_on_without_(struct intake *s, size_t i)
{
	if (s->is_live)
		log_warning("stream: %s: too far behind the input",
		    s->streams[i].name);
	else
		log_warning("stream: %s: late; going on without it",
		    s->streams[i].name);
	intake_leave_out_(s, i);
}

static void
intake_give_up_encoder_(struct intake *s, size_t i)
{
	log_warning("stream: %s: encoder hangs or is too slow: %s",
	    s->streams[i].name,
	    s->programs.kinds[STREAMER_ENCODER + i].command);
	s->streams[i].track.has_no_encoder = 1;
	intake_leave_out_(s, i);
	intake_skip_(&s->streams[i]);
}

static int
intake_is_program_(const struct intake *s)
{
	return (CFG_INTAKE_PROGRAM == cfg_intake_get_type(s->cfg));
}

static int
intake_is_followed_(const struct intake *s)
{
	if (!cfg_intake_get_stream_once(s->cfg) || NULL != s->track.next_entry)
		return (1);

	return (NULL != s->playlist && !s->reread &&
	    playlist_get_position(s->playlist) <
	    playlist_get_num_items(s->playlist));
}

static int
intake_can_look_(const struct intake *s)
{
	return (cfg_intake_get_stream_once(s->cfg) && NULL != s->playlist &&
	    !s->track.has_looked_ahead && (s->reread || intake_is_program_(s)));
}

static int
intake_is_held_up_(const struct intake *s)
{
	const struct intake_stream	*stream;
	size_t				 i;
	int				 num_late = 0, num_waiting = 0;

	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (stream->is_waited_for && 0 == stream->asked_at &&
		    0 == stream->encoder_late_since)
			return (0);
		num_late += stream->is_waited_for;
		num_waiting += stream->is_connected && !stream->has_track;
	}

	return (0 < num_late && 0 < num_waiting);
}

static int
intake_has_waited_(struct intake *s, long long since)
{
	if (since > s->last_question_at && !intake_is_held_up_(s))
		s->track.stream_waits_since = 0;
	else if (0 == s->track.stream_waits_since)
		s->track.stream_waits_since = s->last_question_at;

	return (0 != s->track.stream_waits_since &&
	    STREAMER_LAG_S * 1000 <=
	    s->last_question_at - s->track.stream_waits_since);
}

static void
intake_cut_(struct intake *s, size_t i)
{
	intake_check_encoder_(s, i, mdata_get_filename(s->track.md));
	log_warning("stream: %s: not done %d seconds after another one; cutting the rest of its track",
	    s->streams[i].name, STREAMER_LAG_S);
	program_forget(&s->programs.kinds[STREAMER_ENCODER + i]);
	intake_skip_(&s->streams[i]);
	s->track.is_cut = 1;
}

static void
intake_question_(struct intake *s)
{
	const long long 	 since = intake_waits_since_(s);
	struct intake_stream	*stream;
	long long		 late;
	size_t			 i;
	int			 must_cut;

	s->last_question_at = intake_now_();
	must_cut = intake_has_waited_(s, since);
	s->track.must_look_ahead = must_cut && intake_can_look_(s);
	must_cut = must_cut && intake_is_followed_(s);
	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (!stream->is_waited_for)
			continue;
		late = 0 == stream->asked_at ? 0 :
		    s->last_question_at - stream->asked_at;
		if (STREAMER_LAG_S * 1000 <= late &&
		    (must_cut || intake_gets_raw_audio_(stream))) {
			intake_go_on_without_(s, i);
			intake_skip_(stream);
		} else if (must_cut && since > s->last_question_at &&
		    0 != stream->encoder_late_since) {
			intake_give_up_encoder_(s, i);
		} else if (must_cut && !stream->is_skipped) {
			intake_cut_(s, i);
		} else if (0 == stream->asked_at) {
			stream->asked_at = s->last_question_at;
			child_compose(stream->channel, SENDER_ASK, 0, -1,
			    NULL, 0);
		} else if (since <= s->last_question_at &&
		    INTAKE_SYNC_MS <= late)
			intake_go_on_without_(s, i);
	}
}

/* Messages pile up while a server blocks, so only the newest title waits. */
static void
intake_send_titles_(struct intake *s)
{
	struct intake_stream	*stream;
	size_t			 i;

	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (!stream->needs_title ||
		    0 < imsgbuf_queuelen(stream->channel))
			continue;
		stream->needs_title = 0;
		sender_compose_metadata(stream->channel, s->newest_title);
	}
}

static const char *
intake_why_not_(const struct intake *s, const struct intake_stream *stream,
    long long now)
{
	if (stream->track.has_no_encoder)
		return ("its encoder has failed");
	if (!intake_gets_raw_audio_(stream))
		return ("it gets no raw audio");
	if (s->rate.is_mixed)
		return ("tracks have different byte rates");
	if (0 == rate_per_second(&s->rate))
		return ("no track has been played to its end yet");
	if (INTAKE_RATE_MAX < rate_per_second(&s->rate))
		return ("this one has more data than any audio");
	if (ULLONG_MAX == rate_bytes_at(&s->rate, intake_ms_played_(s, now)))
		return ("this one has played for more than twice as long as any before");

	return (NULL);
}

static int
intake_awaits_return_(const struct intake *s)
{
	size_t	i;

	for (i = 0; i < s->num_streams; i++) {
		if (0 != s->streams[i].away_since && !s->streams[i].has_gone &&
		    NULL == intake_why_not_(s, &s->streams[i], intake_now_()))
			return (1);
	}

	return (0);
}

static int
intake_can_start_late_(const struct intake *s,
    const struct intake_stream *stream, long long now)
{
	return (!intake_gets_raw_audio_(stream) &&
	    !stream->track.has_no_encoder && !stream->track.has_played_all &&
	    STREAMER_LAG_S * 1000 >= intake_ms_played_(s, now));
}

static int
intake_can_join_(const struct intake *s, struct intake_stream *stream,
    long long now)
{
	const char	*why_not;

	if (!s->track.has_started || intake_is_over_(s) ||
	    !stream->is_connected || stream->has_track)
		return (0);
	if (s->is_live)
		return (!stream->track.has_no_encoder &&
		    relay_is_reading(&s->relay));
	if (intake_can_start_late_(s, stream, now))
		return (1);
	why_not = intake_why_not_(s, stream, now);
	if (NULL == why_not && !relay_can_join(&s->relay, 0))
		why_not = "no decoder is running";
	if (NULL == why_not)
		return (relay_can_join(&s->relay, rate_bytes_at(&s->rate,
		    now - s->track.start) + rate_per_second(&s->rate)));
	if (!stream->track.has_logged_why)
		log_warning("stream: %s: waiting for the next track: %s",
		    stream->name, why_not);
	stream->track.has_logged_why = 1;

	return (0);
}

static void
intake_start_late_(struct intake *s, struct intake_stream *stream)
{
	stream->track.was_lost = 0;
	(void)intake_start_(s, stream, s->track.start);
}

static void
intake_join_(struct intake *s, size_t i, long long now)
{
	struct intake_stream	*const stream = &s->streams[i];
	unsigned long long	 position;

	stream->track.is_joining = 0;
	intake_take_output_(s, i);
	if (!intake_can_join_(s, stream, now)) {
		intake_close_(&stream->track.fd);
		intake_close_(&stream->track.relay_end);
		program_forget(&s->programs.kinds[STREAMER_ENCODER + i]);
		return;
	}
	if (!intake_gets_raw_audio_(stream)) {
		intake_start_late_(s, stream);
		return;
	}
	position = relay_join(&s->relay, i, stream->track.relay_end,
	    rate_bytes_at(&s->rate, now - s->track.start));
	stream->track.relay_end = -1;
	stream->track.has_joined = 1;
	stream->track.needs_raw_audio = 1;
	/* The other streams got the same metadata, so starting can't fail. */
	(void)intake_start_(s, stream,
	    s->track.start + rate_ms_at(&s->rate, position));
}

/* The log tells why an encoder has failed before another one starts. */
static int
intake_awaits_cause_(struct intake *s, size_t i, long long now)
{
	struct program	*const encoder =
			    &s->programs.kinds[STREAMER_ENCODER + i];

	if (0 == s->streams[i].failed_since)
		return (0);
	if (PROGRAM_RUNNING == encoder->state &&
	    INTAKE_PATIENCE_S * 1000 <= now - s->streams[i].away_since) {
		log_warning("encoder stopped writing before the end of %s: %s",
		    intake_track_name_(s), encoder->command);
		program_forget(encoder);
	}

	return (PROGRAM_NONE != encoder->state);
}

static int
intake_no_encoder_works_(const struct intake *s)
{
	const struct intake_stream	*stream;
	long long			 since = 0;
	size_t				 i, num = 0;

	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		num += stream->has_gone || (0 != stream->failed_since &&
		    !stream->has_track && !stream->track.is_joining);
		if (since < stream->failed_since)
			since = stream->failed_since;
	}

	return (num == s->num_streams &&
	    INTAKE_FAILING_MS <= intake_now_() - since);
}

static void
intake_move_join_on_(struct intake *s, size_t i)
{
	struct intake_stream	*const stream = &s->streams[i];
	long long		 now;

	if (0 == stream->away_since && !s->is_live)
		return;
	now = intake_now_();
	if (stream->track.is_joining) {
		if (PROGRAM_ASKED !=
		    s->programs.kinds[STREAMER_ENCODER + i].state)
			intake_join_(s, i, now);
		return;
	}
	if (s->is_live && stream->track.has_no_encoder) {
		stream->track.has_no_encoder = 0;
		intake_note_failure_(stream);
	}
	if (!intake_can_join_(s, stream, now) ||
	    intake_awaits_cause_(s, i, now) || now < stream->may_join_at ||
	    program_is_asking(&s->programs))
		return;
	if (!s->is_live || stream->has_begun)
		stream->may_join_at = now + INTAKE_PAUSE_MS;
	stream->has_begun = 1;
	if (NULL == stream->encoder) {
		intake_open_copy_(s, stream, mdata_get_filename(s->track.md));
		if (0 <= stream->track.fd)
			intake_start_late_(s, stream);
		return;
	}
	if (intake_gets_raw_audio_(stream)) {
		stream->track.relay_end = intake_open_input_(stream);
		if (0 > stream->track.relay_end)
			return;
	}
	stream->track.is_joining = 1;
	(void)intake_ask_for_encoder_(s, i);
}

static enum intake_result
intake_turn_(struct intake *s, int timeout)
{
	const int		left = intake_ms_until_question_(s);
	enum intake_result	ret;
	size_t			i;

	if (0 <= left && (0 > timeout || left < timeout))
		timeout = left;
	ret = intake_poll_(s, timeout);
	if (INTAKE_OK == ret)
		intake_send_titles_(s);
	if (INTAKE_OK == ret && 0 == intake_ms_until_question_(s))
		intake_question_(s);
	for (i = 0; INTAKE_OK == ret && i < s->num_streams; i++)
		intake_move_join_on_(s, i);
	if (!s->is_live && !intake_awaits_return_(s))
		relay_stop_unused(&s->relay);
	if (INTAKE_OK == ret && intake_leaves_late_out_(s) &&
	    s->track.has_started)
		intake_check_ended_(s, intake_track_name_(s));
	if (INTAKE_OK == ret && s->is_live && s->track.has_started &&
	    intake_no_encoder_works_(s)) {
		log_error("no encoder works; giving up");
		ret = INTAKE_FAILED;
	}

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

static enum intake_result
intake_wait_for_connections_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;
	struct timespec 	due;
	int			left;
	size_t			i;

	while (INTAKE_OK == ret && !intake_has_connection_(s))
		ret = intake_turn_(s, -1);
	if (!intake_lacks_connection_(s))
		return (ret);
	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &due);
	due.tv_sec += STREAMER_LAG_S;
	while (INTAKE_OK == ret && intake_lacks_connection_(s) &&
	    0 < (left = intake_ms_until_(&due)))
		ret = intake_turn_(s, left);
	for (i = 0; INTAKE_OK == ret && i < s->num_streams; i++) {
		if (intake_may_connect_(&s->streams[i]))
			log_warning("stream: %s: not connected; starting without it",
			    s->streams[i].name);
	}

	return (ret);
}

static int
intake_has_connection_(const struct intake *s)
{
	size_t	i;

	for (i = 0; i < s->num_streams; i++) {
		if (s->streams[i].is_connected)
			return (1);
	}

	return (0);
}

static int
intake_can_go_on_(const struct intake *s)
{
	size_t	i;

	for (i = 0; i < s->num_streams; i++) {
		if (intake_can_play_(&s->streams[i]))
			return (1);
	}

	return (0);
}

static int
intake_lacks_connection_(const struct intake *s)
{
	size_t	i;

	for (i = 0; i < s->num_streams; i++) {
		if (intake_may_connect_(&s->streams[i]))
			return (1);
	}

	return (0);
}

static enum intake_result
intake_wait_for_answers_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;
	size_t			i;

	for (i = 0; INTAKE_OK == ret && i < s->num_streams; i++)
		ret = intake_wait_for_(s, &s->streams[i].is_waited_for, 0);

	return (ret);
}

/* If the worker is stopped, this waits with the requests. */
static void
intake_report_(struct intake *s, const char *kind, const char *name)
{
	progress_report(s->programs.worker, 0, kind, name);
}

static int
intake_is_over_(const struct intake *s)
{
	return (!s->track.is_playing || s->track.is_skipped || s->track.is_cut);
}

static int
intake_must_end_query_(const struct intake *s)
{
	return (intake_is_over_(s) || s->track.must_look_ahead);
}

static enum intake_result
intake_wait_for_end_of_(struct intake *s, struct program *p,
    const struct timespec *due)
{
	enum intake_result	ret = INTAKE_OK;
	int			left = 1;

	while (INTAKE_OK == ret && PROGRAM_RUNNING == p->state &&
	    0 < (left = intake_ms_until_(due)))
		ret = intake_turn_(s, left);
	if (0 == left)
		log_warning("program still running after its track: %s",
		    p->command);

	return (ret);
}

static enum intake_result
intake_let_go_(struct intake *s, size_t first, size_t last)
{
	enum intake_result	ret = INTAKE_OK;
	struct timespec 	due;
	size_t			i;

	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &due);
	due.tv_sec += INTAKE_PATIENCE_S;
	for (i = first; INTAKE_OK == ret && i <= last; i++)
		ret = intake_wait_for_end_of_(s, &s->programs.kinds[i], &due);

	return (ret);
}

static void
intake_check_encoder_(struct intake *s, size_t i, const char *filename)
{
	struct intake_stream		*const stream = &s->streams[i];
	const struct program		*const encoder =
				    &s->programs.kinds[STREAMER_ENCODER + i];
	const char			*when = " before the end of ";

	if (s->track.is_skipped || s->track.has_failed ||
	    PROGRAM_ENDED != encoder->state)
		return;
	if (!stream->track.needs_raw_audio) {
		if (!cfg_encoder_reads_files(stream->encoder) ||
		    stream->track.was_lost || 0 == encoder->status)
			return;
		stream->track.encoder_failed = 1;
		when = ": ";
	}
	if (WIFSIGNALED(encoder->status))
		log_warning("encoder ended by signal %d%s%s: %s",
		    WTERMSIG(encoder->status), when, filename,
		    encoder->command);
	else
		log_warning("encoder exited with code %d%s%s: %s",
		    WEXITSTATUS(encoder->status), when, filename,
		    encoder->command);
}

static void
intake_check_ended_(struct intake *s, const char *filename)
{
	struct program	*encoder;
	size_t		 i;

	for (i = 0; i < s->num_streams; i++) {
		encoder = &s->programs.kinds[STREAMER_ENCODER + i];
		if (s->streams[i].is_waited_for ||
		    PROGRAM_ENDED != encoder->state)
			continue;
		intake_check_encoder_(s, i, filename);
		program_forget(encoder);
	}
}

static enum intake_result
intake_wait_for_worker_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;

	while (INTAKE_OK == ret && program_is_asking(&s->programs))
		ret = intake_turn_(s, -1);

	return (ret);
}

static enum intake_result
intake_wait_for_query_(struct intake *s, int is_about_track)
{
	struct program		*const query =
				    &s->programs.kinds[STREAMER_QUERY];
	enum intake_result	ret = INTAKE_OK;

	if (is_about_track)
		intake_report_(s, "metadata program ",
		    cfg_get_metadata_program());
	else
		intake_report_(s, "playlist program ",
		    cfg_intake_get_filename(s->cfg));
	while (INTAKE_OK == ret && !program_is_done(query)) {
		if (is_about_track && intake_must_end_query_(s) &&
		    PROGRAM_ASKED != query->state) {
			if (intake_is_over_(s))
				ret = intake_let_go_(s, STREAMER_QUERY,
				    STREAMER_QUERY);
			program_forget(query);
		} else
			ret = intake_turn_(s, -1);
	}
	intake_report_(s, "", "");

	return (ret);
}

static enum intake_result
intake_ask_(struct intake *s, const char *filename, mdata_t *md)
{
	struct program		*const query =
				    &s->programs.kinds[STREAMER_QUERY];
	const char		*program = cfg_get_metadata_program();
	enum intake_result	 ret = INTAKE_OK;
	int			 i;

	*md = mdata_create();
	mdata_set_normalize_strings(*md,
	    cfg_get_metadata_normalize_strings());
	mdata_set_unknown(*md, filename);
	for (i = 0; i < MDATA_NUM_REQUESTS && NULL != *md; i++) {
		ret = intake_wait_for_worker_(s);
		if (INTAKE_OK == ret && !intake_must_end_query_(s)) {
			program_ask_metadata(&s->programs,
			    (enum mdata_request)i);
			ret = intake_wait_for_query_(s, 1);
		}
		if (INTAKE_OK != ret || intake_must_end_query_(s) ||
		    NULL == program_line(query) ||
		    0 > mdata_set_answer(*md, program, (enum mdata_request)i,
		    program_line(query), query->status))
			mdata_destroy(md);
	}

	return (ret);
}

/* The process that reads tags can't open names such as /dev/stdin. */
static void
intake_ask_for_tags_(struct intake *s, const char *filename)
{
	char	*path;

	path = playlist_entry_path(s->playlist, filename, 0);
	program_ask_tags(&s->programs, path);
	xfree(path);
}

static enum intake_result
intake_take_tags_(struct intake *s, const char *filename, mdata_t md)
{
	const struct program	*query = &s->programs.kinds[STREAMER_QUERY];
	char			 cause[128] = "timeout";
	int			 ret = -1;

	if (program_is_done(query))
		ret = program_check_tags(query, cause, sizeof(cause));
	if (PROGRAM_FATAL == ret)
		return (INTAKE_FAILED);
	if (0 > ret)
		log_warning("%s: failed to read tags: %s", filename, cause);
	else if (NULL == query->tags)
		log_info("%s: unable to extract metadata", filename);
	mdata_set_tags(md, 0 > ret ? NULL : query->tags);

	return (INTAKE_OK);
}

static enum intake_result
intake_read_tags_(struct intake *s, const char *filename, mdata_t md)
{
	const struct program	*query = &s->programs.kinds[STREAMER_QUERY];
	enum intake_result	 ret = INTAKE_OK;
	struct timespec 	 due;
	int			 left;

	intake_ask_for_tags_(s, filename);
	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &due);
	due.tv_sec += STREAMER_LAG_S;
	while (INTAKE_OK == ret && !intake_is_over_(s) &&
	    !program_is_done(query) && 0 < (left = intake_ms_until_(&due)))
		ret = intake_turn_(s, left);
	if (INTAKE_OK == ret && !intake_is_over_(s))
		ret = intake_take_tags_(s, filename, md);
	if (!program_is_done(query))
		program_let_query_go(&s->programs);

	return (ret);
}

static enum intake_result
intake_describe_(struct intake *s, const char *filename, mdata_t *md)
{
	enum intake_result	ret = INTAKE_OK;

	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &s->query_started);
	if (NULL != cfg_get_metadata_program())
		ret = intake_ask_(s, filename, md);
	else {
		intake_report_(s, "file ", filename);
		*md = track_mdata(filename);
		if (NULL != *md)
			ret = intake_read_tags_(s, filename, *md);
		intake_report_(s, "", "");
	}
	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &s->query_ended);

	return (ret);
}

static enum intake_result
intake_query_(struct intake *s, const char *filename)
{
	mdata_t 		md;
	enum intake_result	ret;
	size_t			i;

	s->query = 0;
	log_info("running metadata program: %s", cfg_get_metadata_program());
	ret = intake_describe_(s, filename, &md);
	if (NULL == md && s->track.must_look_ahead)
		s->query = 1;
	else if (NULL == md && INTAKE_OK == ret && !intake_is_over_(s))
		log_warning("metadata update failed; keeping the current metadata");
	if (NULL == md)
		return (ret);
	mdata_destroy(&s->newest_title);
	s->newest_title = md;
	s->track.has_new_title = 1;
	for (i = 0; i < s->num_streams; i++)
		s->streams[i].needs_title = s->streams[i].is_waited_for;
	intake_send_titles_(s);

	return (ret);
}

static int
intake_open_input_(struct intake_stream *stream)
{
	int	fds[2];

	if (0 > intake_libc.pipe(fds)) {
		log_syserr(ERROR, errno, "pipe");
		stream->track.has_no_encoder = 1;
		return (-1);
	}
	stream->track.encoder_input = fds[0];
	stream->track.needs_raw_audio = 1;

	return (fds[1]);
}

static enum intake_result
intake_decode_(struct intake *s)
{
	struct program		*const decoder =
				    &s->programs.kinds[STREAMER_DECODER];
	enum intake_result	 ret;
	size_t			 i;

	if (0 > program_ask_decoder(&s->programs, s->track.md, -1))
		return (INTAKE_OK);
	ret = intake_wait_for_worker_(s);
	if (INTAKE_OK != ret || 0 > decoder->output || intake_is_over_(s))
		return (ret);
	for (i = 0; i < s->num_streams; i++) {
		s->relay_inputs[i] = -1;
		if (intake_gets_raw_audio_(&s->streams[i]) &&
		    intake_can_play_(&s->streams[i]))
			s->relay_inputs[i] =
			    intake_open_input_(&s->streams[i]);
	}
	relay_start(&s->relay, decoder->output, s->relay_inputs);
	decoder->output = -1;

	return (INTAKE_OK);
}

static int
intake_ask_for_encoder_(struct intake *s, size_t i)
{
	const int	input = s->streams[i].track.encoder_input;

	s->streams[i].track.encoder_input = -1;

	return (program_ask_encoder(&s->programs, i, intake_newest_(s),
	    input));
}

static void
intake_take_output_(struct intake *s, size_t i)
{
	struct program	*const encoder =
			    &s->programs.kinds[STREAMER_ENCODER + i];

	s->streams[i].track.fd = encoder->output;
	encoder->output = -1;
	if (0 > s->streams[i].track.fd)
		s->streams[i].track.has_no_encoder = 1;
}

static enum intake_result
intake_encode_(struct intake *s, size_t i)
{
	enum intake_result	ret;

	if (0 > intake_ask_for_encoder_(s, i))
		return (INTAKE_OK);
	ret = intake_wait_for_worker_(s);
	if (INTAKE_OK == ret)
		intake_take_output_(s, i);

	return (ret);
}

static enum intake_result
intake_reencode_(struct intake *s)
{
	enum intake_result	ret = intake_decode_(s);
	size_t			i;

	for (i = 0; i < s->num_streams; i++) {
		if (0 > s->streams[i].track.encoder_input)
			continue;
		if (INTAKE_OK == ret && !intake_is_over_(s))
			ret = intake_encode_(s, i);
		else
			intake_close_(&s->streams[i].track.encoder_input);
	}

	return (ret);
}

static void
intake_open_copy_(struct intake *s, struct intake_stream *stream,
    const char *filename)
{
	intake_report_(s, "file ", filename);
	stream->track.fd = open(filename, O_RDONLY);
	if (0 > stream->track.fd)
		log_error("%s: %s", filename, strerror(errno));
	intake_report_(s, "", "");
}

static enum intake_result
intake_open_file_(struct intake *s, size_t i, const char *filename)
{
	struct intake_stream	*const stream = &s->streams[i];

	if (NULL != stream->encoder)
		return (intake_encode_(s, i));
	intake_open_copy_(s, stream, filename);

	return (INTAKE_OK);
}

static enum intake_result
intake_open_(struct intake *s, const char *filename)
{
	enum intake_result	 ret = INTAKE_OK;
	int			 needs_decoder = 0;
	size_t			 i;

	for (i = 0; i < s->num_streams; i++) {
		if (!intake_can_play_(&s->streams[i]))
			intake_note_absence_(&s->streams[i]);
		else
			needs_decoder |= intake_gets_raw_audio_(&s->streams[i]);
	}
	if (needs_decoder || intake_awaits_return_(s))
		ret = intake_reencode_(s);
	for (i = 0; INTAKE_OK == ret && !intake_is_over_(s) &&
	    i < s->num_streams; i++) {
		if (!intake_gets_raw_audio_(&s->streams[i]) &&
		    intake_can_play_(&s->streams[i]))
			ret = intake_open_file_(s, i, filename);
	}
	s->track.has_failed = !intake_is_over_(s);
	for (i = 0; i < s->num_streams; i++) {
		if (0 <= s->streams[i].track.fd)
			s->track.has_failed = 0;
	}

	return (ret);
}

/* Nobody describes standard input without a metadata program. */
static enum intake_result
intake_prepare_(struct intake *s, const char *filename)
{
	enum intake_result	 ret;
	char			*extension;

	if (s->copies_stdin && NULL == cfg_get_metadata_program())
		return (INTAKE_OK);
	if (!s->copies_stdin) {
		extension = track_ext(filename);
		s->track.has_failed = NULL == extension;
		xfree(extension);
		if (s->track.has_failed)
			return (INTAKE_OK);
	}

	ret = intake_describe_(s, s->copies_stdin ? NULL : filename,
	    &s->track.md);
	if (INTAKE_OK != ret || intake_is_over_(s))
		return (ret);
	s->track.has_failed = NULL == s->track.md;
	if (s->track.has_failed || s->copies_stdin)
		return (INTAKE_OK);

	return (intake_open_(s, filename));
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
intake_log_track_(struct intake *s, const char *filename)
{
	char	*name;

	if (NULL == s->track.md || NULL == mdata_get_name(s->track.md)) {
		log_notice("streaming: standard input");
		return;
	}
	name = util_utf82char(NULL != mdata_get_songinfo(s->track.md) ?
	    mdata_get_songinfo(s->track.md) : mdata_get_name(s->track.md));
	log_notice("streaming: %s (%s)", name,
	    cfg_intake_reads_stdin(s->cfg) ? "stdin" : filename);
	xfree(name);
}

/*
 * One stream goes on whenever it is through with the last track. Several have
 * to start at the same time.
 */
static long long
intake_start_time_(const struct intake *s)
{
	if (0 != s->next_start || !intake_leaves_late_out_(s))
		return (s->next_start);

	return (intake_now_());
}

static mdata_t
intake_newest_(const struct intake *s)
{
	return (s->track.has_new_title ? s->newest_title : s->track.md);
}

static void
intake_note_return_(struct intake_stream *stream)
{
	if (0 != stream->away_since)
		log_warning("stream: %s: up after %.1f seconds",
		    stream->name,
		    (double)(intake_now_() - stream->away_since) / 1000);
	stream->away_since = 0;
}

static int
intake_copy_stdin_(void)
{
	const int	fd = dup(STDIN_FILENO);

	if (0 > fd)
		log_error("standard input: %s", strerror(errno));

	return (fd);
}

static int
intake_send_track_(struct intake *s, struct intake_stream *stream, int fd,
    long long start)
{
	const mdata_t	md = intake_newest_(s);
	char		position[PATH_MAX];

	if (s->is_live) {
		sender_compose_live(stream->channel, fd, INTAKE_SILENCE_MS,
		    NULL != mdata_get_name(md) ? md : NULL);
		return (0);
	}
	intake_describe_position_(s, position, sizeof(position));

	return (sender_compose_track(stream->channel, fd,
	    intake_leaves_late_out_(s) ? INTAKE_SILENCE_MS : 0, start,
	    position, md));
}

static int
intake_start_(struct intake *s, struct intake_stream *stream, long long start)
{
	int	fd = stream->track.fd;

	stream->track.fd = -1;
	/* The stream process may still have standard input. */
	if (s->copies_stdin && !stream->has_track) {
		fd = intake_copy_stdin_();
		if (0 > fd)
			return (-1);
	}
	if (0 > intake_send_track_(s, stream, fd, start)) {
		(void)close(fd);
		return (-1);
	}
	intake_note_return_(stream);
	stream->has_track = 1;
	stream->is_waited_for = 1;
	stream->needs_title = 0;
	stream->asked_at = stream->encoder_late_since = 0;
	stream->is_skipped = 0;

	return (0);
}

static enum intake_result
intake_ask_for_next_(struct intake *s)
{
	const struct program	*query = &s->programs.kinds[STREAMER_QUERY];
	enum intake_result	 ret;

	program_ask_playlist(&s->programs);
	ret = intake_wait_for_query_(s, 0);
	s->track.next_entry = NULL == program_line(query) ? NULL :
	    playlist_take_answer(s->playlist, program_line(query),
	    query->status);

	return (ret);
}

static enum intake_result
intake_look_ahead_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;

	s->track.has_looked_ahead = 1;
	if (intake_is_program_(s)) {
		ret = intake_wait_for_worker_(s);
		if (INTAKE_OK == ret)
			ret = intake_ask_for_next_(s);
	} else if (0 > intake_reread_(s, s->track.entry) ||
	    !intake_is_followed_(s))
		s->reread = 1;
	if (INTAKE_OK == ret)
		intake_question_(s);

	return (ret);
}

static enum intake_result
intake_follow_(struct intake *s, const char *filename)
{
	enum intake_result	ret = INTAKE_OK;

	while (INTAKE_OK == ret && !intake_is_over_(s)) {
		ret = intake_turn_(s, intake_ms_until_query_(s));
		if (INTAKE_OK == ret && s->track.must_look_ahead)
			ret = intake_look_ahead_(s);
		if (INTAKE_OK == ret && !intake_is_over_(s) &&
		    0 == intake_ms_until_query_(s))
			ret = intake_query_(s, filename);
	}
	if (INTAKE_OK != ret || s->copies_stdin)
		return (ret);

	return (intake_wait_for_answers_(s));
}

static enum intake_result
intake_note_error_(struct intake *s)
{
	if (INTAKE_MAX_ERRORS >= ++s->errors)
		return (INTAKE_OK);
	log_error("too many errors; giving up");

	return (INTAKE_FAILED);
}

/* The metadata is the same for all, so if one start fails, all do. */
static enum intake_result
intake_stream_(struct intake *s, const char *filename)
{
	struct intake_stream	*stream;
	enum intake_result	 ret;
	long long		 start;
	size_t			 i;

	/* A file access may have taken a while. */
	ret = intake_turn_(s, 0);
	if (INTAKE_OK != ret || s->track.has_failed || intake_is_over_(s))
		return (ret);
	start = s->track.start = intake_start_time_(s);
	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (0 > stream->track.fd && !s->copies_stdin)
			continue;
		if (0 > intake_start_(s, stream, start)) {
			s->track.has_failed = 1;
			return (INTAKE_OK);
		}
	}
	intake_log_track_(s, filename);
	s->track.has_started = 1;
	s->track.began_at = intake_now_();

	return (intake_follow_(s, filename));
}

static void
intake_note_rate_(struct intake *s, const char *filename, long long end)
{
	const long long ms = end - s->track.start;

	if (1 == s->num_streams)
		return;
	switch (rate_note_track(&s->rate, s->relay.total, ms)) {
	case RATE_CHANGED:
		log_notice("decoder output: %llu bytes per second, measured over %.1f seconds",
		    rate_per_second(&s->rate), (double)ms / 1000);
		break;
	case RATE_MIXED:
		log_warning("%s: decoder output has another byte rate than in other tracks; streams that drop out wait for the next track",
		    filename);
		break;
	default:
		break;
	}
}

static int
intake_counts_(const struct intake_stream *stream, enum intake_who who)
{
	if (intake_encoder_ended_early_(stream) ||
	    stream->track.has_joined != (INTAKE_JOINED_LATE == who))
		return (0);

	return (INTAKE_DECODED_ALL != who || intake_gets_raw_audio_(stream));
}

static long long
intake_first_due_(const struct intake *s, enum intake_who who)
{
	const struct intake_stream	*stream;
	long long			 first, last = 0;
	size_t				 i;

	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (intake_counts_(stream, who) && last < stream->track.ends_at)
			last = stream->track.ends_at;
	}
	first = last;
	for (i = 0; i < s->num_streams; i++) {
		stream = &s->streams[i];
		if (intake_counts_(stream, who) &&
		    first > stream->track.ends_at &&
		    last - INTAKE_SYNC_MS <= stream->track.ends_at)
			first = stream->track.ends_at;
	}

	return (first);
}

static void
intake_note_next_(struct intake *s, const char *filename)
{
	long long	first = 0, last = -1;
	size_t		i;

	for (i = 0; i < s->num_streams; i++) {
		if (last < s->streams[i].track.ends_at)
			last = s->streams[i].track.ends_at;
	}
	if (!s->track.is_skipped && !s->track.is_cut) {
		first = intake_first_due_(s, INTAKE_DECODED_ALL);
		if (0 < first)
			intake_note_rate_(s, filename, first);
		first = intake_first_due_(s, INTAKE_PLAYED_ALL);
		if (0 >= first)
			first = intake_first_due_(s, INTAKE_JOINED_LATE);
	}
	if (0 <= last)
		s->next_start = 0 < first ? first : last;
	if (s->track.is_cut && s->next_start < intake_now_())
		s->next_start = 0;
}

static void
intake_close_(int *fd)
{
	if (0 <= *fd)
		(void)close(*fd);
	*fd = -1;
}

static int
intake_has_ended_at_once_(const struct intake *s)
{
	size_t	i;

	if (s->track.has_failed || s->track.is_skipped ||
	    INTAKE_AT_ONCE_MS <= intake_now_() - s->track.began_at)
		return (0);
	for (i = 0; i < s->num_streams; i++) {
		if (0 < s->streams[i].track.ends_at ||
		    s->streams[i].track.was_lost)
			return (0);
	}

	return (1);
}

static enum intake_result
intake_pause_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;
	long long		left;

	if (!s->track.has_ended_at_once || INTAKE_QUICK_ERRORS >= s->errors)
		return (INTAKE_OK);
	while (INTAKE_OK == ret && 0 < (left = s->track.began_at +
	    INTAKE_AT_ONCE_MS - intake_now_()))
		ret = intake_turn_(s, (int)left);

	return (ret);
}

static void
intake_forget_stream_track_(struct intake_stream *stream)
{
	memset(&stream->track, 0, sizeof(stream->track));
	stream->track.fd = -1;
	stream->track.encoder_input = -1;
	stream->track.relay_end = -1;
	stream->track.ends_at = INTAKE_END_PENDING;
}

static void
intake_forget_track_(struct intake *s)
{
	size_t	i;

	mdata_destroy(&s->track.md);
	memset(&s->track, 0, sizeof(s->track));
	for (i = 0; i < s->num_streams; i++)
		intake_forget_stream_track_(&s->streams[i]);
}

static enum intake_result
intake_end_track_(struct intake *s, enum intake_result ret,
    const char *filename)
{
	size_t	i;

	s->track.has_ended_at_once = intake_has_ended_at_once_(s);
	s->track.is_playing = s->track.has_started = 0;
	relay_stop(&s->relay);
	if (INTAKE_OK == ret)
		ret = intake_wait_for_worker_(s);
	for (i = 0; i < s->num_streams; i++) {
		s->streams[i].track.is_joining = 0;
		intake_close_(&s->streams[i].track.relay_end);
		intake_close_(&s->streams[i].track.fd);
	}
	intake_note_next_(s, filename);
	if (INTAKE_OK == ret)
		ret = intake_let_go_(s, STREAMER_DECODER,
		    STREAMER_ENCODER + s->num_streams - 1);
	if (INTAKE_OK != ret)
		return (ret);
	for (i = 0; i < s->num_streams; i++) {
		intake_check_encoder_(s, i, filename);
		program_forget(&s->programs.kinds[STREAMER_ENCODER + i]);
	}
	program_forget(&s->programs.kinds[STREAMER_DECODER]);

	return (INTAKE_OK);
}

static enum intake_result
intake_play_(struct intake *s, const char *filename, const char *entry)
{
	enum intake_result	ret;
	size_t			i;

	ret = intake_pause_(s);
	/* What has been waiting is not about this track. */
	if (INTAKE_OK == ret)
		ret = intake_turn_(s, 0);
	for (i = 0; i < s->num_streams; i++) {
		if (intake_is_left_out_(&s->streams[i]))
			intake_skip_(&s->streams[i]);
	}
	while (INTAKE_OK == ret && !intake_can_go_on_(s))
		ret = intake_turn_(s, -1);
	if (INTAKE_OK != ret)
		return (ret);
	intake_forget_track_(s);
	s->track.is_playing = 1;
	s->track.entry = entry;
	s->track.start = s->next_start;
	s->track.lead_ms = INTAKE_LEAD_MS;
	ret = intake_prepare_(s, filename);
	if (INTAKE_OK == ret)
		ret = intake_stream_(s, filename);
	ret = intake_end_track_(s, ret, filename);
	if (INTAKE_OK != ret)
		return (ret);

	if (s->track.has_failed || s->track.has_ended_at_once)
		return (intake_note_error_(s));
	s->errors = 0;
	while (INTAKE_OK == ret && !intake_has_connection_(s))
		ret = intake_turn_(s, -1);

	return (ret);
}

static const char *
intake_track_name_(const struct intake *s)
{
	return (s->is_live ? "standard input" :
	    mdata_get_filename(s->track.md));
}

static enum intake_result
intake_decode_live_(struct intake *s)
{
	struct program		*const decoder =
				    &s->programs.kinds[STREAMER_DECODER];
	const int		 input = intake_copy_stdin_();
	enum intake_result	 ret;

	if (0 > input)
		return (INTAKE_FAILED);
	(void)program_ask_decoder(&s->programs, s->track.md, input);
	ret = intake_wait_for_worker_(s);
	if (INTAKE_OK != ret)
		return (ret);
	if (0 > decoder->output)
		return (INTAKE_FAILED);
	relay_start_live(&s->relay, decoder->output);
	decoder->output = -1;
	intake_note_playing_(s);

	return (INTAKE_OK);
}

static enum intake_result
intake_describe_live_(struct intake *s)
{
	mdata_t 		md;
	enum intake_result	ret;

	if (NULL == cfg_get_metadata_program())
		return (INTAKE_OK);
	ret = intake_describe_(s, NULL, &md);
	if (NULL != md) {
		mdata_destroy(&s->track.md);
		s->track.md = md;
	}

	return (ret);
}

/* All streams are through, so nothing else has to go on meanwhile. */
static int
intake_stdin_goes_on_(void)
{
	struct pollfd	fds;
	struct timespec due;
	char		byte;
	int		num;

	fds.fd = STDIN_FILENO;
	fds.events = POLLIN;
	(void)intake_libc.clock_gettime(CLOCK_MONOTONIC, &due);
	due.tv_sec += INTAKE_PATIENCE_S;
	do
		num = intake_libc.poll(&fds, 1, intake_ms_until_(&due));
	while (0 > num && 0 == util_check_poll(num));

	return (1 != num || 0 != read(STDIN_FILENO, &byte, 1));
}

static enum intake_result
intake_check_decoder_(struct intake *s)
{
	const struct program	*const decoder =
				    &s->programs.kinds[STREAMER_DECODER];
	const char		 when[] = "before the end of standard input";
	enum intake_result	 ret;

	ret = intake_let_go_(s, STREAMER_DECODER, STREAMER_DECODER);
	if (INTAKE_OK != ret || !intake_stdin_goes_on_())
		return (ret);
	if (PROGRAM_ENDED != decoder->state)
		log_error("decoder stopped writing %s: %s", when,
		    decoder->command);
	else if (WIFSIGNALED(decoder->status))
		log_error("decoder ended by signal %d %s: %s",
		    WTERMSIG(decoder->status), when, decoder->command);
	else
		log_error("decoder exited with code %d %s: %s",
		    WEXITSTATUS(decoder->status), when, decoder->command);

	return (INTAKE_FAILED);
}

static enum intake_result
intake_play_live_(struct intake *s)
{
	enum intake_result	ret;

	s->track.md = mdata_create();
	ret = intake_decode_live_(s);
	if (INTAKE_OK == ret)
		ret = intake_describe_live_(s);
	if (INTAKE_OK == ret && s->track.is_playing) {
		intake_log_track_(s, NULL);
		s->track.has_started = 1;
		ret = intake_follow_(s, NULL);
	}
	if (INTAKE_OK == ret)
		ret = intake_check_decoder_(s);

	return (intake_end_track_(s, ret, intake_track_name_(s)));
}

static enum intake_result
intake_play_all_(struct intake *s)
{
	enum intake_result	ret;

	if (s->is_live)
		return (intake_play_live_(s));
	ret = intake_wait_for_connections_(s);
	while (INTAKE_OK == ret && !s->stdin_ended) {
		if (cfg_intake_reads_playlist(s->cfg))
			ret = intake_walk_(s);
		else
			ret = intake_play_(s,
			    cfg_intake_get_filename(s->cfg), NULL);
		if (cfg_intake_get_stream_once(s->cfg))
			break;
	}

	return (ret);
}

static int
intake_prepare_playlist_(struct intake *s)
{
	const char	*filename = cfg_intake_get_filename(s->cfg);

	if (NULL != s->playlist)
		playlist_rewind(s->playlist);
	else if (intake_is_program_(s))
		s->playlist = playlist_program(filename);
	else {
		intake_report_(s, "file ", filename);
		s->playlist = playlist_read(filename);
		intake_report_(s, "", "");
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
	int	is_read;

	s->reread = 0;
	if (intake_is_program_(s))
		return (0);

	log_notice("rereading playlist");
	intake_report_(s, "file ", cfg_intake_get_filename(s->cfg));
	is_read = playlist_reread(&s->playlist);
	intake_report_(s, "", "");
	if (!is_read)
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
	ret = intake_play_(s, path, entry);
	xfree(path);
	if (INTAKE_OK == ret && s->reread && 0 > intake_reread_(s, entry))
		return (INTAKE_FAILED);

	return (ret);
}

static enum intake_result
intake_next_(struct intake *s, const char **next)
{
	enum intake_result	ret = INTAKE_OK;

	if (!intake_is_program_(s))
		s->track.next_entry = playlist_get_next(s->playlist);
	else if (!s->track.has_looked_ahead)
		ret = intake_ask_for_next_(s);
	*next = s->track.next_entry;

	return (ret);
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
	ret = intake_next_(s, &next);
	while (INTAKE_OK == ret && NULL != next) {
		has_entry = 1;
		entry = xstrdup(next);
		ret = intake_play_entry_(s, entry);
		xfree(entry);
		if (INTAKE_OK == ret)
			ret = intake_next_(s, &next);
	}
	if (INTAKE_OK != ret || has_entry)
		return (ret);
	log_error("%s: nothing to stream; giving up",
	    cfg_intake_get_filename(s->cfg));

	return (INTAKE_FAILED);
}

static int
intake_has_rest_(const struct intake_stream *stream)
{
	return (intake_is_left_out_(stream) && !stream->is_skipped &&
	    !stream->has_gone);
}

static enum intake_result
intake_wait_for_late_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;
	size_t			i, num = 0;

	for (i = 0; i < s->num_streams; i++)
		num += (size_t)intake_has_rest_(&s->streams[i]);
	if (0 == num)
		return (INTAKE_OK);
	s->is_ending = 1;
	for (i = 0; i < s->num_streams; i++) {
		if (!intake_has_rest_(&s->streams[i]))
			(void)shutdown(s->streams[i].channel->fd, SHUT_WR);
	}
	for (i = 0; i < s->num_streams; i++) {
		while (INTAKE_OK == ret && intake_has_rest_(&s->streams[i]))
			ret = intake_turn_(s, -1);
	}

	return (ret);
}

/*
 * The worker kills the stream processes as soon as this one ends with an
 * error. They have no track, so they disconnect at once if the channel ends
 * before.
 */
static void
intake_wait_for_end_(struct intake *s)
{
	enum intake_result	ret = INTAKE_OK;
	size_t			i;

	s->is_ending = 1;
	for (i = 0; i < s->num_streams; i++)
		(void)shutdown(s->streams[i].channel->fd, SHUT_WR);
	for (i = 0; INTAKE_OK == ret && i < s->num_streams; i++)
		ret = intake_wait_for_(s, &s->streams[i].has_gone, 1);
}

static void
intake_init_stream_(struct intake *s, struct intake_stream *stream,
    struct streamer_peer *peer)
{
	const cfg_stream_t	 cfg_stream = cfg_stream_list_get(
				     cfg_get_streams(), peer->stream);
	const char		*encoder = cfg_stream_get_encoder(cfg_stream);

	stream->name = peer->stream;
	stream->channel = &peer->channel;
	(void)fcntl(stream->channel->fd, F_SETFL, O_NONBLOCK);
	if (!s->copies_stdin && NULL != encoder)
		stream->encoder = cfg_encoder_list_find(cfg_get_encoders(),
		    encoder);
	intake_forget_stream_track_(stream);
}

size_t
intake_max_own_files(size_t num_streams, size_t num_reencoded)
{
	const size_t	num_channels = 1 + num_streams;
	const size_t	num_tracks = num_streams;
	const size_t	num_relayed = 1 + num_reencoded;

	return (num_channels + num_tracks + num_relayed);
}

/* All streams have the same intake. */
int
intake_run(struct streamer_peer *peers, int num, struct imsgbuf *worker)
{
	const cfg_stream_t	 main_stream = cfg_stream_list_get(
				     cfg_get_streams(), peers[0].stream);
	const char		*name = cfg_stream_get_intake(main_stream);
	struct intake		*s = xcalloc(1UL, sizeof(*s));
	enum intake_result	 ret;
	size_t			 i;

	s->num_streams = (size_t)num;
	s->streams = xcalloc(s->num_streams, sizeof(*s->streams));
	s->fds = xcalloc(INTAKE_NUM_FDS(s->num_streams), sizeof(*s->fds));
	s->relay_inputs = xcalloc(s->num_streams, sizeof(*s->relay_inputs));
	program_init(&s->programs, worker, s->num_streams);
	relay_init(&s->relay, s->num_streams);
	s->cfg = cfg_intake_list_get(cfg_get_intakes(),
	    NULL != name ? name : CFG_DEFAULT);
	s->is_live = cfg_is_live(main_stream);
	s->copies_stdin = cfg_intake_reads_stdin(s->cfg) && !s->is_live;
	s->is_refreshed = NULL != cfg_get_metadata_program() &&
	    !cfg_get_metadata_no_updates();
	for (i = 0; i < s->num_streams; i++)
		intake_init_stream_(s, &s->streams[i], &peers[i]);
	(void)fcntl(worker->fd, F_SETFL, O_NONBLOCK);

	ret = intake_play_all_(s);
	/* After this message, the worker waits for STREAMER_LAG_S at most. */
	if (INTAKE_OK == ret || INTAKE_FAILED == ret)
		child_send(worker, STREAMER_FINISHED, INTAKE_FAILED == ret, -1,
		    NULL, 0);
	if (INTAKE_OK == ret)
		ret = intake_wait_for_late_(s);
	else if (INTAKE_FAILED == ret &&
	    (!s->copies_stdin || !s->streams[0].has_track))
		intake_wait_for_end_(s);
	playlist_free(&s->playlist);
	intake_forget_track_(s);
	mdata_destroy(&s->newest_title);
	program_exit(&s->programs);
	relay_destroy(&s->relay);
	xfree(s->relay_inputs);
	xfree(s->fds);
	xfree(s->streams);
	xfree(s);

	return (INTAKE_INVALID == ret);
}
