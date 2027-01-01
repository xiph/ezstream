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

#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "child.h"
#include "log.h"
#include "mdata.h"
#include "progress.h"
#include "sender.h"
#include "sender_private.h"
#include "status.h"
#include "stream.h"
#include "streamer.h"
#include "util.h"
#include "xalloc.h"

#define SENDER_PIECE_SIZE	4096
#define SENDER_RETRY_S		5
#define SENDER_RETRY_MAX_S	60
#define SENDER_REMIND_MIN	10
#define SENDER_STEP_MS		100
#define SENDER_REPEAT_MS	1000
#define SENDER_FATAL		(-2)

/* The two clocks aren't read at the same instant. */
#define SENDER_BLUR_MS		10
#define SENDER_LASTING_MS	1000

#ifndef EZ_TEST_HOOKS
static const
#endif
struct sender_libc	 sender_libc = {
	clock_gettime,
	poll,
	read
};

struct sender {
	stream_t	 stream;
	struct imsgbuf	*channel;
	struct imsgbuf	*worker;
	char		*server;
	int		 is_encoded;
	int		 is_matroska;

	/* The track, unless input is -1. */
	int		 input;
	int		 is_live;
	long long	 live_since;
	int		 has_lasted;
	char		*filename;
	char		*ring;
	size_t		 size;
	size_t		 first;
	size_t		 len;
	int		 at_end;
	struct status	 status;

	mdata_t 	 metadata;
	int		 is_update;

	int		 is_asked;
	int		 has_told_wait;

	/* Without a connection, there is no track. */
	int		 connected;
	long long	 connected_at;
	long long	 lost_at;
	unsigned int	 attempts;
	int		 pause;
	struct timespec  next_attempt;
	long long	 num_reminders;
	int		 is_known_to_hang;
	long long	 active_at;
	int		 is_within_matroska;

	/* In ms: what libshout said last, when, and how far its time is off. */
	int		 delay;
	long long	 asked;
	long long	 offset;

	/* When the audio's time was 0, and when the next piece is due. */
	long long	 begun;
	long long	 due;
	long long	 first_due;
	int		 is_next;
};

static int	sender_can_report_(struct sender *);
static void	sender_report_(struct sender *, int, const char *,
		    const char *);
static void	sender_report_server_(struct sender *);
static void	sender_report_wait_(struct sender *, int);
static char *	sender_name_server_(stream_t);
static char *	sender_pack_track_(long long, const char *, mdata_t, size_t *);
static int	sender_copies_stdin_(const struct sender *);
static void	sender_forget_(struct sender *);
static void	sender_end_track_(struct sender *, enum sender_msg);
static void	sender_move_(struct sender *, long long);
static long long
		sender_silence_(const struct sender *, long long);
static void	sender_put_off_attempt_(struct sender *, int);
static void	sender_disconnect_(struct sender *, int);
static void	sender_connect_anew_(struct sender *, long long);
static void	sender_start_track_(struct sender *, const char *, mdata_t);
static void	sender_log_lost_(mdata_t);
static int	sender_receive_track_(struct sender *, struct imsg *);
static int	sender_receive_metadata_(struct sender *, struct imsg *);
static int	sender_obey_(struct sender *, struct imsg *);
static int	sender_receive_(struct sender *);
static void	sender_note_arrival_(struct sender *);
static void	sender_read_(struct sender *);
static void	sender_send_metadata_(struct sender *);
static long long
		sender_now_(void);
static long long
		sender_left_(const struct sender *);
static void	sender_ask_(struct sender *);
static void	sender_even_out_(struct sender *);
static void	sender_begin_(struct sender *);
static void	sender_send_piece_(struct sender *);
static void	sender_note_connection_(struct sender *);
static int	sender_gives_up_(const struct sender *);
static int	sender_open_(struct sender *);
static int	sender_connect_(struct sender *);
static int	sender_next_pause_(const struct sender *);
static void	sender_remind_(struct sender *);
static int	sender_reconnect_(struct sender *);
static int	sender_until_attempt_(struct sender *);
static int	sender_is_reading_(const struct sender *);
static int	sender_has_piece_(const struct sender *);
static int	sender_timeout_(struct sender *);
static int	sender_is_on_time_(struct pollfd *, int);
static void	sender_answer_(struct sender *, int);
static void	sender_report_call_(struct sender *);
static int	sender_act_(struct sender *);
static int	sender_wait_(struct sender *, struct pollfd *, int);
static int	sender_loop_(struct sender *);

