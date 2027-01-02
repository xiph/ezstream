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

#include <sys/socket.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <shout/shout.h>

#include "cfg.h"
#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "sender.h"
#include "sender_private.h"
#include "stream.h"
#include "stream_private.h"
#include "streamer.h"
#include "xalloc.h"

#include "hooks.h"
#include "script.h"

#define OUTPUT		BUILDDIR "/check_sender-output"
#define NUM_FDS 	64
#define NUM_TRACKS	400
#define TEST_TIMEOUT_S	60
#define BYTES_PER_S	4096
#define AN_HOUR 	3600000
#define SERVER		"server http://localhost:8000/m"
#define CONNECTED	"0 open\n0 log 5: connected: http://localhost:8000/m\n" \
			    "0 < connected\n"
#define WAITS(ms)	#ms " waits for [decoder or encoder of /dir/file.ogg]\n"
#define ANEW(ms, s)	#ms " log 5: nothing to send for " s " seconds;" \
			    " connecting anew: http://localhost:8000/m\n" \
			    #ms " close\n"
#define AFTER_CUT(ms)	#ms " log 5: the last file was cut in the middle;" \
			    " connecting anew: http://localhost:8000/m\n" \
			    #ms " close\n"
#define GIVES_UP	"stream: default: reconnect failed: giving up"
#define NO_TIME(ms)	#ms " log 4: /dir/file.ogg: no playing time found\n"

Suite * sender_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	model_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

static const char *const	 answers[] = {
	"?", "?", "?", "?", "?", "?", "connected", "not connected",
	"ended", "refused", "lost", "on time", "short"
};
static struct sender_libc	 saved_sender;
static struct stream_libshout	 saved_libshout;
static struct imsgbuf		 peer;
static struct imsgbuf		 listener;
static int			 reporter;
static int			 is_heard;
static int			 num_reports;
static int			 num_finishes;
static char			 report[128];
static int			 report_pause;
static int			 tells_reports;
static int			 is_encoded;
static int			 is_at_once;
static int			 deaf;
static int			 feed;
static int			 num_tracks;
static long			 start;
static uint32_t			 most_silent;
static long			 due;
static int			 tells_due;
static const char		*position;
static const char		*tags[6];
static int			 length;
static long			 wall;
static long			 begun;
static size_t			 heard;
static size_t			 num_silent;
static int			 starts_over;
static long			 first_time;
static unsigned char		 last_heard;
static const long		*told;
static size_t			 num_sends;
static int			 num_titles;
static size_t			 stall_at;
static size_t			 fail_at;
static size_t			 fail_again_at;
static int			 num_opens;
static int			 first_failure;
static int			 last_failure;
static int			 other_failure;
static int			 open_has_failed;
static const long		*open_lasts;
static int			 is_known_to_hang;
static int			 cause;
static int			 metadata_error;
static int			 read_errors;
static int			 poll_errors;
static int			 poll_error;
static size_t			 read_most;
static ssize_t			 last_read;
static size_t			 num_read;
static size_t			 num_read_first;
static long			 first_read_at, last_read_at;
static size_t			 num_made;
static size_t			 most_held;

static void
hear_reports_(void)
{
	struct imsg	msg;
	struct ibuf	data;
	int		is_meanwhile;

	script_int_eq(imsgbuf_read(&listener), 1);
	while (1 == imsgbuf_get(&listener, &msg)) {
		if (STREAMER_FINISHED == imsg_get_type(&msg)) {
			num_finishes++;
			script_int_eq((int)imsg_get_id(&msg), 1);
			imsg_free(&msg);
			continue;
		}
		is_meanwhile = STREAMER_MEANWHILE == imsg_get_type(&msg);
		script_int_eq(is_meanwhile ||
		    STREAMER_WAITS == imsg_get_type(&msg), 1);
		script_int_eq(imsg_get_ibuf(&msg, &data), 0);
		(void)snprintf(report, sizeof(report), "%s",
		    (char *)ibuf_data(&data));
		report_pause = (int)imsg_get_id(&msg);
		num_reports++;
		if (tells_reports)
			script_note("%swaits for [%s]",
			    is_meanwhile ? "meanwhile " : "", report);
		imsg_free(&msg);
	}
}

/* How much the channel holds depends on the system, so fill it up. */
static void
stop_hearing_(void)
{
	static const char	filler[65536];
	size_t			len = sizeof(filler);

	is_heard = 0;
	while (0 < len) {
		if (0 >= send(reporter, filler, len, MSG_DONTWAIT))
			len /= 2;
	}
}

static void
hear_all_(void)
{
	struct pollfd	fds;

	fds.fd = listener.fd;
	fds.events = POLLIN;
	while (1 == poll(&fds, 1, 0))
		hear_reports_();
}

static void
expect_report_(int pause, const char *what)
{
	if (!is_heard)
		return;
	hear_reports_();
	script_str_eq(report, what);
	script_int_eq(report_pause, pause);
}

static void
expect_poll_report_(const struct pollfd *input, int timeout)
{
	if (0 < timeout)
		expect_report_(timeout, "the stream process");
	else if (0 > timeout && 0 > input->fd)
		expect_report_(0, "");
	else if (0 > timeout)
		expect_report_(0, NULL == tags[0] || NULL == tags[1] ?
		    "data from standard input" : is_encoded ?
		    "decoder or encoder of /dir/file.ogg" :
		    "data from /dir/file.ogg");
}

static int
open_since_(long began)
{
	expect_report_(is_known_to_hang ? INT_MAX : 0, SERVER);
	num_opens++;
	open_has_failed = other_failure == num_opens ||
	    (first_failure <= num_opens && num_opens <= last_failure);
	is_known_to_hang = open_has_failed && 10000 <= script_now() - began;
	if (open_has_failed) {
		script_note("open fails");
		cause = SHOUTERR_NOCONNECT;
		return (cause);
	}
	script_note("open");
	begun = 0;
	heard = 0;

	return (SHOUTERR_SUCCESS);
}

static int
open_fake_(shout_t *shout)
{
	const long	began = script_now();

	(void)shout;
	if (NULL != open_lasts)
		script_pass(open_lasts[num_opens]);

	return (open_since_(began));
}

static int
errno_fake_(shout_t *shout)
{
	(void)shout;

	return (cause);
}

static int
close_fake_(shout_t *shout)
{
	(void)shout;
	if (!open_has_failed)
		expect_report_(0, SERVER);
	script_note("close");

	return (SHOUTERR_SUCCESS);
}

static int
set_metadata_fake_(shout_t *shout, shout_metadata_t *md)
{
	(void)shout;
	(void)md;
	expect_report_(0, SERVER);
	num_titles++;
	script_note("metadata");

	return (metadata_error);
}

static mdata_t
metadata_(const char *title)
{
	const char	*strings[6];
	char		*data;
	size_t		 len;
	mdata_t 	 md;

	memcpy(strings, tags, sizeof(strings));
	if (NULL != title)
		strings[4] = title;
	data = hooks_pack(&len, length, strings);
	md = mdata_unpack(data, len);
	free(data);

	return (md);
}

/* On the clock of these processes, 0 is 100 s. */
static long long
start_(void)
{
	return (0 != start ? 100000LL + start : 0);
}

static void
play_(size_t bytes, int live)
{
	char	 data[16384];
	int	 fds[2];
	mdata_t  md = NULL != tags[1] ? metadata_(NULL) : NULL;

	memset(data, 'a' + num_tracks++, sizeof(data));
	script_int_eq(pipe(fds), 0);
	script_int_eq(write(fds[1], data, bytes), (ssize_t)bytes);
	if (is_at_once)
		sender_compose_live(&peer, fds[0], most_silent, md);
	else
		script_int_eq(sender_compose_track(&peer, fds[0], most_silent,
		    start_(), position, md), 0);
	mdata_destroy(&md);
	if (live)
		feed = fds[1];
	else
		script_int_eq(close(fds[1]), 0);
}

static void
more_(size_t bytes)
{
	char	data[16384];

	memset(data, 'a' + num_tracks - 1, sizeof(data));
	ck_assert_int_eq((int)write(feed, data, bytes), (int)bytes);
}

static void
play_file_(const char *path, int flags)
{
	mdata_t md = metadata_(NULL);
	int	fd = open(path, flags);

	num_tracks++;
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(sender_compose_track(&peer, fd, most_silent, start_(),
	    position, md), 0);
	mdata_destroy(&md);
}

static void
again_(void)
{
	mdata_t md = NULL != tags[1] ? metadata_(NULL) : NULL;

	ck_assert_int_eq(sender_compose_track(&peer, -1, most_silent, start_(),
	    position, md), 0);
	mdata_destroy(&md);
}

static void
bad_(const char *what)
{
	const char	 no_size[IMSG_HEADER_SIZE] = { 0 };
	uint32_t	 type = SENDER_TRACK;
	const char	 data[] = "8 bytes.position\0a";
	size_t		 len = 8 + strlen("position");
	int		 fd;

	if (0 == strcmp(what, "size")) {
		ck_assert_int_eq((int)write(peer.fd, no_size, sizeof(no_size)),
		    (int)sizeof(no_size));
		return;
	}
	if (0 == strcmp(what, "empty"))
		len = 0;
	if (0 == strcmp(what, "short"))
		len = 7;
	if (0 == strcmp(what, "tags"))
		len += 1 + 1;
	if (0 == strcmp(what, "type"))
		type = SENDER_CONNECTED;
	if (0 == strcmp(what, "metadata"))
		type = SENDER_METADATA;
	if (0 == strcmp(what, "no-metadata")) {
		type = SENDER_METADATA;
		len = 0;
	}
	fd = open("/dev/null", O_RDONLY);
	ck_assert_int_eq(imsg_compose(&peer, type, 0, 0, fd, data, len), 1);
}

static void
lose_track_(int has_tags)
{
	const char	head[] = "8 bytes.position";
	mdata_t 	md = metadata_(NULL);
	size_t		len;
	char		*tail = mdata_pack(md, &len);
	char		*data = xcalloc(sizeof(head) + len, 1);

	memcpy(data, head, sizeof(head));
	memcpy(data + sizeof(head), tail, len);
	ck_assert_int_eq(imsg_compose(&peer, is_at_once ? SENDER_LIVE :
	    SENDER_TRACK, 0, 0, -1, data,
	    sizeof(head) + (has_tags ? len : 0)), 1);
	xfree(data);
	xfree(tail);
	mdata_destroy(&md);
}

static void
hang_up_(void)
{
	(void)imsgbuf_flush(&peer);
	imsgbuf_clear(&peer);
	ck_assert_int_eq(close(peer.fd), 0);
	peer.fd = -1;
}

static void
act_(const char *what)
{
	char		 command[16], arg[32];
	size_t		 bytes;
	mdata_t 	 md;

	arg[0] = '\0';
	ck_assert_int_ge(sscanf(what, "%15s %31s", command, arg), 1);
	bytes = strtoul(arg, NULL, 10);
	if (0 == strcmp(command, "play") || 0 == strcmp(command, "live"))
		play_(bytes, 'l' == command[0]);
	else if (0 == strcmp(command, "more"))
		more_(bytes);
	else if (0 == strcmp(command, "cut")) {
		ck_assert_int_eq(close(feed), 0);
		feed = -1;
	} else if (0 == strcmp(command, "directory"))
		play_file_(BUILDDIR, O_RDONLY);
	else if (0 == strcmp(command, "write-only"))
		play_file_("/dev/null", O_WRONLY);
	else if (0 == strcmp(command, "again"))
		again_();
	else if (0 == strcmp(command, "heard")) {
		is_heard = 1;
		hear_reports_();
		play_(12288, 0);
	} else if (0 == strcmp(command, "update")) {
		md = metadata_(arg);
		sender_compose_metadata(&peer, md);
		mdata_destroy(&md);
	} else if (0 == strcmp(command, "skip"))
		ck_assert_int_eq(imsg_compose(&peer, SENDER_SKIP, 0, 0, -1,
		    NULL, 0), 1);
	else if (0 == strcmp(command, "ask"))
		ck_assert_int_eq(imsg_compose(&peer, SENDER_ASK, 0, 0, -1,
		    NULL, 0), 1);
	else if (0 == strcmp(command, "start"))
		start = atol(arg);
	else if (0 == strcmp(command, "limit"))
		most_silent = (uint32_t)atol(arg);
	else if (0 == strcmp(command, "step"))
		wall += atol(arg);
	else if (0 == strcmp(command, "lost"))
		lose_track_(0 == strcmp(arg, "tags"));
	else if (0 == strcmp(command, "bad"))
		bad_(arg);
	else if (0 == strcmp(command, "deafen"))
		stop_hearing_();
	else if (0 == strcmp(command, "hear"))
		hear_all_();
	else if (0 == strcmp(command, "count"))
		script_note("has read %u", (unsigned int)num_read);
	else if (0 == strcmp(command, "hang-up"))
		hang_up_();
	else
		abort();
	if (0 <= peer.fd)
		ck_assert_int_eq(imsgbuf_flush(&peer), 0);
}

static void
read_due_(struct imsg *msg)
{
	long long	ms;

	if (SENDER_SHORT == imsg_get_type(msg))
		return;
	if (SENDER_NOT_CONNECTED >= imsg_get_type(msg) ||
	    SENDER_ON_TIME == imsg_get_type(msg)) {
		ck_assert_uint_eq(imsg_get_len(msg), 0);
		return;
	}
	ck_assert_int_eq(imsg_get_data(msg, &ms, sizeof(ms)), 0);
	due = 0 != ms ? (long)(ms - 100000) : 0;
	if (tells_due)
		script_note("due %ld", due);
}