/*
 * The worker may be stopped, and the stream goes on nevertheless. While an
 * old report hasn't left yet, there is no new one.
 */
static int
sender_can_report_(struct sender *s)
{
	(void)imsgbuf_write(s->worker);

	return (0 == imsgbuf_queuelen(s->worker));
}

static void
sender_report_(struct sender *s, int pause, const char *kind,
    const char *name)
{
	if (sender_can_report_(s))
		progress_report(s->worker, pause, kind, name);
}

static void
sender_report_server_(struct sender *s)
{
	if (!s->has_told_wait)
		sender_report_(s, 0, "server ", s->server);
	else if (sender_can_report_(s)) {
		progress_report_meanwhile(s->worker, "server ", s->server);
		s->has_told_wait = 0;
	}
}

static void
sender_report_wait_(struct sender *s, int timeout)
{
	if (0 < timeout)
		sender_report_(s, timeout, "the stream process", "");
	if (0 <= timeout || !sender_can_report_(s) || s->has_told_wait)
		return;
	s->has_told_wait = 1;
	if (0 > s->input)
		sender_report_(s, 0, "", "");
	else if (NULL == s->filename)
		sender_report_(s, 0, "data from ", "standard input");
	else
		sender_report_(s, 0, s->is_encoded ?
		    "decoder or encoder of " : "data from ", s->filename);
}

static char *
sender_name_server_(stream_t stream)
{
	const cfg_server_t	 server = stream_get_cfg_server(stream);
	const char		*protocol =
				     cfg_server_get_protocol_str(server);
	const char		*host = cfg_server_get_hostname(server);
	const char		*mountpoint = cfg_stream_get_mountpoint(
				     stream_get_cfg_stream(stream));
	const size_t		 size = strlen(protocol) + strlen(host) +
				     strlen(mountpoint) + sizeof("://:65535");
	char			*name = xmalloc(size);

	(void)snprintf(name, size, "%s://%s:%u%s", protocol, host,
	    cfg_server_get_port(server), mountpoint);

	return (name);
}

static char *
sender_pack_track_(long long start, const char *position, mdata_t md,
    size_t *len)
{
	const size_t	 size = strlen(position) + 1;
	char		*packed = NULL, *data;
	size_t		 packed_len = 0;

	if (NULL != md)
		packed = mdata_pack(md, &packed_len);
	*len = sizeof(start) + size + packed_len;
	data = xmalloc(*len);
	memcpy(data, &start, sizeof(start));
	memcpy(data + sizeof(start), position, size);
	if (NULL != packed)
		memcpy(data + sizeof(start) + size, packed, packed_len);
	xfree(packed);

	return (data);
}

static int
sender_copies_stdin_(const struct sender *s)
{
	return (NULL == s->filename && !s->is_live);
}

static void
sender_forget_(struct sender *s)
{
	mdata_destroy(&s->metadata);
	xfree(s->filename);
	s->filename = NULL;
}

static void
sender_end_track_(struct sender *s, enum sender_msg answer)
{
	long long	due = s->begun != s->due ? s->due : 0;

	if (s->at_end && 0 == s->len) {
		s->is_within_matroska = 0;
		if (SENDER_BLUR_MS > s->due - s->first_due) {
			due = 0;
			if (NULL != s->filename)
				log_warning("%s: no playing time found",
				    s->filename);
		}
	} else if (s->is_within_matroska)
		due = 0;
	(void)close(s->input);
	s->input = -1;
	s->first = 0;
	s->len = 0;
	s->at_end = 0;
	s->is_asked = 0;
	child_send(s->channel, answer, (uint32_t)s->has_lasted, -1, &due,
	    sizeof(due));
	s->live_since = 0;
	s->has_lasted = 0;
}