static void
note_short_(struct imsg *msg)
{
	long long	ms;
	long		left;

	ck_assert_uint_eq(imsg_get_id(msg), 0);
	ck_assert_int_eq(imsg_get_data(msg, &ms, sizeof(ms)), 0);
	left = (long)(ms - 100000) - script_now();
	if (0 == ms)
		script_note("< short");
	else if (0 > left)
		script_note("< short since %ld", -left);
	else
		script_note("< short for %ld", left);
}

static void
note_answer_(struct imsg *msg)
{
	const char	*answer = answers[imsg_get_type(msg)];

	if (SENDER_SHORT == imsg_get_type(msg))
		note_short_(msg);
	else if (0 == imsg_get_id(msg))
		script_note("< %s", answer);
	else {
		ck_assert_uint_eq(imsg_get_type(msg), SENDER_ENDED);
		script_note("< %s, played", answer);
	}
}

static void
read_answers_(void)
{
	struct pollfd	fds;
	struct imsg	msg;

	if (deaf || 0 > peer.fd)
		return;
	fds.fd = peer.fd;
	fds.events = POLLIN;
	while (1 == poll(&fds, 1, 0)) {
		ck_assert_int_eq(imsgbuf_read(&peer), 1);
		while (1 == imsgbuf_get(&peer, &msg)) {
			ck_assert_uint_ge(imsg_get_type(&msg),
			    SENDER_CONNECTED);
			ck_assert_uint_le(imsg_get_type(&msg), SENDER_SHORT);
			script_event(answers[imsg_get_type(&msg)]);
			note_answer_(&msg);
			read_due_(&msg);
			imsg_free(&msg);
		}
	}
}

static int
poll_fake_(struct pollfd *fds, nfds_t num, int timeout)
{
	script_int_eq((int)num, 2);
	expect_poll_report_(&fds[1], timeout);
	if (0 < poll_errors) {
		poll_errors--;
		errno = poll_error;
		return (-1);
	}

	return (script_poll(fds, num, timeout));
}

static int
send_fake_(shout_t *shout, const unsigned char *data, size_t len)
{
	int	fails;

	(void)shout;
	expect_report_(0, SERVER);
	if (1 == ++num_sends)
		num_read_first = num_read;
	fails = num_sends == fail_at || num_sends == fail_again_at;
	script_note("send%s %u %c", fails ? " fails" : "", (unsigned int)len,
	    data[0]);
	script_int_eq(memcmp(data, &data[1], len - 1), 0);
	if (0 == begun)
		begun = script_now() + wall;
	if (starts_over && last_heard != data[0])
		heard = 0;
	last_heard = data[0];
	if (num_sends > num_silent)
		heard += len;
	if (num_sends == stall_at) {
		script_pass(7000);
		script_note("goes on");
	}

	if (!fails)
		return (SHOUTERR_SUCCESS);
	cause = SHOUTERR_SOCKET;

	return (cause);
}

/*
 * The time of the audio since the first piece, or what "told" says after each
 * piece, by a clock that may step.
 */
static int
delay_fake_(shout_t *shout)
{
	long	ms = (long)(heard * 1000 / BYTES_PER_S) + first_time;

	(void)shout;
	if (0 == heard)
		return (0);
	if (NULL != told)
		ms = told[num_sends - 1];
	if (0 == ms)
		return (0);

	return ((int)(ms - (script_now() + wall - begun)));
}

static unsigned char
made_byte_(size_t i)
{
	return ((unsigned char)(i % 251));
}

static ssize_t
read_fake_(int fd, void *data, size_t len)
{
	size_t	i;

	if (0 < read_errors) {
		errno = 0 == --read_errors ? EAGAIN : EINTR;
		return (-1);
	}
	if (read_most < len)
		len = read_most;
	if (0 == num_made)
		last_read = read(fd, data, len);
	else {
		len = num_made < len ? num_made : len;
		for (i = 0; i < len; i++)
			((unsigned char *)data)[i] = made_byte_(num_read + i);
		num_made -= len;
		last_read = (ssize_t)len;
	}
	if (0 < last_read) {
		num_read += (size_t)last_read;
		last_read_at = script_now();
		if (0 > first_read_at)
			first_read_at = last_read_at;
	}

	return (last_read);
}

static int
send_made_(shout_t *shout, const unsigned char *data, size_t len)
{
	size_t	i, num_wrong = 0;

	(void)shout;
	for (i = 0; i < len; i++)
		num_wrong += made_byte_(heard + i) != data[i];
	ck_assert_uint_eq(num_wrong, 0);
	if (most_held < num_read - heard)
		most_held = num_read - heard;
	if (1 == ++num_sends)
		begun = script_now() + wall;
	heard += len;

	return (SHOUTERR_SUCCESS);
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static const struct script	 other_end = { act_, read_answers_, hang_up_ };

static int
run_with_(const struct script *s, const struct script_step *steps)
{
	struct imsgbuf	channel, worker;
	stream_t	stream;
	int		pair[2], workers[2], ret;

	script_start(s, steps);
	num_reports = 0;
	num_finishes = 0;
	feed = -1;
	num_tracks = 0;
	num_sends = 0;
	num_titles = 0;
	num_opens = 0;
	open_has_failed = 0;
	is_known_to_hang = 0;
	num_read = 0;
	start = 0;
	most_silent = 0;
	wall = 1000000;
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(&peer, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&channel, pair[1]), 0);
	imsgbuf_allow_fdpass(&peer);
	imsgbuf_allow_fdpass(&channel);
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, workers), 0);
	ck_assert_int_eq(fcntl(workers[0], F_SETFL, O_NONBLOCK), 0);
	ck_assert_int_eq(imsgbuf_init(&listener, workers[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&worker, workers[1]), 0);
	reporter = workers[1];
	stream = stream_create(CFG_DEFAULT);

	ret = sender_run(stream, &channel, &worker);

	stream_libshout.shout_close = saved_libshout.shout_close;
	stream_destroy(&stream);
	stream_libshout.shout_close = close_fake_;
	s->look();
	if (is_heard)
		hear_all_();
	if (0 <= peer.fd)
		hang_up_();
	if (0 <= feed)
		ck_assert_int_eq(close(feed), 0);
	imsgbuf_clear(&channel);
	ck_assert_int_eq(close(pair[1]), 0);
	ck_assert_uint_le(imsgbuf_queuelen(&worker), 1);
	imsgbuf_clear(&worker);
	imsgbuf_clear(&listener);
	ck_assert_int_eq(close(workers[0]), 0);
	ck_assert_int_eq(close(workers[1]), 0);

	return (ret);
}

static void
expect_(const struct script_step *steps, int expected_ret, const char *expected)
{
	const int	num_fds = open_fds_();
	const int	ret = run_with_(&other_end, steps);

	ck_assert_str_eq(script_trace(), expected);
	ck_assert_int_eq(ret, expected_ret);
	ck_assert_int_eq(num_finishes, NULL != strstr(expected, GIVES_UP));
	ck_assert_int_eq(open_fds_(), num_fds);
}

static void
use_encoder_(void)
{
	cfg_stream_t	s = cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);

	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(), "E",
	    NULL), 0);
	is_encoded = 1;
}

static void
use_format_(const char *format)
{
	cfg_stream_t	s = cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);

	ck_assert_int_eq(cfg_stream_set_format(s, cfg_get_streams(), format,
	    NULL), 0);
}