/* With no other stream, a track starts when it is due anyway. */
static void
sender_move_(struct sender *s, long long start)
{
	if (0 == start)
		return;
	if (0 != s->begun) {
		s->offset += start - s->due;
		s->begun += start - s->due;
	}
	s->due = start;
}

static long long
sender_silence_(const struct sender *s, long long start)
{
	const long long now = sender_now_();
	const long long since = s->active_at < s->due ? s->due : s->active_at;

	return ((now < start ? start : now) - since);
}

static void
sender_put_off_attempt_(struct sender *s, int pause)
{
	s->pause = pause;
	(void)sender_libc.clock_gettime(CLOCK_MONOTONIC, &s->next_attempt);
	s->next_attempt.tv_sec += pause;
}

/* libshout's time starts over with every connection. */
static void
sender_disconnect_(struct sender *s, int pause)
{
	s->connected = 0;
	s->begun = 0;
	s->lost_at = sender_now_();
	s->attempts = 0;
	s->num_reminders = 0;
	sender_put_off_attempt_(s, pause);
}

static void
sender_connect_anew_(struct sender *s, long long start)
{
	if (s->is_within_matroska)
		log_notice("the last file was cut in the middle; connecting anew: %s",
		    s->server);
	else
		log_notice("nothing to send for %.1f seconds; connecting anew: %s",
		    (double)sender_silence_(s, start) / 1000, s->server);
	sender_disconnect_(s, 0);
	s->due = start;
}

static void
sender_start_track_(struct sender *s, const char *position, mdata_t md)
{
	const cfg_stream_t	cfg_stream = stream_get_cfg_stream(s->stream);
	struct timespec 	now;

	sender_forget_(s);
	stream_forget_metadata(s->stream);
	(void)sender_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	status_start(&s->status, position,
	    NULL != md ? mdata_get_length(md) : 0, &now);
	s->is_next = 0 != s->begun;
	s->first_due = s->due;
	if (NULL == md)
		return;
	if (NULL != mdata_get_filename(md))
		s->filename = xstrdup(mdata_get_filename(md));

	/* Files and encoders of other formats bring their own. */
	if (sender_copies_stdin_(s) ||
	    CFG_STREAM_MP3 == cfg_stream_get_format(cfg_stream)) {
		s->metadata = md;
		s->is_update = 0;
	} else
		mdata_destroy(&md);
}

static void
sender_log_lost_(mdata_t md)
{
	const char	*filename = NULL != md ? mdata_get_filename(md) : NULL;

	log_error("%s: %s", NULL != filename ? filename : "standard input",
	    strerror(EMFILE));
}

static int
sender_receive_track_(struct sender *s, struct imsg *msg)
{
	struct ibuf	 data;
	long long	 start;
	const char	*position, *end;
	size_t		 left;
	uint32_t	 most;
	mdata_t 	 md = NULL;
	int		 fd;

	if (0 > imsg_get_ibuf(msg, &data) ||
	    0 > ibuf_get(&data, &start, sizeof(start)))
		return (-1);
	position = ibuf_data(&data);
	end = memchr(position, '\0', ibuf_size(&data));
	if (NULL == end)
		return (-1);
	left = ibuf_size(&data) - (size_t)(end + 1 - position);
	if (0 < left && NULL == (md = mdata_unpack(end + 1, left)))
		return (-1);

	fd = imsg_get_fd(msg);
	if (0 > fd && SENDER_GO_ON != imsg_get_type(msg)) {
		sender_log_lost_(md);
		mdata_destroy(&md);
		return (SENDER_FATAL);
	}
	if (0 <= fd && 0 <= s->input) {
		(void)close(fd);
		mdata_destroy(&md);
		return (-1);
	}
	if (0 <= fd) {
		s->input = fd;
		s->is_live = SENDER_LIVE == imsg_get_type(msg);
		most = imsg_get_id(msg);
		if (0 < most && (s->is_within_matroska ||
		    most <= sender_silence_(s, start)))
			sender_connect_anew_(s, start);
		else
			sender_move_(s, start);
	}
	if (0 <= s->input)
		sender_start_track_(s, position, md);
	else
		mdata_destroy(&md);

	return (1);
}