START_TEST(test_sender_tracks)
{
	const struct script_step	script[] = {
		{ "connected", "play 10000" },
		{ "ended", "play 100" },
		{ "ended", "play 0" },
		{ "ended", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		expected[] = CONNECTED
	    "0 > play 10000\n0 send 4096 a\n1000 send 4096 a\n"
	    "2000 send 1808 a\n2000 < ended\n"
	    "2000 > play 100\n2441 send 100 b\n2441 < ended\n"
	    "2441 > play 0\n" NO_TIME(2441) "2441 < ended\n"
	    "2441 > play 4096\n2465 send 4096 d\n2465 < ended\n"
	    "2465 > hang-up\n2465 close\n"
	    "2465 log 6: exiting\n";

	expect_(script, 0, expected);
	read_errors = 2;
	poll_errors = 1;
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_live)
{
	const struct script_step	script[] = {
		{ "connected", "live 1000" },
		{ "500", "more 5000" },
		{ "3000", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(script, 0, CONNECTED "0 > live 1000\n500 > more 5000\n"
	    "500 send 4096 a\n3000 > cut\n3000 send 1904 a\n3000 < ended\n"
	    "3000 > hang-up\n3000 close\n"
	    "3000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_at_once)
{
	const struct script_step	script[] = {
		{ "connected", "live 12288" },
		{ "500", "more 4096" },
		{ "600", "more 100" },
		{ "700", "step 20000" },
		{ "700", "more 8092" },
		{ "800", "ask" },
		{ "short", "cut" },
		{ "ended", "live 0" },
		{ "900", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char			expected[] = CONNECTED
	    "0 > live 12288\n0 send 4096 a\n0 send 4096 a\n0 send 4096 a\n"
	    "500 > more 4096\n500 send 4096 a\n600 > more 100\n"
	    "700 > step 20000\n700 > more 8092\n700 send 4096 a\n"
	    "700 send 4096 a\n800 > ask\n800 < short\n800 > cut\n"
	    "800 < ended\n800 due 0\n800 > live 0\n900 > cut\n900 < ended\n"
	    "900 due 0\n900 > hang-up\n900 close\n900 log 6: exiting\n";

	is_at_once = tells_due = 1;
	tags[0] = tags[1] = NULL;
	expect_(script, 0, expected);
	first_time = AN_HOUR;
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_at_once_stuck)
{
	const struct script_step	script[] = {
		{ "connected", "live 8192" },
		{ "1000", "ask" },
		{ "2000", "more 8192" },
		{ "short", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	is_at_once = 1;
	tags[0] = tags[1] = NULL;
	stall_at = 2;
	expect_(script, 0, CONNECTED "0 > live 8192\n0 send 4096 a\n"
	    "0 send 4096 a\n1000 > ask\n2000 > more 8192\n7000 goes on\n"
	    "7000 send 4096 a\n7000 send 4096 a\n7000 < short\n"
	    "7000 > cut\n7000 < ended, played\n7000 > hang-up\n"
	    "7000 close\n7000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_at_once_played)
{
	const struct script_step	script[] = {
		{ "connected", "live 4096" },
		{ "999", "more 4096" },
		{ "999", "cut" },
		{ "ended", "live 4096" },
		{ "1999", "more 4096" },
		{ "1999", "cut" },
		{ "ended", "live 0" },
		{ "5000", "cut" },
		{ "ended", "live 4097" },
		{ "9000", "cut" },
		{ "ended", "live 100" },
		{ "10000", "more 1" },
		{ "15000", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	is_at_once = 1;
	tags[0] = tags[1] = NULL;
	expect_(script, 0, CONNECTED "0 > live 4096\n0 send 4096 a\n"
	    "999 > more 4096\n999 > cut\n999 send 4096 a\n999 < ended\n"
	    "999 > live 4096\n999 send 4096 b\n1999 > more 4096\n"
	    "1999 > cut\n1999 send 4096 b\n1999 < ended, played\n"
	    "1999 > live 0\n5000 > cut\n5000 < ended\n5000 > live 4097\n"
	    "5000 send 4096 d\n9000 > cut\n9000 send 1 d\n9000 < ended\n"
	    "9000 > live 100\n10000 > more 1\n15000 > cut\n"
	    "15000 send 101 e\n15000 < ended, played\n15000 > hang-up\n"
	    "15000 close\n15000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_at_once_reconnect)
{
	const struct script_step	script[] = {
		{ "connected", "live 8192" },
		{ "lost", "cut" },
		{ "6000", "live 8192" },
		{ "6500", "more 4096" },
		{ "6500", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	is_at_once = 1;
	tags[0] = tags[1] = NULL;
	first_time = AN_HOUR;
	fail_at = 2;
	expect_(script, 0, CONNECTED "0 > live 8192\n0 send 4096 a\n"
	    "0 send fails 4096 a\n0 log 4: stream: default: send: localhost\n"
	    "0 close\n0 < lost\n0 > cut\n5000 close\n5000 open\n"
	    "5000 < connected\n"
	    "6000 > live 8192\n6000 send 4096 b\n6000 send 4096 b\n"
	    "6500 > more 4096\n6500 > cut\n6500 send 4096 b\n6500 < ended\n"
	    "6500 > hang-up\n6500 close\n6500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_at_once_silent)
{
	const struct script_step	script[] = {
		{ "connected", "limit 2000" },
		{ "0", "play 4096" },
		{ "1999", "play 4096" },
		{ "3999", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	is_at_once = 1;
	tags[0] = tags[1] = NULL;
	first_time = AN_HOUR;
	expect_(script, 0, CONNECTED "0 > limit 2000\n0 > play 4096\n"
	    "0 send 4096 a\n0 < ended\n1999 > play 4096\n"
	    "1999 send 4096 b\n1999 < ended\n3999 > play 100\n"
	    ANEW(3999, "2.0") "3999 open\n"
	    "3999 < connected\n"
	    "3999 send 100 c\n3999 < ended\n3999 > hang-up\n3999 close\n"
	    "3999 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_at_once_metadata)
{
	const struct script_step	script[] = {
		{ "connected", "live 4096" },
		{ "500", "update x" },
		{ "600", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	is_at_once = 1;
	tags[0] = NULL;
	expect_(script, 0, CONNECTED "0 > live 4096\n0 send 4096 a\n"
	    "500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > cut\n"
	    "600 < ended\n600 > hang-up\n600 close\n"
	    "600 log 6: exiting\n");

	use_format_("mp3");
	expect_(script, 0, CONNECTED "0 > live 4096\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 send 4096 a\n500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > cut\n"
	    "600 < ended\n600 > hang-up\n600 close\n"
	    "600 log 6: exiting\n");

	metadata_error = SHOUTERR_INSANE;
	expect_(script, 0, CONNECTED "0 > live 4096\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n"
	    "0 send 4096 a\n500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 4: shout_set_metadata: error -1\n"
	    "500 log 4: metadata update failed; keeping the current metadata\n"
	    "600 > cut\n600 < ended\n600 > hang-up\n600 close\n"
	    "600 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_skip)
{
	const struct script_step	stalled[] = {
		{ "connected", "live 1000" },
		{ "700", "skip" },
		{ "ended", "cut" },
		{ "700", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	waiting[] = {
		{ "connected", "play 10000" },
		{ "500", "skip" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	without_track[] = {
		{ "connected", "skip" },
		{ "0", "update x" },
		{ "0", "again" },
		{ "10", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(stalled, 0, CONNECTED "0 > live 1000\n700 > skip\n"
	    "700 < ended\n700 > cut\n700 > play 100\n700 send 100 b\n"
	    "700 < ended\n700 > hang-up\n700 close\n"
	    "700 log 6: exiting\n");
	expect_(waiting, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "500 > skip\n500 < ended\n500 > play 100\n1000 send 100 b\n"
	    "1000 < ended\n1000 > hang-up\n1000 close\n"
	    "1000 log 6: exiting\n");
	expect_(without_track, 0, CONNECTED "0 > skip\n0 > update x\n"
	    "0 > again\n10 > play 100\n10 send 100 a\n10 < ended\n"
	    "10 > hang-up\n10 close\n"
	    "10 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_stuck)
{
	const struct script_step	skip[] = {
		{ "connected", "play 10000" },
		{ "3000", "update x" },
		{ "4000", "skip" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	updates[] = {
		{ "connected", "play 9000" },
		{ "3000", "update x" },
		{ "4000", "update y" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "play 10000" },
		{ "3000", "update x" },
		{ "4000", "skip" },
		{ "connected", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	stall_at = 2;
	expect_(skip, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "1000 send 4096 a\n3000 > update x\n4000 > skip\n8000 goes on\n"
	    "8000 < ended\n8000 > play 100\n8000 send 100 b\n8000 < ended\n"
	    "8000 > hang-up\n8000 close\n"
	    "8000 log 6: exiting\n");
	expect_(updates, 0, CONNECTED "0 > play 9000\n0 send 4096 a\n"
	    "1000 send 4096 a\n3000 > update x\n4000 > update y\n"
	    "8000 goes on\n"
	    "8000 log 6: stream metadata: artist=\"Artist\" title=\"y\"\n"
	    "8000 metadata\n8000 log 6: new metadata: Info\n"
	    "8000 send 808 a\n8000 < ended\n8000 > hang-up\n8000 close\n"
	    "8000 log 6: exiting\n");
	fail_at = 2;
	expect_(lost, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "1000 send fails 4096 a\n3000 > update x\n4000 > skip\n"
	    "8000 goes on\n8000 log 4: stream: default: send: localhost\n"
	    "8000 close\n8000 < lost\n8000 close\n8000 open\n"
	    "8000 < connected\n8000 > play 100\n8000 send 100 b\n"
	    "8000 < ended\n8000 > hang-up\n8000 close\n"
	    "8000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_on_time)
{
	const struct script_step	early[] = {
		{ "connected", "play 12288" },
		{ "500", "ask" },
		{ "700", "ask" },
		{ "1500", "skip" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	without_audio[] = {
		{ "connected", "live 4096" },
		{ "1500", "ask" },
		{ "short", "more 100" },
		{ "1500", "ask" },
		{ "short", "more 3996" },
		{ "1500", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	early_without[] = {
		{ "connected", "live 0" },
		{ "100", "ask" },
		{ "short", "more 4096" },
		{ "500", "ask" },
		{ "short", "cut" },
		{ "ended", "start 6500" },
		{ "1000", "live 0" },
		{ "2000", "ask" },
		{ "short", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unread[] = {
		{ "connected", "live 4096" },
		{ "2500", "more 8192" },
		{ "2500", "ask" },
		{ "short", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		{ "connected", "play 8192" },
		{ "3000", "ask" },
		{ "ended", "start 6500" },
		{ "8000", "play 12288" },
		{ "8000", "ask" },
		{ "on time", "skip" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	skipped[] = {
		{ "connected", "play 12288" },
		{ "3000", "ask" },
		{ "4000", "skip" },
		{ "ended", "start 9000" },
		{ "8000", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	without_track[] = {
		{ "connected", "ask" },
		{ "10", "live 0" },
		{ "500", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(early, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "500 > ask\n500 < on time\n700 > ask\n700 < on time\n"
	    "1000 send 4096 a\n1500 > skip\n1500 < ended\n"
	    "1500 > hang-up\n1500 close\n1500 log 6: exiting\n");
	expect_(without_audio, 0, CONNECTED "0 > live 4096\n"
	    "0 send 4096 a\n1500 > ask\n1500 < short since 500\n"
	    "1500 > more 100\n1500 > ask\n1500 < short since 500\n"
	    "1500 > more 3996\n1500 > cut\n1500 send 4096 a\n"
	    "1500 < ended\n1500 > hang-up\n1500 close\n"
	    "1500 log 6: exiting\n");
	expect_(early_without, 0, CONNECTED "0 > live 0\n100 > ask\n"
	    "100 < short\n100 > more 4096\n100 send 4096 a\n500 > ask\n"
	    "500 < short for 600\n500 > cut\n500 < ended\n"
	    "500 > start 6500\n1000 > live 0\n2000 > ask\n"
	    "2000 < short for 4500\n2000 > cut\n" NO_TIME(2000)
	    "2000 < ended\n"
	    "2000 > hang-up\n2000 close\n2000 log 6: exiting\n");
	expect_(unread, 0, CONNECTED "0 > live 4096\n0 send 4096 a\n"
	    "2500 > more 8192\n2500 > ask\n2500 send 4096 a\n"
	    "2500 send 4096 a\n2500 < short for 500\n2500 > cut\n"
	    "2500 < ended\n2500 > hang-up\n2500 close\n"
	    "2500 log 6: exiting\n");
	expect_(without_track, 0, CONNECTED "0 > ask\n10 > live 0\n"
	    "500 > cut\n" NO_TIME(500) "500 < ended\n500 > hang-up\n"
	    "500 close\n500 log 6: exiting\n");
	stall_at = 2;
	expect_(late, 0, CONNECTED "0 > play 8192\n0 send 4096 a\n"
	    "1000 send 4096 a\n3000 > ask\n8000 goes on\n8000 < ended\n"
	    "8000 > start 6500\n8000 > play 12288\n8000 > ask\n"
	    "8000 send 4096 b\n8000 send 4096 b\n8000 < on time\n"
	    "8000 > skip\n8000 < ended\n8000 > hang-up\n8000 close\n"
	    "8000 log 6: exiting\n");
	expect_(skipped, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n3000 > ask\n4000 > skip\n8000 goes on\n"
	    "8000 < ended\n8000 > start 9000\n8000 > play 100\n"
	    "9000 send 100 b\n9000 < ended\n9000 > hang-up\n9000 close\n"
	    "9000 log 6: exiting\n");
}
END_TEST

/* The schedule begins with the first piece, and no delay moves it. */
START_TEST(test_sender_catches_up)
{
	const struct script_step	stuck[] = {
		{ "connected", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	paused[] = {
		{ "2500", "live 8192" },
		{ "6700", "more 4096" },
		{ "6800", "cut" },
		{ "ended", "play 12288" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	stall_at = 2;
	expect_(stuck, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n8000 goes on\n8000 send 4096 a\n"
	    "8000 < ended\n8000 > play 12288\n8000 send 4096 b\n"
	    "8000 send 4096 b\n8000 send 4096 b\n8000 < ended\n"
	    "8000 > play 12288\n8000 send 4096 c\n8000 send 4096 c\n"
	    "8000 send 4096 c\n8000 < ended\n8000 > play 12288\n"
	    "9000 send 4096 d\n10000 send 4096 d\n11000 send 4096 d\n"
	    "11000 < ended\n11000 > hang-up\n11000 close\n"
	    "11000 log 6: exiting\n");
	stall_at = 0;
	expect_(paused, 0, CONNECTED "2500 > live 8192\n2500 send 4096 a\n"
	    "3500 send 4096 a\n6700 > more 4096\n6700 send 4096 a\n"
	    "6800 > cut\n6800 < ended\n6800 > play 12288\n"
	    "6800 send 4096 b\n6800 send 4096 b\n7500 send 4096 b\n"
	    "7500 < ended\n7500 > hang-up\n7500 close\n"
	    "7500 log 6: exiting\n");
}
END_TEST

/* libshout knows no time before the first audio. */
START_TEST(test_sender_late_audio)
{
	const struct script_step	script[] = {
		{ "connected", "live 4096" },
		{ "2500", "more 12288" },
		{ "2600", "cut" },
		{ "ended", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	num_silent = 1;
	expect_(script, 0, CONNECTED "0 > live 4096\n0 send 4096 a\n"
	    "2500 > more 12288\n2500 send 4096 a\n2500 send 4096 a\n"
	    "2500 send 4096 a\n2600 > cut\n2600 < ended\n"
	    "2600 > play 8192\n3000 send 4096 b\n4000 send 4096 b\n"
	    "4000 < ended\n4000 > hang-up\n4000 close\n"
	    "4000 log 6: exiting\n");
}
END_TEST

/* libshout's clock steps, by up to 100 ms unnoticed. */
START_TEST(test_sender_clock_steps)
{
	const struct script_step	large[] = {
		{ "connected", "play 12288" },
		{ "500", "step 101" },
		{ "1500", "step -101" },
		{ "ended", "play 12288" },
		{ "2500", "step 5000" },
		{ "3500", "step -9000" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	small[] = {
		{ "connected", "play 12288" },
		{ "500", "step 100" },
		{ "ended", "play 12288" },
		{ "2500", "step -100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "play 12288" },
		{ "500", "step 5000" },
		{ "connected", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(large, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "500 > step 101\n1000 send 4096 a\n1500 > step -101\n"
	    "2000 send 4096 a\n2000 < ended\n2000 > play 12288\n"
	    "2500 > step 5000\n3000 send 4096 b\n3500 > step -9000\n"
	    "4000 send 4096 b\n5000 send 4096 b\n5000 < ended\n"
	    "5000 > hang-up\n5000 close\n5000 log 6: exiting\n");
	expect_(small, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "500 > step 100\n1000 send 4096 a\n1900 send 4096 a\n"
	    "1900 < ended\n1900 > play 12288\n2500 > step -100\n"
	    "2900 send 4096 b\n4000 send 4096 b\n5000 send 4096 b\n"
	    "5000 < ended\n5000 > hang-up\n5000 close\n"
	    "5000 log 6: exiting\n");
	fail_at = 3;
	expect_(lost, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "500 > step 5000\n1000 send 4096 a\n2000 send fails 4096 a\n"
	    "2000 log 4: stream: default: send: localhost\n2000 close\n"
	    "2000 < lost\n7000 close\n7000 open\n7000 < connected\n"
	    "7000 > play 8192\n7000 send 4096 b\n8000 send 4096 b\n"
	    "8000 < ended\n8000 > hang-up\n8000 close\n"
	    "8000 log 6: exiting\n");
}
END_TEST

/* libshout's time of WebM and Matroska starts over with every file. */
START_TEST(test_sender_time_starts_over)
{
	const struct script_step	four[] = {
		{ "connected", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	three[] = {
		{ "connected", "play 12288" },
		{ "ended", "play 12288" },
		{ "ended", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "play 12288" },
		{ "connected", "play 12288" },
		{ "ended", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	/* The first piece of a file may tell nothing new, or no time at all. */
	const long			over[] = {
		1000, 2000, 3000, 3000, 1000, 2000, 0, 900, 3000, 1000, 2000
	};
	/* In video, time falls a bit within a file. */
	const long			falling[] = {
		1000, 400, 1500, 700, 300, 1500, 700, 1700
	};
	/* The third file seems to go on with the second, which was too short. */
	const long			brief[] = {
		0, 0, 1000, 499, 1000, 1200, 600, 1700
	};

	told = over;
	expect_(four, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n2000 send 4096 a\n2000 < ended\n"
	    "2000 > play 12288\n3000 send 4096 b\n3000 send 4096 b\n"
	    "4000 send 4096 b\n4000 < ended\n4000 > play 12288\n"
	    "5000 send 4096 c\n5000 send 4096 c\n5900 send 4096 c\n"
	    "5900 < ended\n5900 > play 8192\n8000 send 4096 d\n"
	    "9000 send 4096 d\n9000 < ended\n9000 > hang-up\n"
	    "9000 close\n9000 log 6: exiting\n");
	stall_at = 2;
	expect_(four, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n8000 goes on\n8000 send 4096 a\n"
	    "8000 < ended\n8000 > play 12288\n8000 send 4096 b\n"
	    "8000 send 4096 b\n8000 send 4096 b\n8000 < ended\n"
	    "8000 > play 12288\n8000 send 4096 c\n8000 send 4096 c\n"
	    "8000 send 4096 c\n8000 < ended\n8000 > play 8192\n"
	    "8000 send 4096 d\n9000 send 4096 d\n9000 < ended\n"
	    "9000 > hang-up\n9000 close\n9000 log 6: exiting\n");
	stall_at = 0;

	told = falling;
	expect_(three, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n1000 send 4096 a\n1000 < ended\n"
	    "1000 > play 12288\n1500 send 4096 b\n2200 send 4096 b\n"
	    "2200 send 4096 b\n2200 < ended\n2200 > play 8192\n"
	    "3000 send 4096 c\n3700 send 4096 c\n3700 < ended\n"
	    "3700 > hang-up\n3700 close\n3700 log 6: exiting\n");
	told = brief;
	expect_(three, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "0 send 4096 a\n0 send 4096 a\n0 < ended\n"
	    "0 > play 12288\n1000 send 4096 b\n1499 send 4096 b\n"
	    "2000 send 4096 b\n2000 < ended\n2000 > play 8192\n"
	    "2200 send 4096 c\n2200 send 4096 c\n2200 < ended\n"
	    "2200 > hang-up\n2200 close\n2200 log 6: exiting\n");

	told = NULL;
	starts_over = 1;
	fail_at = 3;
	expect_(lost, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send 4096 a\n2000 send fails 4096 a\n"
	    "2000 log 4: stream: default: send: localhost\n2000 close\n"
	    "2000 < lost\n7000 close\n7000 open\n7000 < connected\n"
	    "7000 > play 12288\n7000 send 4096 b\n8000 send 4096 b\n"
	    "9000 send 4096 b\n9000 < ended\n9000 > play 8192\n"
	    "10000 send 4096 c\n11000 send 4096 c\n11000 < ended\n"
	    "11000 > hang-up\n11000 close\n11000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_no_time)
{
	const struct script_step	files[] = {
		{ "connected", "play 8192" },
		{ "ended", "play 8192" },
		{ "ended", "play 4096" },
		{ "ended", "play 4096" },
		{ "ended", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	live[] = {
		{ "connected", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const long			none[] = {
		0, 0, 1000, 5000, 5009, 5019, 4900
	};

	told = none;
	tells_due = 1;
	expect_(files, 0, CONNECTED "0 > play 8192\n0 send 4096 a\n"
	    "0 send 4096 a\n" NO_TIME(0) "0 < ended\n0 due 0\n"
	    "0 > play 8192\n0 send 4096 b\n1000 send 4096 b\n"
	    "1000 < ended\n1000 due 5000\n1000 > play 4096\n"
	    "5000 send 4096 c\n" NO_TIME(5000) "5000 < ended\n5000 due 0\n"
	    "5000 > play 4096\n5009 send 4096 d\n5009 < ended\n"
	    "5009 due 5019\n5009 > play 4096\n5019 send 4096 e\n"
	    NO_TIME(5019) "5019 < ended\n5019 due 0\n5019 > hang-up\n"
	    "5019 close\n5019 log 6: exiting\n");
	tags[0] = NULL;
	expect_(live, 0, CONNECTED "0 > play 8192\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 send 4096 a\n0 send 4096 a\n0 < ended\n"
	    "0 due 0\n0 > hang-up\n0 close\n0 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_start)
{
	const struct script_step	later[] = {
		{ "connected", "play 8192" },
		{ "ended", "start 2500" },
		{ "1000", "play 8192" },
		{ "ended", "start 3700" },
		{ "3500", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "connected", "start 700" },
		{ "0", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	past[] = {
		{ "2000", "start 700" },
		{ "2000", "play 12288" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unknown[] = {
		{ "connected", "play 0" },
		{ "ended", "play 100" },
		{ "ended", "start 700" },
		{ "0", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	skipped[] = {
		{ "connected", "start 700" },
		{ "0", "play 4096" },
		{ "300", "skip" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	again[] = {
		{ "connected", "play 8192" },
		{ "500", "start 300" },
		{ "500", "again" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "play 12288" },
		{ "connected", "start 6500" },
		{ "1000", "play 8192" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	tells_due = 1;
	expect_(later, 0, CONNECTED "0 > play 8192\n0 send 4096 a\n"
	    "1000 send 4096 a\n1000 < ended\n1000 due 2000\n"
	    "1000 > start 2500\n1000 > play 8192\n2500 send 4096 b\n"
	    "3500 send 4096 b\n3500 < ended\n3500 due 4500\n"
	    "3500 > start 3700\n3500 > play 4096\n3700 send 4096 c\n"
	    "3700 < ended\n3700 due 4700\n3700 > hang-up\n3700 close\n"
	    "3700 log 6: exiting\n");
	expect_(first, 0, CONNECTED "0 > start 700\n0 > play 8192\n"
	    "700 send 4096 a\n1700 send 4096 a\n1700 < ended\n"
	    "1700 due 2700\n1700 > hang-up\n1700 close\n"
	    "1700 log 6: exiting\n");
	expect_(past, 0, CONNECTED "2000 > start 700\n2000 > play 12288\n"
	    "2000 send 4096 a\n2000 send 4096 a\n2700 send 4096 a\n"
	    "2700 < ended\n2700 due 3700\n2700 > hang-up\n2700 close\n"
	    "2700 log 6: exiting\n");
	expect_(skipped, 0, CONNECTED "0 > start 700\n0 > play 4096\n"
	    "300 > skip\n300 < ended\n300 due 700\n300 > hang-up\n"
	    "300 close\n300 log 6: exiting\n");
	num_silent = 2;
	expect_(unknown, 0, CONNECTED "0 > play 0\n" NO_TIME(0)
	    "0 < ended\n0 due 0\n"
	    "0 > play 100\n0 send 100 b\n" NO_TIME(0) "0 < ended\n0 due 0\n"
	    "0 > start 700\n0 > play 100\n700 send 100 c\n" NO_TIME(700)
	    "700 < ended\n700 due 0\n700 > hang-up\n700 close\n"
	    "700 log 6: exiting\n");
	num_silent = 0;
	expect_(again, 0, CONNECTED "0 > play 8192\n0 send 4096 a\n"
	    "500 > start 300\n500 > again\n1000 send 4096 a\n"
	    "1000 < ended\n1000 due 2000\n1000 > hang-up\n1000 close\n"
	    "1000 log 6: exiting\n");
	fail_at = 2;
	expect_(lost, 0, CONNECTED "0 > play 12288\n0 send 4096 a\n"
	    "1000 send fails 4096 a\n"
	    "1000 log 4: stream: default: send: localhost\n1000 close\n"
	    "1000 < lost\n1000 due 0\n6000 close\n6000 open\n"
	    "6000 < connected\n"
	    "6000 > start 6500\n6000 > play 8192\n6500 send 4096 b\n"
	    "7500 send 4096 b\n7500 < ended\n7500 due 8500\n"
	    "7500 > hang-up\n7500 close\n7500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_metadata)
{
	const struct script_step	script[] = {
		{ "connected", "play 5000" },
		{ "500", "update x" },
		{ "600", "update x" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		refused[] = CONNECTED "0 > play 5000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n"
	    "0 send 4096 a\n500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 4: shout_set_metadata: error -1\n"
	    "500 log 4: metadata update failed; keeping the current metadata\n"
	    "600 > update x\n"
	    "600 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "600 metadata\n600 log 4: shout_set_metadata: error -1\n"
	    "600 log 4: metadata update failed; keeping the current metadata\n"
	    "1000 send 904 a\n1000 < ended\n1000 > play 100\n"
	    "1000 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "1000 metadata\n1000 log 4: shout_set_metadata: error -1\n"
	    "1220 send 100 b\n1220 < ended\n1220 > hang-up\n1220 close\n"
	    "1220 log 6: exiting\n";

	/* Files in other formats than MP3 carry their own. */
	expect_(script, 0, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > update x\n"
	    "1000 send 904 a\n1000 < ended\n1000 > play 100\n1220 send 100 b\n"
	    "1220 < ended\n1220 > hang-up\n1220 close\n"
	    "1220 log 6: exiting\n");

	use_format_("mp3");
	expect_(script, 0, CONNECTED "0 > play 5000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 send 4096 a\n500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > update x\n"
	    "1000 send 904 a\n1000 < ended\n1000 > play 100\n"
	    "1000 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "1000 metadata\n1220 send 100 b\n1220 < ended\n"
	    "1220 > hang-up\n1220 close\n"
	    "1220 log 6: exiting\n");

	metadata_error = SHOUTERR_INSANE;
	expect_(script, 0, refused);
}
END_TEST

START_TEST(test_sender_stdin)
{
	const struct script_step	script[] = {
		{ "connected", "live 6000" },
		{ "400", "again" },
		{ "1500", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	refused[] = {
		{ "connected", "play 6000" },
		{ "refused", "play 100" },
		{ "refused", "hang-up" },
		{ NULL, NULL }
	};

	tags[0] = NULL;
	expect_(script, 0, CONNECTED "0 > live 6000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 send 4096 a\n400 > again\n"
	    "400 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "400 metadata\n1500 > cut\n1500 send 1904 a\n1500 < ended\n"
	    "1500 > hang-up\n1500 close\n"
	    "1500 log 6: exiting\n");

	metadata_error = SHOUTERR_INSANE;
	expect_(refused, 0, CONNECTED "0 > play 6000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n0 < refused\n"
	    "0 > play 100\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n0 < refused\n"
	    "0 > hang-up\n0 close\n"
	    "0 log 6: exiting\n");

	tags[1] = NULL;
	expect_(script, 0, CONNECTED "0 > live 6000\n0 send 4096 a\n"
	    "400 > again\n1500 > cut\n1500 send 1904 a\n1500 < ended\n"
	    "1500 > hang-up\n1500 close\n"
	    "1500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_reconnect)
{
	const struct script_step	script[] = {
		{ "connected", "play 9000" },
		{ "3400", "skip" },
		{ "4700", "update x" },
		{ "connected", "play 5000" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	gone[] = {
		{ "connected", "play 9000" },
		{ "17000", "hang-up" },
		{ NULL, NULL }
	};
	const char		lost[] = CONNECTED "0 > play 9000\n"
	    "0 send 4096 a\n1000 send fails 4096 a\n"
	    "1000 log 4: stream: default: send: localhost\n1000 close\n"
	    "1000 < lost\n";
	const char		failed[] = "6000 close\n6000 open fails\n"
	    "6000 log 4: stream: default: connect: [localhost]:8000\n"
	    "16000 close\n16000 open fails\n";
	char			expected[4096];

	fail_at = 2;
	first_failure = 2;
	last_failure = 3;
	(void)snprintf(expected, sizeof(expected), "%s%s%s%s", lost,
	    "3400 > skip\n4700 > update x\n", failed,
	    "36000 close\n36000 open\n36000 < connected\n"
	    "36000 > play 5000\n36000 send 4096 b\n37000 send 904 b\n"
	    "37000 < ended\n37000 > hang-up\n37000 close\n"
	    "37000 log 6: exiting\n");
	expect_(script, 0, expected);

	(void)snprintf(expected, sizeof(expected), "%s%s%s", lost, failed,
	    "17000 > hang-up\n17000 close\n17000 log 6: exiting\n");
	expect_(gone, 0, expected);
}
END_TEST

START_TEST(test_sender_back_off)
{
	const struct script_step	script[] = {
		{ "connected", "play 4096" },
		{ "5000", "play 4096" },
		{ "connected", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const long			waits[] = { 0, 5, 10, 20, 40, 60 };
	char				expected[8192];
	size_t				len;
	long				at = 5000;
	int				i;

	fail_at = 2;
	first_failure = 2;
	last_failure = 25;
	len = (size_t)snprintf(expected, sizeof(expected), "%s",
	    CONNECTED "0 > play 4096\n0 send 4096 a\n0 < ended\n"
	    "5000 > play 4096\n5000 send fails 4096 b\n"
	    "5000 log 4: stream: default: send: localhost\n5000 close\n"
	    "5000 < lost\n");
	for (i = 1; i <= 24; i++) {
		at += 1000 * waits[6 < i ? 5 : i - 1];
		len += (size_t)snprintf(expected + len, sizeof(expected) - len,
		    "%ld close\n%ld open fails\n%s", at, at, 1 == i ?
		    "5000 log 4: stream: default: connect: [localhost]:8000\n" :
		    14 == i ? "620000 log 5: stream: default: still down after "
		    "10 minutes and 14 attempts\n" :
		    24 == i ? "1220000 log 5: stream: default: still down after "
		    "20 minutes and 24 attempts\n" : "");
	}
	(void)snprintf(expected + len, sizeof(expected) - len, "%s",
	    "1280000 close\n1280000 open\n1280000 < connected\n"
	    "1280000 > play 4096\n1280000 send 4096 c\n1280000 < ended\n"
	    "1280000 > hang-up\n1280000 close\n1280000 log 6: exiting\n");
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_backs_off_anew)
{
	const struct script_step	script[] = {
		{ "connected", "play 4096" },
		{ "connected", "play 4096" },
		{ "19999", "play 4096" },
		{ "connected", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	fail_at = 1;
	fail_again_at = 3;
	first_failure = last_failure = 2;
	other_failure = 4;
	expect_(script, 0, CONNECTED "0 > play 4096\n0 send fails 4096 a\n"
	    "0 log 4: stream: default: send: localhost\n0 close\n0 < lost\n"
	    "5000 close\n5000 open fails\n"
	    "5000 log 4: stream: default: connect: [localhost]:8000\n"
	    "15000 close\n15000 open\n15000 < connected\n"
	    "15000 > play 4096\n15000 send 4096 b\n15000 < ended\n"
	    "19999 > play 4096\n19999 send fails 4096 c\n"
	    "19999 log 4: stream: default: send: localhost\n19999 close\n"
	    "19999 < lost\n24999 close\n24999 open fails\n"
	    "24999 log 4: stream: default: connect: [localhost]:8000\n"
	    "34999 close\n34999 open\n34999 < connected\n"
	    "34999 > play 4096\n34999 send 4096 d\n34999 < ended\n"
	    "34999 > hang-up\n34999 close\n34999 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_gives_up)
{
	const struct script_step	script[] = {
		{ "connected", "play 9000" },
		{ NULL, NULL }
	};
	cfg_server_t		server = cfg_server_list_get(cfg_get_servers(),
				    CFG_DEFAULT);

	ck_assert_int_eq(cfg_server_set_reconnect_attempts(server,
	    cfg_get_servers(), "2", NULL), 0);
	fail_at = 1;
	first_failure = 2;
	last_failure = 3;
	expect_(script, 0, CONNECTED "0 > play 9000\n0 send fails 4096 a\n"
	    "0 log 4: stream: default: send: localhost\n0 close\n0 < lost\n"
	    "5000 close\n5000 open fails\n"
	    "5000 log 4: stream: default: connect: [localhost]:8000\n"
	    "15000 close\n15000 open fails\n"
	    "15000 log 4: " GIVES_UP "\n15000 close\n"
	    "15000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_tells_attempts)
{
	const struct script_step	script[] = {
		{ "connected", "play 4096" },
		{ "connected", "hang-up" },
		{ NULL, NULL }
	};
	cfg_server_t		server = cfg_server_list_get(cfg_get_servers(),
				    CFG_DEFAULT);

	log_set_verbosity(3);
	fail_at = 1;
	first_failure = last_failure = 2;
	ck_assert_int_eq(run_with_(&other_end, script), 0);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n5000 log 7: reconnect: localhost: attempt #1 ...\n"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n15000 log 7: reconnect: localhost: attempt #2 ...\n"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n15000 log 7: reconnect: localhost: success\n"), NULL);

	ck_assert_int_eq(cfg_server_set_reconnect_attempts(server,
	    cfg_get_servers(), "2", NULL), 0);
	ck_assert_int_eq(run_with_(&other_end, script), 0);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n15000 log 7: reconnect: localhost: attempt #2/2 ...\n"), NULL);
}
END_TEST

/* libshout can't tell that a server has dropped a silent connection. */
START_TEST(test_sender_silent)
{
	const struct script_step	script[] = {
		{ "connected", "limit 2000" },
		{ "1999", "play 4096" },
		{ "4998", "play 4096" },
		{ "6998", "start 5000" },
		{ "6998", "play 12288" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	at_first[] = {
		{ "connected", "limit 2000" },
		{ "2000", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	alone[] = {
		{ "connected", "play 100" },
		{ "60000", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "limit 6000" },
		{ "0", "play 100" },
		{ "20999", "play 100" },
		{ "26999", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	tells_due = 1;
	expect_(script, 0, CONNECTED "0 > limit 2000\n1999 > play 4096\n"
	    "1999 send 4096 a\n1999 < ended\n1999 due 2999\n"
	    "4998 > play 4096\n4998 send 4096 b\n4998 < ended\n"
	    "4998 due 3999\n6998 > start 5000\n6998 > play 12288\n"
	    ANEW(6998, "2.0") "6998 open\n"
	    "6998 < connected\n"
	    "6998 send 4096 c\n6998 send 4096 c\n7000 send 4096 c\n"
	    "7000 < ended\n7000 due 8000\n7000 > hang-up\n7000 close\n"
	    "7000 log 6: exiting\n");
	expect_(at_first, 0, CONNECTED "0 > limit 2000\n2000 > play 100\n"
	    ANEW(2000, "2.0") "2000 open\n"
	    "2000 < connected\n"
	    "2000 send 100 a\n2000 < ended\n2000 due 2024\n"
	    "2000 > hang-up\n2000 close\n2000 log 6: exiting\n");
	expect_(alone, 0, CONNECTED "0 > play 100\n0 send 100 a\n"
	    "0 < ended\n0 due 24\n60000 > play 100\n60000 send 100 b\n"
	    "60000 < ended\n60000 due 48\n60000 > hang-up\n60000 close\n"
	    "60000 log 6: exiting\n");
	fail_at = 1;
	first_failure = last_failure = 2;
	expect_(lost, 0, CONNECTED "0 > limit 6000\n0 > play 100\n"
	    "0 send fails 100 a\n0 log 4: stream: default: send: localhost\n"
	    "0 close\n0 < lost\n0 due 0\n5000 close\n5000 open fails\n"
	    "5000 log 4: stream: default: connect: [localhost]:8000\n"
	    "15000 close\n15000 open\n15000 < connected\n"
	    "20999 > play 100\n20999 send 100 b\n20999 < ended\n"
	    "20999 due 21023\n26999 > play 100\n"
	    "26999 send 100 c\n26999 < ended\n26999 due 21047\n"
	    "26999 > hang-up\n26999 close\n26999 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_silent_until_due)
{
	const struct script_step	just_not[] = {
		{ "connected", "limit 2000" },
		{ "500", "start 1999" },
		{ "500", "play 4096" },
		{ "ended", "start 4998" },
		{ "1999", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	too_late[] = {
		{ "connected", "limit 2000" },
		{ "500", "start 2000" },
		{ "500", "play 4096" },
		{ "ended", "start 5000" },
		{ "2000", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(just_not, 0, CONNECTED "0 > limit 2000\n500 > start 1999\n"
	    "500 > play 4096\n1999 send 4096 a\n1999 < ended\n"
	    "1999 > start 4998\n1999 > play 4096\n4998 send 4096 b\n"
	    "4998 < ended\n4998 > hang-up\n4998 close\n"
	    "4998 log 6: exiting\n");
	expect_(too_late, 0, CONNECTED "0 > limit 2000\n500 > start 2000\n"
	    "500 > play 4096\n" ANEW(500, "2.0") "500 open\n"
	    "500 < connected\n"
	    "2000 send 4096 a\n2000 < ended\n2000 > start 5000\n"
	    "2000 > play 4096\n" ANEW(2000, "2.0") "2000 open\n"
	    "2000 < connected\n"
	    "5000 send 4096 b\n5000 < ended\n5000 > hang-up\n5000 close\n"
	    "5000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_silent_in_vain)
{
	const struct script_step	script[] = {
		{ "connected", "limit 2000" },
		{ "2000", "start 1900" },
		{ "2000", "play 5000" },
		{ "3000", "update x" },
		{ "connected", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		expected[] = CONNECTED "0 > limit 2000\n"
	    "2000 > start 1900\n2000 > play 5000\n" ANEW(2000, "2.0")
	    "2000 open fails\n"
	    "2000 log 4: stream: default: connect: [localhost]:8000\n";
	cfg_server_t		server = cfg_server_list_get(cfg_get_servers(),
				    CFG_DEFAULT);
	char			all[4096];

	tells_due = 1;
	first_failure = last_failure = 2;
	(void)snprintf(all, sizeof(all), "%s%s", expected,
	    "2000 < lost\n2000 due 0\n3000 > update x\n"
	    "7000 close\n7000 open\n7000 < connected\n"
	    "7000 > play 100\n7000 send 100 b\n7000 < ended\n"
	    "7000 due 1924\n7000 > hang-up\n7000 close\n"
	    "7000 log 6: exiting\n");
	expect_(script, 0, all);

	ck_assert_int_eq(cfg_server_set_reconnect_attempts(server,
	    cfg_get_servers(), "1", NULL), 0);
	(void)snprintf(all, sizeof(all), "%s%s", expected,
	    "2000 log 4: " GIVES_UP "\n2000 close\n"
	    "2000 log 6: exiting\n2000 < lost\n2000 due 0\n");
	expect_(script, 0, all);
}
END_TEST

START_TEST(test_sender_silent_metadata)
{
	const struct script_step	script[] = {
		{ "connected", "limit 2000" },
		{ "2000", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	use_format_("mp3");
	expect_(script, 0, CONNECTED "0 > limit 2000\n2000 > play 100\n"
	    ANEW(2000, "2.0") "2000 open\n"
	    "2000 < connected\n"
	    "2000 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "2000 metadata\n2000 send 100 a\n2000 < ended\n2000 > hang-up\n"
	    "2000 close\n2000 log 6: exiting\n");
}
END_TEST

static const struct {
	const char	*format;
	int		 has_sizes;
} containers[] = {
	{ "webm", 1 },
	{ "matroska", 1 },
	{ "ogg", 0 },
	{ "mp3", 0 }
};

#define NUM_CONTAINERS	((int)(sizeof(containers) / sizeof(containers[0])))

/* libshout reads the next file as the rest of the frame that was cut. */
START_TEST(test_sender_cut_file)
{
	const struct script_step	cut[] = {
		{ "connected", "limit 9000" },
		{ "0", "play 5000" },
		{ "500", "skip" },
		{ "ended", "play 5000" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	alone[] = {
		{ "connected", "play 5000" },
		{ "500", "skip" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unsent[] = {
		{ "connected", "limit 9000" },
		{ "0", "live 100" },
		{ "500", "skip" },
		{ "ended", "cut" },
		{ "500", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "connected", "limit 9000" },
		{ "0", "play 9000" },
		{ "connected", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	use_format_(containers[_i].format);
	tags[1] = NULL;
	tells_due = 1;
	ck_assert_int_eq(run_with_(&other_end, cut), 0);
	ck_assert_int_eq(num_opens, containers[_i].has_sizes ? 2 : 1);
	if (containers[_i].has_sizes)
		ck_assert_ptr_ne(strstr(script_trace(), "\n500 < ended\n"
		    "500 due 0\n500 > play 5000\n" AFTER_CUT(500) "500 open\n"
		    "500 < connected\n500 send 4096 b\n"), NULL);
	else
		ck_assert_ptr_ne(strstr(script_trace(), "\n500 < ended\n"
		    "500 due 1000\n"), NULL);
	ck_assert_int_eq((int)num_sends, 4);

	ck_assert_int_eq(run_with_(&other_end, alone), 0);
	ck_assert_int_eq(num_opens, 1);
	ck_assert_int_eq(run_with_(&other_end, unsent), 0);
	ck_assert_int_eq(num_opens, 1);
	fail_at = 2;
	ck_assert_int_eq(run_with_(&other_end, lost), 0);
	ck_assert_int_eq(num_opens, 2);
	ck_assert_ptr_eq(strstr(script_trace(), "connecting anew"), NULL);
}
END_TEST

#define FIRST_FAILS	"0 open fails\n0 log 4: stream: default: connect:" \
			    " [localhost]:8000\n"

START_TEST(test_sender_never_connects)
{
	const struct script_step	script[] = { { NULL, NULL } };
	cfg_server_list_t		servers = cfg_get_servers();
	cfg_server_t			server = cfg_server_list_get(servers,
					    CFG_DEFAULT);

	first_failure = 1;
	last_failure = 3;
	ck_assert_int_eq(cfg_server_set_reconnect_attempts(server, servers,
	    "1", NULL), 0);
	expect_(script, 0, FIRST_FAILS "0 log 4: " GIVES_UP "\n");

	ck_assert_int_eq(cfg_server_set_reconnect_attempts(server, servers,
	    "3", NULL), 0);
	expect_(script, 0, FIRST_FAILS "0 < not connected\n"
	    "5000 close\n5000 open fails\n15000 close\n15000 open fails\n"
	    "15000 log 4: " GIVES_UP "\n15000 close\n"
	    "15000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_connects_late)
{
	const struct script_step	script[] = {
		{ "connected", "play 4096" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	gone[] = {
		{ "3000", "hang-up" },
		{ NULL, NULL }
	};

	first_failure = 1;
	last_failure = 14;
	expect_(script, 0, FIRST_FAILS "0 < not connected\n"
	    "5000 close\n5000 open fails\n15000 close\n15000 open fails\n"
	    "35000 close\n35000 open fails\n75000 close\n75000 open fails\n"
	    "135000 close\n135000 open fails\n"
	    "195000 close\n195000 open fails\n"
	    "255000 close\n255000 open fails\n"
	    "315000 close\n315000 open fails\n"
	    "375000 close\n375000 open fails\n"
	    "435000 close\n435000 open fails\n"
	    "495000 close\n495000 open fails\n"
	    "555000 close\n555000 open fails\n"
	    "615000 close\n615000 open fails\n"
	    "615000 log 5: stream: default: still down after 10 minutes and 14 "
	    "attempts\n675000 close\n675000 open\n675000 < connected\n"
	    "675000 > play 4096\n675000 send 4096 a\n675000 < ended\n"
	    "675000 > hang-up\n675000 close\n675000 log 6: exiting\n");

	expect_(gone, 0, FIRST_FAILS "0 < not connected\n3000 > hang-up\n"
	    "3000 close\n3000 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_unanswered)
{
	const struct script_step	script[] = {
		{ "connected", "play 4096" },
		{ "connected", "hang-up" },
		{ NULL, NULL }
	};
	const long		after_refusal[] = {
		0, 10000, 9999, 13000, 0, 10000, 10000, 9999
	};
	const long		from_the_start[] = {
		10000, 0, 9999, 9999, 10000, 9999, 0, 9999
	};

	first_failure = 1;
	last_failure = 6;
	fail_at = 1;
	open_lasts = after_refusal;
	ck_assert_int_eq(run_with_(&other_end, script), 0);
	ck_assert_int_eq(num_opens, 8);

	open_lasts = from_the_start;
	ck_assert_int_eq(run_with_(&other_end, script), 0);
	ck_assert_int_eq(num_opens, 8);
}
END_TEST

START_TEST(test_sender_long_names)
{
	const struct script_step	script[] = {
		{ "connected", "hang-up" },
		{ NULL, NULL }
	};
	const cfg_server_t		server = cfg_server_list_get(
					    cfg_get_servers(), CFG_DEFAULT);
	const cfg_stream_t		s = cfg_stream_list_get(
					    cfg_get_streams(), CFG_DEFAULT);
	char				host[201], mountpoint[601];
	char				expected[1024];

	memset(host, 'h', sizeof(host) - 1);
	host[sizeof(host) - 1] = '\0';
	memset(mountpoint, 'm', sizeof(mountpoint) - 1);
	mountpoint[0] = '/';
	mountpoint[sizeof(mountpoint) - 1] = '\0';
	ck_assert_int_eq(cfg_server_set_hostname(server, cfg_get_servers(),
	    host, NULL), 0);
	ck_assert_int_eq(cfg_server_set_port(server, cfg_get_servers(),
	    "65535", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(s, cfg_get_streams(),
	    mountpoint, NULL), 0);

	is_heard = 0;
	ck_assert_int_eq(run_with_(&other_end, script), 0);
	(void)snprintf(expected, sizeof(expected),
	    "\n0 log 5: connected: http://%s:65535%s\n", host, mountpoint);
	ck_assert_ptr_ne(strstr(script_trace(), expected), NULL);
}
END_TEST

START_TEST(test_sender_invalid)
{
	const char *const	bad[] = {
		"bad type", "bad empty", "bad short", "bad unterminated",
		"bad tags",
		"bad metadata", "bad no-metadata", "bad size"
	};
	struct script_step		script[3];
	char			expected[1024];
	size_t			i;

	memset(script, 0, sizeof(script));
	script[0].when = "connected";
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		script[0].what = bad[i];
		(void)snprintf(expected, sizeof(expected), CONNECTED "0 > %s\n"
		    "0 log 3: the intake process sent an invalid message\n"
		    "0 close\n0 log 6: exiting\n", bad[i]);
		expect_(script, 1, expected);
	}

	script[0].what = "play 5000";
	script[1].when = "500";
	script[1].what = "play 100";
	expect_(script, 1, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > play 100\n"
	    "500 log 3: the intake process sent an invalid message\n"
	    "500 close\n"
	    "500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_track_lost)
{
	struct script_step	script[] = {
		{ "connected", "play 100" },
		{ "ended", "lost tags" },
		{ NULL, NULL }
	};
	const char		format[] = CONNECTED "0 > play 100\n"
	    "0 send 100 a\n0 < ended\n0 > %s\n0 log 3: %s: %s\n0 close\n"
	    "0 log 6: exiting\n";
	char			expected[1024];

	(void)snprintf(expected, sizeof(expected), format, "lost tags",
	    "/dir/file.ogg", strerror(EMFILE));
	expect_(script, 1, expected);

	tags[0] = tags[1] = tags[4] = NULL;
	(void)snprintf(expected, sizeof(expected), format, "lost tags",
	    "standard input", strerror(EMFILE));
	expect_(script, 1, expected);
	script[1].what = "lost";
	(void)snprintf(expected, sizeof(expected), format, "lost",
	    "standard input", strerror(EMFILE));
	expect_(script, 1, expected);
	is_at_once = 1;
	expect_(script, 1, expected);
}
END_TEST

START_TEST(test_sender_goes_on_with_nothing)
{
	const struct script_step	script[] = {
		{ "connected", "again" },
		{ "500", "hang-up" },
		{ NULL, NULL }
	};

	expect_(script, 0, CONNECTED "0 > again\n500 > hang-up\n500 close\n"
	    "500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_poll_fails)
{
	const struct script_step	script[] = {
		{ "connected", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct {
		int	error, reason;
	}				fatal[] = {
		{ EINVAL, EMFILE }, { ENOMEM, ENOMEM }
	};
	char				expected[1024];
	size_t				i;

	for (i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++) {
		poll_errors = 1;
		poll_error = fatal[i].error;
		(void)snprintf(expected, sizeof(expected), "0 open\n"
		    "0 log 5: connected: http://localhost:8000/m\n"
		    "0 log 3: poll: %s\n0 close\n0 log 6: exiting\n"
		    "0 < connected\n", strerror(fatal[i].reason));
		expect_(script, 1, expected);
	}
	poll_errors = 2;
	poll_error = EAGAIN;
	expect_(script, 0, CONNECTED "0 > play 100\n0 send 100 a\n0 < ended\n"
	    "0 > hang-up\n0 close\n0 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_hang_up)
{
	const struct script_step	script[] = {
		{ "connected", "play 5000" },
		{ "500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unread[] = {
		{ "0", "play 5000" },
		{ "500", "hang-up" },
		{ NULL, NULL }
	};

	expect_(script, 0, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > hang-up\n500 close\n"
	    "500 log 6: exiting\n");
	deaf = 1;
	expect_(unread, 0, "0 open\n"
	    "0 log 5: connected: http://localhost:8000/m\n"
	    "0 > play 5000\n0 send 4096 a\n500 > hang-up\n500 close\n"
	    "500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_read_fails)
{
	struct script_step	script[] = {
		{ "connected", "directory" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	char		expected[1024];

	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > directory\n"
	    "0 log 3: /dir/file.ogg: %s\n" NO_TIME(0) "0 < ended\n"
	    "0 > hang-up\n0 close\n"
	    "0 log 6: exiting\n",
	    strerror(EISDIR));
	expect_(script, 0, expected);

	script[0].what = "write-only";
	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > write-only\n"
	    "0 log 3: /dir/file.ogg: %s\n" NO_TIME(0) "0 < ended\n"
	    "0 > hang-up\n0 close\n"
	    "0 log 6: exiting\n",
	    strerror(EBADF));
	expect_(script, 0, expected);

	tags[0] = NULL;
	expect_(script, 0, CONNECTED "0 > write-only\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n"
	    "0 log 5: no (more) data available on standard input\n"
	    "0 < ended\n0 > hang-up\n0 close\n"
	    "0 log 6: exiting\n");

	script[0].what = "directory";
	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > directory\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 3: standard input: %s\n0 < ended\n"
	    "0 > hang-up\n0 close\n0 log 6: exiting\n",
	    strerror(EISDIR));
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_status)
{
	const struct script_step	script[] = {
		{ "connected", "play 5000" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		expected[] = CONNECTED "0 > play 5000\n"
	    "0 send 4096 a\n1000 send 904 a\n1000 < ended\n1000 > play 100\n"
	    "1220 send 100 b\n1220 < ended\n1220 > hang-up\n1220 close\n"
	    "1220 log 6: exiting\n";

	hooks_capture_stdout(OUTPUT);
	expect_(script, 0, expected);
	ck_assert_str_eq(hooks_stdout(OUTPUT), "");

	ck_assert_int_eq(cfg_set_program_rtstatus_output(1, NULL), 0);
	position = "   1/2   ";
	length = 61;
	hooks_capture_stdout(OUTPUT);
	expect_(script, 0, expected);
	ck_assert_str_eq(hooks_stdout(OUTPUT),
	    "  [   1/2   ]  [ 0h00m00s/0h01m01s]                   \r"
	    "  [   1/2   ]  [ 0h00m01s/0h01m01s]  [   40.00 kbps]  \r"
	    "  [   1/2   ]  [ 0h00m00s/0h01m01s]                   \r");

	tags[1] = NULL;
	position = "";
	hooks_capture_stdout(OUTPUT);
	expect_(script, 0, expected);
	ck_assert_str_eq(hooks_stdout(OUTPUT),
	    "  [ 0h00m00s]                   \r"
	    "  [ 0h00m01s]  [   40.00 kbps]  \r"
	    "  [ 0h00m00s]                   \r");
}
END_TEST

START_TEST(test_sender_worker_stopped)
{
	struct script_step	steps[NUM_TRACKS + 4];
	const struct script_step	waits[] = {
		{ "connected", "deafen" },
		{ "0", "live 0" },
		{ "1500", "update x" },
		{ "3000", "hang-up" },
		{ NULL, NULL }
	};
	int			i, num_fds = open_fds_();

	is_heard = 0;
	for (i = 0; i < NUM_TRACKS; i++) {
		steps[i].when = 0 == i ? "connected" : "ended";
		steps[i].what = "play 12288";
	}
	steps[NUM_TRACKS - 1].what = "heard";
	steps[NUM_TRACKS].when = "ended";
	steps[NUM_TRACKS].what = "hang-up";
	steps[NUM_TRACKS + 1].when = NULL;

	ck_assert_int_eq(run_with_(&other_end, steps), 0);
	ck_assert_int_eq((int)num_sends, 3 * NUM_TRACKS);
	ck_assert_int_lt(num_reports, 3 * NUM_TRACKS);

	is_heard = 0;
	steps[NUM_TRACKS - 1].what = "live 0";
	steps[NUM_TRACKS].when = "2000000";
	steps[NUM_TRACKS].what = "update x";
	steps[NUM_TRACKS + 1].when = "2001000";
	steps[NUM_TRACKS + 1].what = "hang-up";
	steps[NUM_TRACKS + 2].when = NULL;
	ck_assert_int_eq(run_with_(&other_end, steps), 0);
	ck_assert_int_eq(num_titles, 1);
	ck_assert_int_eq(run_with_(&other_end, waits), 0);
	ck_assert_int_eq(num_titles, 1);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

START_TEST(test_sender_worker_goes_on)
{
	struct script_step	steps[NUM_TRACKS + 5];
	static const struct {
		const char	*start;
		const char	*what;
		const char	*believed;
		int		 has_pause;
	}			cases[] = {
		{ "start 600000", "play 100", "the stream process", 1 },
		{ "start 0", "skip", "", 0 }
	};
	int			i;

	is_heard = 0;
	for (i = 0; i < NUM_TRACKS - 1; i++) {
		steps[i].when = 0 == i ? "connected" : "ended";
		steps[i].what = "play 100";
	}
	steps[i].when = "ended";
	steps[i++].what = cases[_i].start;
	steps[i].when = "0";
	steps[i++].what = cases[_i].what;
	steps[i].when = "300000";
	steps[i++].what = "hear";
	steps[i].when = "302000";
	steps[i++].what = "hear";
	steps[i].when = "302000";
	steps[i].what = "hang-up";
	steps[i + 1].when = NULL;
	ck_assert_int_eq(run_with_(&other_end, steps), 0);
	ck_assert_str_eq(report, cases[_i].believed);
	ck_assert_int_eq(0 < report_pause, cases[_i].has_pause);
}
END_TEST

#define TITLE(ms, t)	#ms " log 6: stream metadata: artist=\"Artist\"" \
			    " title=\"" t "\"\n" \
			    #ms " meanwhile waits for [" SERVER "]\n" \
			    #ms " metadata\n" #ms " log 6: new metadata: Info\n"

START_TEST(test_sender_title_while_waiting)
{
	const struct script_step	script[] = {
		{ "connected", "update x" },
		{ "1000", "live 0" },
		{ "2000", "update x" },
		{ "2000", "ask" },
		{ "3000", "update y" },
		{ "3500", "more 100" },
		{ "4000", "more 3996" },
		{ "4500", "hang-up" },
		{ NULL, NULL }
	};

	use_encoder_();
	tells_reports = 1;
	expect_(script, 0, "0 waits for [" SERVER "]\n0 open\n"
	    "0 log 5: connected: http://localhost:8000/m\n"
	    "0 waits for []\n0 < connected\n0 > update x\n"
	    "1000 > live 0\n" WAITS(1000)
	    "2000 > update x\n2000 > ask\n" TITLE(2000, "x") WAITS(2000)
	    "2000 < short\n3000 > update y\n" TITLE(3000, "y") WAITS(3000)
	    "3500 > more 100\n" WAITS(3500)
	    "4000 > more 3996\n4000 waits for [" SERVER "]\n"
	    "4000 send 4096 a\n" WAITS(4000)
	    "4500 > hang-up\n4500 waits for [" SERVER "]\n4500 close\n"
	    "4500 log 6: exiting\n");
}
END_TEST

START_TEST(test_sender_asked_while_waiting)
{
	const struct script_step	script[] = {
		{ "connected", "live 0" },
		{ "1000", "ask" },
		{ "2000", "ask" },
		{ "3000", "more 100" },
		{ "4000", "ask" },
		{ "4500", "more 3996" },
		{ "5000", "skip" },
		{ "ended", "cut" },
		{ "5000", "live 0" },
		{ "5000", "ask" },
		{ "6000", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		expected[] = "0 waits for [" SERVER "]\n"
	    "0 open\n0 log 5: connected: http://localhost:8000/m\n"
	    "0 waits for []\n0 < connected\n0 > live 0\n" WAITS(0)
	    "1000 > ask\n1000 < short\n2000 > ask\n2000 < short\n"
	    "3000 > more 100\n" WAITS(3000) "4000 > ask\n4000 < short\n"
	    "4500 > more 3996\n4500 waits for [" SERVER "]\n"
	    "4500 send 4096 a\n" WAITS(4500)
	    "5000 > skip\n5000 waits for []\n5000 < ended\n"
	    "5000 > cut\n5000 > live 0\n5000 > ask\n" WAITS(5000)
	    "5000 < short for 500\n6000 > cut\n" NO_TIME(6000)
	    "6000 waits for []\n6000 < ended\n"
	    "6000 > hang-up\n6000 waits for [" SERVER "]\n6000 close\n"
	    "6000 log 6: exiting\n";

	use_encoder_();
	tells_reports = 1;
	expect_(script, 0, expected);
	read_errors = 2;
	poll_errors = 1;
	expect_(script, 0, expected);
}
END_TEST

/* Standard input is never encoded. */
START_TEST(test_sender_encoded)
{
	const struct script_step	script[] = {
		{ "connected", "live 1000" },
		{ "500", "more 5000" },
		{ "3000", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	use_encoder_();
	expect_(script, 0, CONNECTED "0 > live 1000\n500 > more 5000\n"
	    "500 send 4096 a\n3000 > cut\n3000 send 1904 a\n3000 < ended\n"
	    "3000 > hang-up\n3000 close\n3000 log 6: exiting\n");
	tags[0] = NULL;
	tags[1] = NULL;
	ck_assert_int_eq(run_with_(&other_end, script), 0);
}
END_TEST

START_TEST(test_sender_reads_ahead)
{
	const struct script_step	script[] = {
		{ "connected", "live 10000" },
		{ "500", "count" },
		{ "500", "skip" },
		{ "ended", "cut" },
		{ "700", "play 9000" },
		{ "800", "count" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char			format[] = CONNECTED
	    "0 > live 10000\n0 send 4096 a\n500 > count\n500 has read %d\n"
	    "500 > skip\n500 < ended\n500 > cut\n700 > play 9000\n"
	    "800 > count\n800 has read %d\n1000 send 4096 b\n"
	    "2000 send 4096 b\n3000 send 808 b\n3000 < ended\n"
	    "3000 > hang-up\n3000 close\n3000 log 6: exiting\n";
	char				expected[1024];

	(void)snprintf(expected, sizeof(expected), format, 8192, 12288);
	expect_(script, 0, expected);
	use_encoder_();
	(void)snprintf(expected, sizeof(expected), format, 10000, 19000);
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_sends_before_it_reads_ahead)
{
	const struct script_step	script[] = {
		{ "connected", "play 10000" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	use_encoder_();
	read_most = 1000;
	expect_(script, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "1000 send 4096 a\n2000 send 1808 a\n2000 < ended\n"
	    "2000 > hang-up\n2000 close\n2000 log 6: exiting\n");
	ck_assert_uint_eq(num_read_first, 5000);
}
END_TEST

START_TEST(test_sender_reads_as_much_as_it_may)
{
	const struct script_step	script[] = {
		{ "connected", "play 0" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const size_t			total = 2 * SENDER_AHEAD_MAX + 10000;

	use_encoder_();
	stream_libshout.shout_send = send_made_;
	read_most = 60000;
	num_made = total;
	expect_(script, 0, CONNECTED "0 > play 0\n"
	    "2050000 < ended\n2050000 > hang-up\n2050000 close\n"
	    "2050000 log 6: exiting\n");
	ck_assert_uint_eq(most_held, SENDER_AHEAD_MAX);
	ck_assert_uint_eq(heard, total);
	ck_assert_uint_eq(num_sends, 2051);
}
END_TEST

START_TEST(test_sender_compose_track_long)
{
	struct imsgbuf	 channel;
	char		*title;
	const size_t	 most = SENDER_MSG_MAX - 8 - sizeof(int) - 12 -
			     strlen("/dir/file.ogg") - strlen("Name") -
			     strlen("Artist") - strlen("Album") -
			     strlen("Info") - 1;
	mdata_t 	 md;

	ck_assert_int_eq(imsgbuf_init(&channel, 0), 0);
	ck_assert_int_eq(imsgbuf_set_maxsize(&channel, SENDER_MSG_MAX), 0);
	title = calloc(most + 2, 1);
	ck_assert_ptr_ne(title, NULL);

	memset(title, 't', most + 1);
	md = metadata_(title);
	ck_assert_int_eq(sender_compose_track(&channel, -1, 0, 0, "", md), -1);
	ck_assert_uint_eq(imsgbuf_queuelen(&channel), 0);
	ck_assert_str_eq(script_trace(),
	    "0 log 3: cannot stream: /dir/file.ogg: metadata longer than 1048576 bytes\n");
	mdata_destroy(&md);

	title[most] = '\0';
	md = metadata_(title);
	ck_assert_int_eq(sender_compose_track(&channel, -1, 0, 0, "", md), 0);
	ck_assert_uint_eq(imsgbuf_queuelen(&channel), 1);
	mdata_destroy(&md);

	free(title);
	imsgbuf_clear(&channel);
}
END_TEST

/*
 * A model of the intake process and the server, which notes what must not
 * happen in any order of events.
 */
static struct {
	int		 is_connected;
	int		 num_unreported_opens;
	int		 must_open;
	int		 is_webm_cut;
	int		 may_be_cut;
	long		 active_at;
	int		 has_input;
	int		 has_ended;	/* the input */
	int		 is_deaf;
	int		 is_stalled;
	int		 must_skip;
	int		 must_describe;
	int		 must_answer;
	int		 num_unanswered;
	int		 is_old_news;
	int		 is_refused;
	int		 num_updates;
	char		 title[16];
	size_t		 given;
	size_t		 taken;
	size_t		 taken_before;	/* of the last track with any */
	int		 loses;
	long		 busy_until;
	long		 down_until;
	long		 next_open;	/* or -1 */
	long		 pause;
	long		 connected_at;
	int		 is_sending;
	long		 begun;
	size_t		 sent;		/* since then */
	long		 sent_at;
	long		 hung_up_at;	/* or -1 */
	const char	*mistake;
} model;

static const struct {
	const char	*what;
	const char	*then;
	long		 ms;
} events[] = {
	{ "skip", NULL, 0 },
	{ "update", NULL, 0 },
	{ "again", NULL, 0 },
	{ "ask", NULL, 0 },
	{ "deaf", "hears", 1500 },
	{ "stall", "go on", 1500 },
	{ "cut", NULL, 0 },
	{ "busy", NULL, 0 },
	{ "lose", NULL, 0 },
	{ "down", NULL, 0 },
	{ "refuse", NULL, 0 },
	{ "step 20000", NULL, 0 },
	{ "step -20000", NULL, 0 },
	{ "hang-up", NULL, 0 }
};

static const struct {
	const char	*format;
	int		 has_name;
	int		 has_file;
	int		 is_live;
	int		 is_encoded;
	int		 is_at_once;
} setups[] = {
	{ "ogg", 1, 1, 0, 0, 0 },
	{ "mp3", 1, 1, 0, 0, 0 },
	{ "mp3", 1, 1, 1, 0, 0 },
	{ "ogg", 0, 0, 1, 0, 0 },
	{ "ogg", 1, 0, 1, 0, 0 },
	{ "webm", 1, 1, 0, 0, 0 },
	{ "mp3", 1, 1, 0, 1, 0 },
	{ "mp3", 1, 1, 1, 1, 0 },
	{ "mp3", 1, 1, 1, 1, 1 },
	{ "webm", 1, 1, 1, 1, 1 }
};

#define NUM_EVENTS	((int)(sizeof(events) / sizeof(events[0])))
#define NUM_SETUPS	((int)(sizeof(setups) / sizeof(setups[0])))
#define NUM_MOMENTS	8
#define MOMENT_MS	500
#define BUSY_MS 	1700
#define DOWN_MS 	3000
#define RETRY_MS	5000
#define SILENCE_MS	300
#define SETTLE_MS	4000
#define RECONNECT_MS	20000
#define FEED_MS 	250
#define TRACK_SIZE	(3 * BYTES_PER_S)
#define MAX_STEPS	8

static struct script_step	 pair[MAX_STEPS + 1];
static char			 pair_times[MAX_STEPS][16];
static int			 pair_len;
static int			 pair_setup;

static void
model_expect_(int is_right, const char *mistake)
{
	if (!is_right && NULL == model.mistake) {
		model.mistake = mistake;
		script_note("MISTAKE: %s", mistake);
	}
}

static void
model_log_(int priority, const char *fmt, va_list ap)
{
	char	title[32];

	script_vsyslog(priority, fmt, ap);
	if (0 != strncmp(fmt, "stream metadata: artist", 23))
		return;
	(void)snprintf(title, sizeof(title), "title=\"%s\"\n", model.title);
	model_expect_(NULL != strstr(script_trace() +
	    strlen(script_trace()) - strlen(title), title), "old metadata");
}

static long
model_silence_(void)
{
	const long	since = due < model.active_at ? model.active_at : due;

	return ((script_now() < start ? start : script_now()) - since);
}

static void
model_play_(void)
{
	const int	is_live = setups[pair_setup].is_live;

	if (0 > peer.fd || !model.is_connected || model.has_input)
		return;
	start = due;
	most_silent = setups[pair_setup].has_file ? SILENCE_MS : 0;
	model.must_open = setups[pair_setup].has_file &&
	    (model.is_webm_cut || SILENCE_MS <= model_silence_());
	play_(is_live ? 0 : TRACK_SIZE, is_live);
	script_int_eq(imsgbuf_flush(&peer), 0);
	first_read_at = -1;
	model.has_input = 1;
	model.has_ended = !is_live;
	model.must_skip = 0;
	model.must_describe = setups[pair_setup].has_name &&
	    (!setups[pair_setup].has_file ||
	    0 == strcmp(setups[pair_setup].format, "mp3"));
	model.given = is_live ? 0 : TRACK_SIZE;
	if (0 < model.taken)
		model.taken_before = model.taken;
	model.taken = 0;
	(void)snprintf(model.title, sizeof(model.title), "Title");
}

static int
model_has_piece_(void)
{
	const size_t	left = model.given - model.taken;

	return (4096 <= left || (0 < left && model.has_ended));
}

static int
model_is_late_(void)
{
	return (0 < model.taken && model_has_piece_() && (is_at_once ||
	    (long)(model.sent * 1000 / BYTES_PER_S) <
	    script_now() - model.begun));
}

static int
model_has_played_(void)
{
	return (is_at_once && 0 <= first_read_at &&
	    1000 <= last_read_at - first_read_at);
}

static void
model_answer_(uint32_t answer, int has_played)
{
	if (SENDER_CONNECTED == answer) {
		model_expect_(0 < model.num_unreported_opens--,
		    "connected twice");
		model.is_connected = 1;
		return;
	}
	model_expect_(model.has_input, "an answer about no track");
	if (SENDER_ON_TIME <= answer) {
		model_expect_(0 < model.num_unanswered--, "nobody has asked");
		model_expect_(model.is_old_news || !model_is_late_(),
		    "it isn't on time");
		model_expect_(model.is_old_news ||
		    model_has_piece_() == (SENDER_ON_TIME == answer),
		    "it doesn't know whether it is short");
		model.must_answer = 0;
		return;
	}
	model.must_answer = 0;
	model.num_unanswered = 0;
	if (SENDER_ENDED == answer && !model.must_skip)
		model_expect_(model.has_ended && model.given == model.taken,
		    "a track ended early");
	if (SENDER_ENDED == answer)
		model_expect_(has_played == model_has_played_(),
		    "it doesn't know whether it has played");
	if (SENDER_ENDED == answer && 0 < model.taken) {
		model.is_webm_cut = starts_over && model.given > model.taken;
		model.may_be_cut = starts_over && model.must_skip;
	}
	if (SENDER_REFUSED == answer)
		model_expect_(!setups[pair_setup].has_file,
		    "a track refused");
	if (SENDER_LOST == answer)
		model.is_connected = 0;
	model.has_input = 0;
	model.must_describe = 0;
	if (0 <= feed)
		ck_assert_int_eq(close(feed), 0);
	feed = -1;
}

static void
model_look_(void)
{
	struct pollfd	fds;
	struct imsg	msg;

	if (model.is_deaf || 0 > peer.fd)
		return;
	fds.fd = peer.fd;
	fds.events = POLLIN;
	while (1 == poll(&fds, 1, 0)) {
		script_int_eq(imsgbuf_read(&peer), 1);
		while (1 == imsgbuf_get(&peer, &msg)) {
			script_note("< %s", answers[imsg_get_type(&msg)]);
			read_due_(&msg);
			model_answer_(imsg_get_type(&msg),
			    0 != imsg_get_id(&msg));
			imsg_free(&msg);
		}
	}
	model_play_();
}

/* Nobody reads it any more if the track is over, which an answer tells. */
static void
model_feed_(void)
{
	char	data[BYTES_PER_S * FEED_MS / 1000];

	script_later(FEED_MS, "feed");
	if (0 > feed || model.is_stalled)
		return;
	memset(data, 'a' + num_tracks - 1, sizeof(data));
	if (0 < write(feed, data, sizeof(data)))
		model.given += sizeof(data);
}

static void
model_update_(void)
{
	mdata_t md;

	if (!model.has_input || !setups[pair_setup].has_name)
		return;
	(void)snprintf(model.title, sizeof(model.title), "%d",
	    ++model.num_updates);
	md = metadata_(model.title);
	sender_compose_metadata(&peer, md);
	mdata_destroy(&md);
	model.must_describe = 1;
}

static void
model_check_(void)
{
	model_expect_(model.is_connected && model.has_input &&
	    !model.must_skip && !model.must_describe, "nothing plays");
	model_expect_(!model.must_answer, "a question was lost");
	model_expect_(script_now() - model.sent_at <= 1000 + FEED_MS,
	    "nothing is sent");
}

/* While a piece is sent, nobody can tell a step from the piece's audio. */
static void
model_step_(const char *what)
{
	if (model.is_sending)
		script_later(1, what);
	else
		wall += atol(what + 5);
}

static void
model_tell_(const char *what)
{
	if (0 > peer.fd)
		return;
	if (0 == strcmp(what, "skip")) {
		(void)imsg_compose(&peer, SENDER_SKIP, 0, 0, -1, NULL, 0);
		model.must_skip = model.has_input;
	} else if (0 == strcmp(what, "ask")) {
		(void)imsg_compose(&peer, SENDER_ASK, 0, 0, -1, NULL, 0);
		model.must_answer = model.has_input;
		model.num_unanswered += model.has_input;
	} else if (0 == strcmp(what, "update"))
		model_update_();
	else if (0 == strcmp(what, "again")) {
		if (model.has_input && !setups[pair_setup].has_file) {
			again_();
			model.must_describe = setups[pair_setup].has_name;
			(void)snprintf(model.title, sizeof(model.title),
			    "Title");
		}
	} else {
		hang_up_();
		model.hung_up_at = script_now();
		return;
	}
	ck_assert_int_eq(imsgbuf_flush(&peer), 0);
}

static void
model_act_(const char *what)
{
	if (0 == strcmp(what, "feed"))
		model_feed_();
	else if (0 == strcmp(what, "deaf"))
		model.is_deaf = 1;
	else if (0 == strcmp(what, "hears")) {
		model.is_deaf = 0;
		model.is_old_news = 1;
		model_look_();
		model.is_old_news = 0;
	} else if (0 == strcmp(what, "stall"))
		model.is_stalled = 1;
	else if (0 == strcmp(what, "go on"))
		model.is_stalled = 0;
	else if (0 == strcmp(what, "cut")) {
		if (0 <= feed)
			ck_assert_int_eq(close(feed), 0);
		feed = -1;
		model.has_ended = 1;
	} else if (0 == strcmp(what, "busy"))
		model.busy_until = script_now() + BUSY_MS;
	else if (0 == strcmp(what, "lose"))
		model.loses = 1;
	else if (0 == strcmp(what, "down"))
		model.down_until = script_now() + DOWN_MS;
	else if (0 == strcmp(what, "refuse"))
		model.is_refused = 1;
	else if (0 == strncmp(what, "step ", 5))
		model_step_(what);
	else if (0 == strcmp(what, "check"))
		model_check_();
	else
		model_tell_(what);
}

static void
model_call_(void)
{
	model_expect_(0 > model.hung_up_at || script_now() == model.hung_up_at,
	    "it goes on alone");
	if (script_now() < model.busy_until)
		script_pass(model.busy_until - script_now());
}

static void
model_put_off_open_(long ms)
{
	model.pause = ms;
	model.next_open = script_now() + ms;
}

static int
model_open_(shout_t *shout)
{
	const long	began = script_now();
	int		ret;

	(void)shout;
	if (0 <= model.next_open) {
		model_expect_(script_now() == model.next_open,
		    "an attempt at the wrong time");
		model_expect_(!model.has_input || model.is_deaf,
		    "a track without a connection");
	} else
		model_expect_(0 == num_opens || model.must_open ||
		    model.may_be_cut, "it connects for nothing");
	model_call_();
	first_failure = script_now() < model.down_until ? 0 : INT_MAX;
	ret = open_since_(began);
	model.must_open = model.is_webm_cut = model.may_be_cut = 0;
	model.sent = 0;
	model.active_at = script_now();
	if (SHOUTERR_SUCCESS != ret) {
		model_put_off_open_(0 < model.pause ? 2 * model.pause :
		    RETRY_MS);
		return (ret);
	}
	model.num_unreported_opens++;
	model.pause = 0;
	model.next_open = -1;
	model.connected_at = script_now();

	return (ret);
}

static int
model_set_metadata_(shout_t *shout, shout_metadata_t *md)
{
	const int	is_refused = model.is_refused;

	(void)shout;
	(void)md;
	expect_report_(0, SERVER);
	script_note("metadata");
	model_expect_(model.must_describe && !model.must_skip,
	    "metadata of no track");
	model.must_describe = 0;
	model.is_refused = 0;
	model_call_();

	return (is_refused ? SHOUTERR_SOCKET : SHOUTERR_SUCCESS);
}

static int
model_send_(shout_t *shout, const unsigned char *data, size_t len)
{
	model_expect_(model.has_input && !model.must_skip &&
	    'a' + num_tracks - 1 == data[0], "data of an old track");
	model_expect_(!model.must_describe, "the metadata waits");
	model_expect_(0 > model.hung_up_at, "data after the end");
	model_expect_(!model.must_open, "a silent connection is used");
	if (0 == model.sent)
		model.begun = 0 != start && start < script_now() ? start :
		    script_now();
	/* Of a file with one or two pieces, nobody can tell that it is over. */
	else if (starts_over && 0 == model.taken &&
	    2 * len >= model.taken_before)
		model.sent -= model.taken_before;
	model_expect_(is_at_once || (long)(model.sent * 1000 / BYTES_PER_S) <=
	    script_now() - model.begun, "data before its time");
	(void)send_fake_(shout, data, len);
	model.taken += len;
	model.sent += len;
	model.sent_at = script_now();
	if (!model.loses) {
		model.is_sending = 1;
		model_call_();
		model.is_sending = 0;
		model.active_at = script_now();
		return (SHOUTERR_SUCCESS);
	}
	model.loses = 0;
	model.sent = 0;
	model.down_until = script_now() + DOWN_MS;
	model_put_off_open_(
	    RETRY_MS > script_now() - model.connected_at ? RETRY_MS : 0);
	cause = SHOUTERR_SOCKET;

	return (cause);
}

static int
model_poll_(struct pollfd *fds, nfds_t num, int timeout)
{
	if (is_encoded && 0 < timeout && 0 > model.next_open)
		model_expect_(0 <= fds[1].fd || 0 == last_read,
		    "the encoder waits");
	model_expect_(!is_at_once || 0 >= timeout || 0 <= model.next_open,
	    "it waits with data");

	return (poll_fake_(fds, num, timeout));
}

static const struct script	 model_end = {
	model_act_, model_look_, hang_up_
};

static void
add_step_(long at, const char *what)
{
	int	i = pair_len;

	ck_assert_int_lt(pair_len, MAX_STEPS);
	(void)snprintf(pair_times[pair_len], sizeof(pair_times[0]), "%ld",
	    at);
	for (; 0 < i && at < atol(pair[i - 1].when); i--)
		pair[i] = pair[i - 1];
	pair[i].when = pair_times[pair_len];
	pair[i].what = what;
	pair_len++;
}

static long
add_event_(int moment, int event)
{
	const long	at = MOMENT_MS + moment * MOMENT_MS;

	add_step_(at, events[event].what);
	if (NULL != events[event].then)
		add_step_(at + events[event].ms, events[event].then);

	return (at);
}

static int
loses_connection_(int event)
{
	const char	*what = events[event % NUM_EVENTS].what;

	return (0 == strcmp(what, "lose") || 0 == strcmp(what, "down"));
}

static void
try_pair_(int first, int second)
{
	long		 last;
	int		 ret;

	memset(pair, 0, sizeof(pair));
	pair_len = 0;
	add_step_(0, "feed");
	(void)add_event_(first / NUM_EVENTS, first % NUM_EVENTS);
	last = add_event_(second / NUM_EVENTS, second % NUM_EVENTS);
	last += loses_connection_(first) || loses_connection_(second) ?
	    RECONNECT_MS : SETTLE_MS;
	add_step_(last, "check");
	add_step_(last, "hang-up");

	memset(&model, 0, sizeof(model));
	model.next_open = model.hung_up_at = -1;
	due = 0;
	ret = run_with_(&model_end, pair);
	model_expect_(script_now() == (model.hung_up_at < model.busy_until ?
	    model.busy_until : model.hung_up_at) ||
	    script_now() == model.hung_up_at, "it ends too late");
	ck_assert_msg(NULL == model.mistake, "%s:\n%s", model.mistake,
	    script_trace());
	ck_assert_int_eq(ret, 0);
}

START_TEST(test_sender_event_pairs)
{
	const int	num = NUM_MOMENTS * NUM_EVENTS;
	int		first, second, num_fds = open_fds_();

	pair_setup = _i;
	use_format_(setups[_i].format);
	if (setups[_i].is_encoded)
		use_encoder_();
	sender_libc.poll = model_poll_;
	starts_over = 0 == strcmp(setups[_i].format, "webm");
	/* Or a delay happens to be 0, which says nothing, far too often. */
	first_time = starts_over ? 7 : 0;
	is_at_once = setups[_i].is_at_once;
	if (!setups[_i].has_file || is_at_once)
		tags[0] = NULL;
	if (!setups[_i].has_name)
		tags[1] = NULL;
	last_failure = INT_MAX;
	log_libc.vsyslog = model_log_;
	stream_libshout.shout_open = model_open_;
	stream_libshout.shout_set_metadata = model_set_metadata_;
	stream_libshout.shout_send = model_send_;
	for (first = 0; first < num; first++) {
		for (second = first - first % NUM_EVENTS; second < num;
		    second++)
			try_pair_(first, second);
	}
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

Suite *
sender_suite(void)
{
	Suite	*s;
	TCase	*tc_sender;

	s = suite_create("Sender");

	tc_sender = tcase_create("Sender");
	tcase_add_checked_fixture(tc_sender, setup_checked, teardown_checked);
	tcase_set_timeout(tc_sender, TEST_TIMEOUT_S);
	tcase_add_test(tc_sender, test_sender_tracks);
	tcase_add_test(tc_sender, test_sender_live);
	tcase_add_test(tc_sender, test_sender_at_once);
	tcase_add_test(tc_sender, test_sender_at_once_stuck);
	tcase_add_test(tc_sender, test_sender_at_once_played);
	tcase_add_test(tc_sender, test_sender_at_once_reconnect);
	tcase_add_test(tc_sender, test_sender_at_once_silent);
	tcase_add_test(tc_sender, test_sender_at_once_metadata);
	tcase_add_test(tc_sender, test_sender_skip);
	tcase_add_test(tc_sender, test_sender_stuck);
	tcase_add_test(tc_sender, test_sender_on_time);
	tcase_add_test(tc_sender, test_sender_catches_up);
	tcase_add_test(tc_sender, test_sender_late_audio);
	tcase_add_test(tc_sender, test_sender_clock_steps);
	tcase_add_test(tc_sender, test_sender_time_starts_over);
	tcase_add_test(tc_sender, test_sender_no_time);
	tcase_add_test(tc_sender, test_sender_start);
	tcase_add_test(tc_sender, test_sender_metadata);
	tcase_add_test(tc_sender, test_sender_stdin);
	tcase_add_test(tc_sender, test_sender_reconnect);
	tcase_add_test(tc_sender, test_sender_back_off);
	tcase_add_test(tc_sender, test_sender_backs_off_anew);
	tcase_add_test(tc_sender, test_sender_gives_up);
	tcase_add_test(tc_sender, test_sender_tells_attempts);
	tcase_add_test(tc_sender, test_sender_silent);
	tcase_add_test(tc_sender, test_sender_silent_until_due);
	tcase_add_test(tc_sender, test_sender_silent_in_vain);
	tcase_add_test(tc_sender, test_sender_silent_metadata);
	tcase_add_loop_test(tc_sender, test_sender_cut_file, 0,
	    NUM_CONTAINERS);
	tcase_add_test(tc_sender, test_sender_never_connects);
	tcase_add_test(tc_sender, test_sender_connects_late);
	tcase_add_test(tc_sender, test_sender_unanswered);
	tcase_add_test(tc_sender, test_sender_long_names);
	tcase_add_test(tc_sender, test_sender_invalid);
	tcase_add_test(tc_sender, test_sender_track_lost);
	tcase_add_test(tc_sender, test_sender_goes_on_with_nothing);
	tcase_add_test(tc_sender, test_sender_poll_fails);
	tcase_add_test(tc_sender, test_sender_hang_up);
	tcase_add_test(tc_sender, test_sender_read_fails);
	tcase_add_test(tc_sender, test_sender_status);
	tcase_add_test(tc_sender, test_sender_worker_stopped);
	tcase_add_loop_test(tc_sender, test_sender_worker_goes_on, 0, 2);
	tcase_add_test(tc_sender, test_sender_title_while_waiting);
	tcase_add_test(tc_sender, test_sender_asked_while_waiting);
	tcase_add_test(tc_sender, test_sender_encoded);
	tcase_add_test(tc_sender, test_sender_reads_ahead);
	tcase_add_test(tc_sender, test_sender_sends_before_it_reads_ahead);
	tcase_add_test(tc_sender, test_sender_reads_as_much_as_it_may);
	tcase_add_test(tc_sender, test_sender_compose_track_long);
	tcase_add_loop_test(tc_sender, test_sender_event_pairs, 0, NUM_SETUPS);
	suite_add_tcase(s, tc_sender);

	return (s);
}

void
setup_checked(void)
{
	const char *const	names[] = {
		"/dir/file.ogg", "Name", "Artist", "Album", "Title", "Info"
	};
	cfg_server_t		server;
	cfg_stream_t		stream;

	if (0 > cfg_init() ||
	    0 > log_init("check_sender") ||
	    0 > stream_init())
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_libc.vsyslog = script_vsyslog;
	log_set_verbosity(2);
	(void)signal(SIGPIPE, SIG_IGN);

	server = cfg_server_list_get(cfg_get_servers(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_server_set_hostname(server, cfg_get_servers(),
	    "localhost", NULL), 0);
	stream = cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_stream_set_mountpoint(stream, cfg_get_streams(),
	    "/m", NULL), 0);
	use_format_("ogg");

	saved_sender = sender_libc;
	sender_libc.clock_gettime = script_clock_gettime;
	sender_libc.poll = poll_fake_;
	sender_libc.read = read_fake_;
	saved_libshout = stream_libshout;
	stream_libshout.shout_open = open_fake_;
	stream_libshout.shout_close = close_fake_;
	stream_libshout.shout_set_metadata = set_metadata_fake_;
	stream_libshout.shout_send = send_fake_;
	stream_libshout.shout_delay = delay_fake_;
	stream_libshout.shout_get_errno = errno_fake_;

	memcpy(tags, names, sizeof(tags));
	position = "";
	length = 0;
	script_start(&other_end, NULL);
	deaf = 0;
	is_heard = 1;
	is_encoded = is_at_once = 0;
	stall_at = fail_at = fail_again_at = 0;
	num_silent = 0;
	starts_over = 0;
	tells_due = 0;
	tells_reports = 0;
	first_time = 0;
	told = NULL;
	first_failure = last_failure = other_failure = 0;
	open_lasts = NULL;
	metadata_error = SHOUTERR_SUCCESS;
	read_errors = poll_errors = 0;
	poll_error = EINTR;
	read_most = SIZE_MAX;
	num_made = 0;
	most_held = 0;
}

void
teardown_checked(void)
{
	sender_libc = saved_sender;
	stream_libshout = saved_libshout;
	log_set_verbosity(0);
	(void)signal(SIGPIPE, SIG_DFL);
	hooks_restore();
	stream_exit();
	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = sender_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