static int
sender_receive_metadata_(struct sender *s, struct imsg *msg)
{
	struct ibuf	data;
	mdata_t 	md;

	if (0 > imsg_get_ibuf(msg, &data))
		return (-1);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	if (NULL == md)
		return (-1);
	if (0 > s->input) {
		mdata_destroy(&md);
		return (1);
	}
	mdata_destroy(&s->metadata);
	s->metadata = md;
	s->is_update = 1;

	return (1);
}

/*
 * What is about a track may arrive when it has just ended, and counts for
 * nothing then.
 */
static int
sender_obey_(struct sender *s, struct imsg *msg)
{
	if (SENDER_ASK != imsg_get_type(msg) &&
	    SENDER_METADATA != imsg_get_type(msg))
		s->has_told_wait = 0;
	switch (imsg_get_type(msg)) {
	case SENDER_TRACK:
	case SENDER_LIVE:
	case SENDER_GO_ON:
		return (sender_receive_track_(s, msg));
	case SENDER_METADATA:
		return (sender_receive_metadata_(s, msg));
	case SENDER_SKIP:
		if (0 <= s->input)
			sender_end_track_(s, SENDER_ENDED);
		return (1);
	case SENDER_ASK:
		s->is_asked = 0 <= s->input;
		return (1);
	default:
		return (-1);
	}
}

static int
sender_receive_(struct sender *s)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(s->channel);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(s->channel, &msg)) {
		ret = sender_obey_(s, &msg);
		imsg_free(&msg);
	}

	return (ret);
}

static void
sender_note_arrival_(struct sender *s)
{
	const long long now = sender_now_();

	if (0 == s->live_since)
		s->live_since = now;
	s->has_lasted = SENDER_LASTING_MS <= now - s->live_since;
}

static void
sender_read_(struct sender *s)
{
	const size_t	end = (s->first + s->len) % s->size;
	const size_t	room = s->size - s->len;
	const size_t	until_wrap = s->size - end;
	const ssize_t	n = sender_libc.read(s->input, &s->ring[end],
			    room < until_wrap ? room : until_wrap);

	if (0 > n && (EINTR == errno || EAGAIN == errno))
		return;
	s->has_told_wait = 0;
	if (0 < n) {
		s->len += (size_t)n;
		if (s->is_live)
			sender_note_arrival_(s);
		return;
	}

	if (0 > n && EBADF == errno && NULL == s->filename)
		log_notice("no (more) data available on standard input");
	else if (0 > n)
		log_error("%s: %s",
		    NULL != s->filename ? s->filename : "standard input",
		    strerror(errno));
	s->at_end = 1;
	if (0 == s->len)
		sender_end_track_(s, SENDER_ENDED);
}

static void
sender_send_metadata_(struct sender *s)
{
	char	*sent = NULL;
	int	 ret;

	ret = stream_set_metadata(s->stream, s->metadata, &sent);
	mdata_destroy(&s->metadata);
	if (s->is_update && 0 > ret)
		log_warning("metadata update failed; keeping the current metadata");
	else if (s->is_update && NULL != sent)
		log_info("new metadata: %s", sent);
	else if (0 > ret && sender_copies_stdin_(s))
		sender_end_track_(s, SENDER_REFUSED);
	xfree(sent);
}

static long long
sender_now_(void)
{
	struct timespec now;

	(void)sender_libc.clock_gettime(CLOCK_MONOTONIC, &now);

	return ((long long)now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

static long long
sender_left_(const struct sender *s)
{
	return (s->asked + s->delay - sender_now_());
}

/*
 * libshout's time starts over with every WebM or Matroska file, and goes on
 * with every other one. It has to fall by more than half to count, because it
 * falls when a clock steps, too. A delay of 0 may mean that there is no time.
 */
static void
sender_ask_(struct sender *s)
{
	const long long before = s->due - s->begun;
	long long	time;

	s->delay = stream_delay(s->stream);
	s->asked = sender_now_();
	if (0 == s->delay)
		return;
	time = s->asked + s->delay + s->offset - s->begun;
	if (s->is_next && 2 * time < before) {
		s->is_next = 0;
		s->offset += before;
		s->begun = s->due;
	}
	s->due = s->begun + time;
}

/*
 * While nothing is sent, libshout's delay falls as time passes, unless its
 * clock steps. Before the first audio, it is always 0.
 */
static void
sender_even_out_(struct sender *s)
{
	const int	delay = stream_delay(s->stream);
	const long long step = sender_left_(s) - delay;

	if (0 == delay && 0 == s->delay)
		return;
	if (SENDER_STEP_MS < step || -SENDER_STEP_MS > step)
		s->offset += step;
}

/* libshout's time begins with the first piece, which may be late. */
static void
sender_begin_(struct sender *s)
{
	const long long now = sender_now_();

	if (0 == s->due)
		s->due = now;
	s->begun = s->first_due = s->due;
	s->offset = s->due - now;
}

static void
sender_send_piece_(struct sender *s)
{
	const size_t	len = SENDER_PIECE_SIZE < s->len ? SENDER_PIECE_SIZE :
			    s->len;
	struct timespec now;

	if (!s->is_live) {
		sender_even_out_(s);
		if (0 == s->begun)
			sender_begin_(s);
	}
	if (0 > stream_send(s->stream, &s->ring[s->first], len)) {
		sender_disconnect_(s, SENDER_RETRY_S * 1000 >
		    sender_now_() - s->connected_at ? SENDER_RETRY_S : 0);
		s->due = 0;
		sender_end_track_(s, SENDER_LOST);
		return;
	}

	s->active_at = sender_now_();
	s->is_within_matroska = s->is_matroska;
	if (!s->is_live)
		sender_ask_(s);
	if (cfg_get_program_rtstatus_output()) {
		(void)sender_libc.clock_gettime(CLOCK_MONOTONIC, &now);
		status_sent(&s->status, len, &now);
	}
	s->first = (s->first + len) % s->size;
	s->len -= len;
	if (0 == s->len && s->at_end)
		sender_end_track_(s, SENDER_ENDED);
}

static void
sender_note_connection_(struct sender *s)
{
	s->connected = 1;
	s->connected_at = s->active_at = sender_now_();
	s->is_within_matroska = 0;
	child_send(s->channel, SENDER_CONNECTED, 0, -1, NULL, 0);
}

static int
sender_gives_up_(const struct sender *s)
{
	const unsigned int	most = cfg_server_get_reconnect_attempts(
				    stream_get_cfg_server(s->stream));

	if (0 == most || s->attempts < most)
		return (0);
	log_warning("stream: %s: reconnect failed: giving up",
	    cfg_stream_get_name(stream_get_cfg_stream(s->stream)));
	child_send(s->worker, STREAMER_FINISHED, 1, -1, NULL, 0);

	return (1);
}

static int
sender_open_(struct sender *s)
{
	const long long begun = sender_now_();
	const int	ret = stream_connect(s->stream);

	s->is_known_to_hang = 0 > ret &&
	    PROGRESS_PATIENCE_MS <= sender_now_() - begun;

	return (ret);
}

static int
sender_connect_(struct sender *s)
{
	sender_report_(s, 0, "server ", s->server);
	if (0 == sender_open_(s)) {
		log_notice("connected: %s", s->server);
		sender_note_connection_(s);
		return (0);
	}
	s->lost_at = sender_now_();
	s->attempts = 1;
	if (sender_gives_up_(s))
		return (-1);
	child_send(s->channel, SENDER_NOT_CONNECTED, 0, -1, NULL, 0);
	sender_put_off_attempt_(s, SENDER_RETRY_S);

	return (0);
}

static int
sender_next_pause_(const struct sender *s)
{
	if (0 == s->pause)
		return (SENDER_RETRY_S);

	return (SENDER_RETRY_MAX_S < 2 * s->pause ? SENDER_RETRY_MAX_S :
	    2 * s->pause);
}

static void
sender_remind_(struct sender *s)
{
	const long long minutes = (sender_now_() - s->lost_at) / 60000;

	if (minutes / SENDER_REMIND_MIN <= s->num_reminders)
		return;
	s->num_reminders = minutes / SENDER_REMIND_MIN;
	log_notice("stream: %s: still down after %lld minutes and %u attempts",
	    cfg_stream_get_name(stream_get_cfg_stream(s->stream)), minutes,
	    s->attempts);
}

static int
sender_reconnect_(struct sender *s)
{
	const cfg_server_t	 server = stream_get_cfg_server(s->stream);
	const char		*host = cfg_server_get_hostname(server);
	const unsigned int	 most =
				     cfg_server_get_reconnect_attempts(server);

	s->attempts++;
	if (0 < most)
		log_debug("reconnect: %s: attempt #%u/%u ...", host,
		    s->attempts, most);
	else
		log_debug("reconnect: %s: attempt #%u ...", host,
		    s->attempts);

	stream_disconnect(s->stream);
	if (0 == sender_open_(s)) {
		log_debug("reconnect: %s: success", host);
		sender_note_connection_(s);
		return (1);
	}
	if (0 <= s->input) {
		s->due = 0;
		sender_end_track_(s, SENDER_LOST);
	}
	if (sender_gives_up_(s))
		return (-1);
	sender_remind_(s);
	sender_put_off_attempt_(s, sender_next_pause_(s));

	return (1);
}

static int
sender_until_attempt_(struct sender *s)
{
	struct timespec now;
	long		ms;

	(void)sender_libc.clock_gettime(CLOCK_MONOTONIC, &now);
	ms = (long)(s->next_attempt.tv_sec - now.tv_sec) * 1000 +
	    (s->next_attempt.tv_nsec - now.tv_nsec) / 1000000;

	return (0 < ms ? (int)ms : 0);
}

static int
sender_is_reading_(const struct sender *s)
{
	return (0 <= s->input && NULL == s->metadata && !s->at_end &&
	    s->size > s->len);
}

static int
sender_has_piece_(const struct sender *s)
{
	return (s->at_end || SENDER_PIECE_SIZE <= s->len);
}

static int
sender_timeout_(struct sender *s)
{
	long long	left;

	if (!s->connected)
		return (sender_until_attempt_(s));
	if (0 <= s->input && NULL != s->metadata)
		return (0);
	if (0 > s->input || !sender_has_piece_(s))
		return (-1);
	left = s->due - sender_now_();

	return (0 < left ? (int)left : 0);
}

static int
sender_is_on_time_(struct pollfd *fds, int timeout)
{
	return (0 < timeout ||
	    (0 > timeout && 0 == sender_libc.poll(fds, 2, 0)));
}

static void
sender_answer_(struct sender *s, int timeout)
{
	const long long left = s->due - sender_now_();

	s->is_asked = 0;
	if (0 > timeout)
		child_send(s->channel, SENDER_SHORT,
		    0 < left ? (uint32_t)left : 0, -1, NULL, 0);
	else
		child_send(s->channel, SENDER_ON_TIME, 0, -1, NULL, 0);
}

static void
sender_report_call_(struct sender *s)
{
	if (s->is_known_to_hang)
		sender_report_(s, INT_MAX, "server ", s->server);
	else
		sender_report_server_(s);
}

static int
sender_act_(struct sender *s)
{
	sender_report_call_(s);
	if (!s->connected)
		return (sender_reconnect_(s));
	if (NULL != s->metadata)
		sender_send_metadata_(s);
	else
		sender_send_piece_(s);

	return (1);
}

static int
sender_wait_(struct sender *s, struct pollfd *fds, int timeout)
{
	const int	must_repeat = 0 < imsgbuf_queuelen(s->worker) &&
			    (0 > timeout || SENDER_REPEAT_MS < timeout);
	const int	num = sender_libc.poll(fds, 2,
			    must_repeat ? SENDER_REPEAT_MS : timeout);

	if (0 > util_check_poll(num))
		return (SENDER_FATAL);

	return (0 == num && must_repeat ? -1 : num);
}

/*
 * libshout may block for as long as the server does. What has arrived in the
 * meantime comes first, so there is only one call at a time.
 */
static int
sender_loop_(struct sender *s)
{
	struct pollfd	fds[2];
	int		timeout, num, ret = 1;

	fds[0].fd = s->channel->fd;
	fds[0].events = POLLIN;
	fds[1].events = POLLIN;
	while (0 < ret) {
		fds[1].fd = sender_is_reading_(s) ? s->input : -1;
		timeout = sender_timeout_(s);
		if (s->is_asked && sender_is_on_time_(fds, timeout))
			sender_answer_(s, timeout);
		sender_report_wait_(s, timeout);
		num = sender_wait_(s, fds, timeout);
		if (SENDER_FATAL == num)
			return (1);
		if (0 > num)
			continue;
		if (0 == num || (0 == timeout && 0 == fds[0].revents)) {
			if (0 > sender_act_(s))
				return (0);
		} else if (0 == fds[0].revents)
			sender_read_(s);
		else
			ret = sender_receive_(s);
	}
	if (0 == ret)
		return (0);
	if (SENDER_FATAL != ret)
		log_error("the intake process sent an invalid message");

	return (1);
}

int
sender_compose_track(struct imsgbuf *channel, int fd, uint32_t most_silent,
    long long start, const char *position, mdata_t md)
{
	const enum sender_msg	 type = 0 > fd ? SENDER_GO_ON : SENDER_TRACK;
	char			*data;
	size_t			 len;

	data = sender_pack_track_(start, position, md, &len);
	if (SENDER_MSG_MAX < len) {
		log_error("cannot stream: %s: metadata longer than %d bytes",
		    mdata_get_filename(md), SENDER_MSG_MAX);
		xfree(data);
		return (-1);
	}
	child_compose(channel, type, most_silent, fd, data, len);
	xfree(data);

	return (0);
}

void
sender_compose_live(struct imsgbuf *channel, int fd, uint32_t most_silent,
    mdata_t md)
{
	char	*data;
	size_t	 len;

	data = sender_pack_track_(0, "", md, &len);
	child_compose(channel, SENDER_LIVE, most_silent, fd, data, len);
	xfree(data);
}

void
sender_compose_metadata(struct imsgbuf *channel, mdata_t md)
{
	char	*data;
	size_t	 len;

	data = mdata_pack(md, &len);
	child_compose(channel, SENDER_METADATA, 0, -1, data, len);
	xfree(data);
}

int
sender_run(stream_t stream, struct imsgbuf *channel, struct imsgbuf *worker)
{
	const enum cfg_stream_format	format = cfg_stream_get_format(
					    stream_get_cfg_stream(stream));
	struct sender	*s = xcalloc(1UL, sizeof(*s));
	int		 ret = 0;

	s->stream = stream;
	s->channel = channel;
	s->worker = worker;
	(void)fcntl(worker->fd, F_SETFL, O_NONBLOCK);
	s->server = sender_name_server_(stream);
	s->is_encoded = NULL !=
	    cfg_stream_get_encoder(stream_get_cfg_stream(stream));
	s->is_matroska = CFG_STREAM_WEBM == format ||
	    CFG_STREAM_MATROSKA == format;
	s->input = -1;
	s->size = s->is_encoded ? SENDER_AHEAD_MAX : SENDER_PIECE_SIZE;
	s->ring = xmalloc(s->size);
	if (0 == sender_connect_(s)) {
		ret = sender_loop_(s);
		sender_report_(s, 0, "server ", s->server);
		stream_disconnect(stream);
		log_info("exiting");
	}
	if (0 <= s->input)
		(void)close(s->input);
	sender_forget_(s);
	xfree(s->ring);
	status_clear(&s->status);
	xfree(s->server);
	xfree(s);

	return (ret);
}
