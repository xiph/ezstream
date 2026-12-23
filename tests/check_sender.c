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

#include <sys/socket.h>

#include <check.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <shout/shout.h>

#include "attributes.h"
#include "cfg.h"
#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "sender.h"
#include "sender_private.h"
#include "stream.h"
#include "stream_private.h"

#include "hooks.h"

#define OUTPUT		BUILDDIR "/check_sender-output"
#define NUM_FDS 	64
#define BYTES_PER_S	4096
#define CONNECTED	"0 open\n0 log 5: connected: http://localhost:8000/m\n" \
			    "0 < connected\n"
#define RECONNECT(ms, n) \
			#ms " log 5: reconnect: localhost: attempt #" n " ...\n" \
			    #ms " close\n"

/* What the other end does: at a time in ms, or after an answer. */
struct step {
	const char	*when;
	const char	*what;
};

Suite * sender_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	note_(const char *, ...)
    ATTRIBUTE_FORMAT(printf, 1, 2);
static void	log_fake_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

static const char *const	 answers[] = {
	"?", "?", "?", "connected", "ended", "refused", "lost"
};
static struct sender_libc	 saved_sender;
static struct stream_libshout	 saved_libshout;
static const struct step	*steps;
static char			 trace[16384];
static size_t			 trace_len;
static long			 now;
static struct imsgbuf		 peer;
static const char		*answer;
static int			 deaf;
static int			 feed;
static int			 num_tracks;
static const char		*position;
static const char		*tags[6];
static int			 length;
static size_t			 sent;
static size_t			 num_sends;
static size_t			 stall_at;
static size_t			 fail_at;
static int			 num_opens;
static int			 first_failure;
static int			 last_failure;
static int			 metadata_error;
static int			 read_errors;
static int			 poll_errors;

static void
note_(const char *fmt, ...)
{
	va_list ap;
	int	n;

	n = snprintf(&trace[trace_len], sizeof(trace) - trace_len, "%ld ",
	    now);
	trace_len += (size_t)n;
	va_start(ap, fmt);
	n = vsnprintf(&trace[trace_len], sizeof(trace) - trace_len, fmt, ap);
	va_end(ap);
	trace_len += (size_t)n;
	n = snprintf(&trace[trace_len], sizeof(trace) - trace_len, "\n");
	trace_len += (size_t)n;
	if (trace_len >= sizeof(trace))
		abort();
}

/* The text after "error" is libshout's. */
static void
log_fake_(int priority, const char *fmt, va_list ap)
{
	char	 text[512], *end;

	(void)vsnprintf(text, sizeof(text), fmt, ap);
	if (0 == strncmp(text, "stream: ", 8) &&
	    NULL != (end = strstr(text, ": error ")))
		*end = '\0';
	note_("log %d: %s", priority, text);
}

static int
open_fake_(shout_t *shout)
{
	(void)shout;
	num_opens++;
	if (first_failure <= num_opens && num_opens <= last_failure) {
		note_("open fails");
		return (SHOUTERR_NOCONNECT);
	}
	note_("open");
	sent = 0;

	return (SHOUTERR_SUCCESS);
}

static int
close_fake_(shout_t *shout)
{
	(void)shout;
	note_("close");

	return (SHOUTERR_SUCCESS);
}

static int
set_metadata_fake_(shout_t *shout, shout_metadata_t *md)
{
	(void)shout;
	(void)md;
	note_("metadata");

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

static void
play_(size_t bytes, int live)
{
	char	 data[16384];
	int	 fds[2];
	mdata_t  md = NULL != tags[1] ? metadata_(NULL) : NULL;

	memset(data, 'a' + num_tracks++, sizeof(data));
	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq((int)write(fds[1], data, bytes), (int)bytes);
	ck_assert_int_eq(sender_compose_track(&peer, fds[0], position, md), 0);
	mdata_destroy(&md);
	if (live)
		feed = fds[1];
	else
		ck_assert_int_eq(close(fds[1]), 0);
}

static void
more_(size_t bytes)
{
	char	data[16384];

	memset(data, 'a' + num_tracks - 1, sizeof(data));
	ck_assert_int_eq((int)write(feed, data, bytes), (int)bytes);
}

/* An open file that can't be read, or only once. */
static void
play_file_(const char *path, int flags)
{
	mdata_t md = metadata_(NULL);
	int	fd = open(path, flags);

	num_tracks++;
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(sender_compose_track(&peer, fd, position, md), 0);
	mdata_destroy(&md);
}

static void
again_(void)
{
	mdata_t md = NULL != tags[1] ? metadata_(NULL) : NULL;

	ck_assert_int_eq(sender_compose_track(&peer, -1, position, md), 0);
	mdata_destroy(&md);
}

static void
bad_(const char *what)
{
	const char	 no_size[IMSG_HEADER_SIZE] = { 0 };
	uint32_t	 type = SENDER_TRACK;
	const char	*data = "position";
	size_t		 len = strlen(data);
	int		 fd;

	if (0 == strcmp(what, "size")) {
		ck_assert_int_eq((int)write(peer.fd, no_size, sizeof(no_size)),
		    (int)sizeof(no_size));
		return;
	}
	if (0 == strcmp(what, "empty"))
		len = 0;
	if (0 == strcmp(what, "tags"))
		len = 9 + 1;
	if (0 == strcmp(what, "type"))
		type = SENDER_CONNECTED;
	if (0 == strcmp(what, "metadata"))
		type = SENDER_METADATA;
	if (0 == strcmp(what, "no-metadata")) {
		type = SENDER_METADATA;
		len = 0;
	}
	if (0 == strcmp(what, "tags"))
		data = "position\0a";
	fd = open("/dev/null", O_RDONLY);
	ck_assert_int_eq(imsg_compose(&peer, type, 0, 0, fd, data, len), 1);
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
run_step_(void)
{
	char		 command[16], arg[32];
	size_t		 bytes;
	mdata_t 	 md;
	const char	*what = steps->what;

	answer = "";
	steps++;
	note_("> %s", what);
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
	else if (0 == strcmp(command, "update")) {
		md = metadata_(arg);
		sender_compose_metadata(&peer, md);
		mdata_destroy(&md);
	} else if (0 == strcmp(command, "skip"))
		ck_assert_int_eq(imsg_compose(&peer, SENDER_SKIP, 0, 0, -1,
		    NULL, 0), 1);
	else if (0 == strcmp(command, "bad"))
		bad_(arg);
	else if (0 == strcmp(command, "hang-up"))
		hang_up_();
	else
		abort();
	if (0 <= peer.fd)
		ck_assert_int_eq(imsgbuf_flush(&peer), 0);
}

static int
is_due_(long at)
{
	if (NULL == steps->when)
		return (0);
	if (isdigit((unsigned char)steps->when[0]))
		return (atol(steps->when) <= at);

	return (0 == strcmp(steps->when, answer));
}

/* Time passes only while nothing is left to do. */
static int
pass_until_(long at)
{
	if (NULL == steps->when || !isdigit((unsigned char)steps->when[0]) ||
	    !is_due_(at))
		return (0);
	if (now < atol(steps->when))
		now = atol(steps->when);

	return (1);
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
			ck_assert_uint_le(imsg_get_type(&msg), SENDER_LOST);
			answer = answers[imsg_get_type(&msg)];
			note_("< %s", answer);
			imsg_free(&msg);
		}
	}
}

static int
poll_fake_(struct pollfd *fds, nfds_t num, int timeout)
{
	const long	end = now + timeout;
	int		ret;

	if (0 < poll_errors) {
		poll_errors--;
		errno = EINTR;
		return (-1);
	}
	read_answers_();
	for (;;) {
		while (is_due_(now))
			run_step_();
		if (0 != (ret = poll(fds, num, 0)))
			return (ret);
		if (0 > timeout && NULL == steps->when) {
			note_("stuck");
			hang_up_();
		} else if (0 > timeout && !pass_until_(1000000)) {
			note_("stuck");
			steps++;
		} else if (0 <= timeout && !pass_until_(end)) {
			now = end;
			return (0);
		}
	}
}

static int
send_fake_(shout_t *shout, const unsigned char *data, size_t len)
{
	(void)shout;
	num_sends++;
	note_("send%s %u %c", num_sends == fail_at ? " fails" : "",
	    (unsigned int)len, data[0]);
	ck_assert_int_eq(memcmp(data, &data[1], len - 1), 0);
	if (0 == sent)
		sent = (size_t)now * BYTES_PER_S / 1000;
	sent += len;
	if (num_sends == stall_at) {
		while (pass_until_(now + 7000))
			run_step_();
		now = 8000;
		note_("goes on");
	}

	return (num_sends == fail_at ? SHOUTERR_SOCKET : SHOUTERR_SUCCESS);
}

static int
delay_fake_(shout_t *shout)
{
	(void)shout;
	if (0 == sent)
		return (0);

	return ((int)((long)(sent * 1000 / BYTES_PER_S) - now));
}

static int
clock_fake_(clockid_t id, struct timespec *ts)
{
	ck_assert_int_eq((int)id, (int)CLOCK_MONOTONIC);
	ts->tv_sec = 100 + now / 1000;
	ts->tv_nsec = now % 1000 * 1000000L;

	return (0);
}

static ssize_t
read_fake_(int fd, void *data, size_t len)
{
	if (0 < read_errors) {
		errno = 0 == --read_errors ? EAGAIN : EINTR;
		return (-1);
	}

	return (read(fd, data, len));
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static void
expect_(const struct step *script, int expected_ret, const char *expected)
{
	struct imsgbuf	channel;
	stream_t	stream;
	int		pair[2], num_fds = open_fds_(), ret;

	steps = script;
	trace_len = 0;
	trace[0] = '\0';
	now = 0;
	answer = "";
	feed = -1;
	num_tracks = 0;
	num_sends = 0;
	num_opens = 0;
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(&peer, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&channel, pair[1]), 0);
	imsgbuf_allow_fdpass(&peer);
	imsgbuf_allow_fdpass(&channel);
	stream = stream_create(CFG_DEFAULT);

	ret = sender_run(stream, &channel);

	stream_libshout.shout_close = saved_libshout.shout_close;
	stream_destroy(&stream);
	stream_libshout.shout_close = close_fake_;
	read_answers_();
	if (0 <= peer.fd)
		hang_up_();
	if (0 <= feed)
		ck_assert_int_eq(close(feed), 0);
	imsgbuf_clear(&channel);
	ck_assert_int_eq(close(pair[1]), 0);
	ck_assert_str_eq(trace, expected);
	ck_assert_int_eq(ret, expected_ret);
	ck_assert_int_eq(open_fds_(), num_fds);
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
	const struct step	script[] = {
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
	    "2441 > play 0\n2441 < ended\n"
	    "2441 > play 4096\n2465 send 4096 d\n2465 < ended\n"
	    "2465 > hang-up\n2465 close\n";

	expect_(script, 0, expected);
	read_errors = 2;
	poll_errors = 1;
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_live)
{
	const struct step	script[] = {
		{ "connected", "live 1000" },
		{ "500", "more 5000" },
		{ "3000", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(script, 0, CONNECTED "0 > live 1000\n500 > more 5000\n"
	    "500 send 4096 a\n3000 > cut\n3000 send 1904 a\n3000 < ended\n"
	    "3000 > hang-up\n3000 close\n");
}
END_TEST

START_TEST(test_sender_skip)
{
	const struct step	stalled[] = {
		{ "connected", "live 1000" },
		{ "700", "skip" },
		{ "ended", "cut" },
		{ "700", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	waiting[] = {
		{ "connected", "play 10000" },
		{ "500", "skip" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	without_track[] = {
		{ "connected", "skip" },
		{ "0", "update x" },
		{ "0", "again" },
		{ "10", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};

	expect_(stalled, 0, CONNECTED "0 > live 1000\n700 > skip\n"
	    "700 < ended\n700 > cut\n700 > play 100\n700 send 100 b\n"
	    "700 < ended\n700 > hang-up\n700 close\n");
	expect_(waiting, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "500 > skip\n500 < ended\n500 > play 100\n1000 send 100 b\n"
	    "1000 < ended\n1000 > hang-up\n1000 close\n");
	expect_(without_track, 0, CONNECTED "0 > skip\n0 > update x\n"
	    "0 > again\n10 > play 100\n10 send 100 a\n10 < ended\n"
	    "10 > hang-up\n10 close\n");
}
END_TEST

/* The server doesn't read for 7 s, then takes the piece or refuses it. */
START_TEST(test_sender_stuck)
{
	const struct step	skip[] = {
		{ "connected", "play 10000" },
		{ "3000", "update x" },
		{ "4000", "skip" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	updates[] = {
		{ "connected", "play 9000" },
		{ "3000", "update x" },
		{ "4000", "update y" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	lost[] = {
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
	    "8000 > hang-up\n8000 close\n");
	expect_(updates, 0, CONNECTED "0 > play 9000\n0 send 4096 a\n"
	    "1000 send 4096 a\n3000 > update x\n4000 > update y\n"
	    "8000 goes on\n"
	    "8000 log 6: stream metadata: artist=\"Artist\" title=\"y\"\n"
	    "8000 metadata\n8000 log 6: new metadata: Info\n"
	    "8000 send 808 a\n8000 < ended\n8000 > hang-up\n8000 close\n");
	fail_at = 2;
	expect_(lost, 0, CONNECTED "0 > play 10000\n0 send 4096 a\n"
	    "1000 send fails 4096 a\n3000 > update x\n4000 > skip\n"
	    "8000 goes on\n8000 log 4: stream: default: send: localhost\n"
	    "8000 close\n8000 < lost\n" RECONNECT(8000, "1")
	    "8000 open\n8000 log 5: reconnect: localhost: success\n"
	    "8000 < connected\n8000 > play 100\n8000 send 100 b\n"
	    "8000 < ended\n8000 > hang-up\n8000 close\n");
}
END_TEST

START_TEST(test_sender_metadata)
{
	const struct step	script[] = {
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
	    "1220 send 100 b\n1220 < ended\n1220 > hang-up\n1220 close\n";

	/* Files in other formats than MP3 carry their own. */
	expect_(script, 0, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > update x\n"
	    "1000 send 904 a\n1000 < ended\n1000 > play 100\n1220 send 100 b\n"
	    "1220 < ended\n1220 > hang-up\n1220 close\n");

	use_format_("mp3");
	expect_(script, 0, CONNECTED "0 > play 5000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 send 4096 a\n500 > update x\n"
	    "500 log 6: stream metadata: artist=\"Artist\" title=\"x\"\n"
	    "500 metadata\n500 log 6: new metadata: Info\n600 > update x\n"
	    "1000 send 904 a\n1000 < ended\n1000 > play 100\n"
	    "1000 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "1000 metadata\n1220 send 100 b\n1220 < ended\n"
	    "1220 > hang-up\n1220 close\n");

	metadata_error = SHOUTERR_INSANE;
	expect_(script, 0, refused);
}
END_TEST

/* A new pass on standard input loses nothing of it. */
START_TEST(test_sender_stdin)
{
	const struct step	script[] = {
		{ "connected", "live 6000" },
		{ "400", "again" },
		{ "1500", "cut" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	refused[] = {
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
	    "1500 > hang-up\n1500 close\n");

	metadata_error = SHOUTERR_INSANE;
	expect_(refused, 0, CONNECTED "0 > play 6000\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n0 < refused\n"
	    "0 > play 100\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 4: shout_set_metadata: error -1\n0 < refused\n"
	    "0 > hang-up\n0 close\n");

	/* Without a metadata program. */
	tags[1] = NULL;
	expect_(script, 0, CONNECTED "0 > live 6000\n0 send 4096 a\n"
	    "400 > again\n1500 > cut\n1500 send 1904 a\n1500 < ended\n"
	    "1500 > hang-up\n1500 close\n");
}
END_TEST

START_TEST(test_sender_reconnect)
{
	const struct step	script[] = {
		{ "connected", "play 9000" },
		{ "3400", "skip" },
		{ "4700", "update x" },
		{ "connected", "play 5000" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	gone[] = {
		{ "connected", "play 9000" },
		{ "3000", "hang-up" },
		{ NULL, NULL }
	};
	const char		lost[] = CONNECTED "0 > play 9000\n"
	    "0 send 4096 a\n1000 send fails 4096 a\n"
	    "1000 log 4: stream: default: send: localhost\n1000 close\n"
	    "1000 < lost\n" RECONNECT(1000, "1") "1000 open fails\n"
	    "1000 log 4: stream: default: connect: [localhost]:8000\n";
	char			expected[4096];

	fail_at = 2;
	first_failure = 2;
	last_failure = 3;
	(void)snprintf(expected, sizeof(expected), "%s%s", lost,
	    "3400 > skip\n4700 > update x\n" RECONNECT(6000, "2")
	    "6000 open fails\n"
	    "6000 log 4: stream: default: connect: [localhost]:8000\n"
	    RECONNECT(11000, "3") "11000 open\n"
	    "11000 log 5: reconnect: localhost: success\n11000 < connected\n"
	    "11000 > play 5000\n11000 send 4096 b\n12000 send 904 b\n"
	    "12000 < ended\n12000 > hang-up\n12000 close\n");
	expect_(script, 0, expected);

	(void)snprintf(expected, sizeof(expected), "%s%s", lost,
	    "3000 > hang-up\n3000 close\n");
	expect_(gone, 0, expected);
}
END_TEST

START_TEST(test_sender_gives_up)
{
	const struct step	script[] = {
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
	expect_(script, 1, CONNECTED "0 > play 9000\n0 send fails 4096 a\n"
	    "0 log 4: stream: default: send: localhost\n0 close\n0 < lost\n"
	    RECONNECT(0, "1/2") "0 open fails\n"
	    "0 log 4: stream: default: connect: [localhost]:8000\n"
	    RECONNECT(5000, "2/2") "5000 open fails\n"
	    "5000 log 4: stream: default: connect: [localhost]:8000\n"
	    "5000 log 4: reconnect failed: giving up\n5000 close\n");
}
END_TEST

START_TEST(test_sender_never_connects)
{
	const struct step	script[] = { { NULL, NULL } };

	first_failure = last_failure = 1;
	expect_(script, 1, "0 open fails\n"
	    "0 log 4: stream: default: connect: [localhost]:8000\n"
	    "0 log 3: initial server connection failed\n");
}
END_TEST

START_TEST(test_sender_invalid)
{
	const char *const	bad[] = {
		"bad type", "bad empty", "bad unterminated", "bad tags",
		"bad metadata", "bad no-metadata", "bad size"
	};
	struct step		script[3];
	char			expected[1024];
	size_t			i;

	memset(script, 0, sizeof(script));
	script[0].when = "connected";
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		script[0].what = bad[i];
		(void)snprintf(expected, sizeof(expected), CONNECTED "0 > %s\n"
		    "0 log 3: the intake process sent an invalid message\n"
		    "0 close\n", bad[i]);
		expect_(script, 1, expected);
	}

	script[0].what = "play 5000";
	script[1].when = "500";
	script[1].what = "play 100";
	expect_(script, 1, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > play 100\n"
	    "500 log 3: the intake process sent an invalid message\n"
	    "500 close\n");
}
END_TEST

/* The intake process ends before the track does. */
START_TEST(test_sender_hang_up)
{
	const struct step	script[] = {
		{ "connected", "play 5000" },
		{ "500", "hang-up" },
		{ NULL, NULL }
	};
	const struct step	unread[] = {
		{ "0", "play 5000" },
		{ "500", "hang-up" },
		{ NULL, NULL }
	};

	expect_(script, 0, CONNECTED "0 > play 5000\n0 send 4096 a\n"
	    "500 > hang-up\n500 close\n");
	deaf = 1;
	expect_(unread, 0, "0 open\n"
	    "0 log 5: connected: http://localhost:8000/m\n"
	    "0 > play 5000\n0 send 4096 a\n500 > hang-up\n500 close\n");
}
END_TEST

START_TEST(test_sender_read_fails)
{
	struct step	script[] = {
		{ "connected", "directory" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	char		expected[1024];

	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > directory\n"
	    "0 log 3: /dir/file.ogg: %s\n0 < ended\n0 > hang-up\n0 close\n",
	    strerror(EISDIR));
	expect_(script, 0, expected);

	script[0].what = "write-only";
	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > write-only\n"
	    "0 log 3: /dir/file.ogg: %s\n0 < ended\n0 > hang-up\n0 close\n",
	    strerror(EBADF));
	expect_(script, 0, expected);

	tags[0] = NULL;
	expect_(script, 0, CONNECTED "0 > write-only\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n"
	    "0 log 5: no (more) data available on standard input\n"
	    "0 < ended\n0 > hang-up\n0 close\n");

	script[0].what = "directory";
	(void)snprintf(expected, sizeof(expected), CONNECTED "0 > directory\n"
	    "0 log 6: stream metadata: artist=\"Artist\" title=\"Title\"\n"
	    "0 metadata\n0 log 3: standard input: %s\n0 < ended\n"
	    "0 > hang-up\n0 close\n", strerror(EISDIR));
	expect_(script, 0, expected);
}
END_TEST

START_TEST(test_sender_status)
{
	const struct step	script[] = {
		{ "connected", "play 5000" },
		{ "ended", "play 100" },
		{ "ended", "hang-up" },
		{ NULL, NULL }
	};
	const char		expected[] = CONNECTED "0 > play 5000\n"
	    "0 send 4096 a\n1000 send 904 a\n1000 < ended\n1000 > play 100\n"
	    "1220 send 100 b\n1220 < ended\n1220 > hang-up\n1220 close\n";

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

START_TEST(test_sender_compose_track_long)
{
	struct imsgbuf	 channel;
	char		*title;
	const size_t	 most = SENDER_MSG_MAX - sizeof(int) - 12 -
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
	ck_assert_int_eq(sender_compose_track(&channel, -1, "", md), -1);
	ck_assert_uint_eq(imsgbuf_queuelen(&channel), 0);
	ck_assert_str_eq(trace, "0 log 3: cannot stream: /dir/file.ogg:"
	    " metadata longer than 1048576 bytes\n");
	mdata_destroy(&md);

	title[most] = '\0';
	md = metadata_(title);
	ck_assert_int_eq(sender_compose_track(&channel, -1, "", md), 0);
	ck_assert_uint_eq(imsgbuf_queuelen(&channel), 1);
	mdata_destroy(&md);

	free(title);
	imsgbuf_clear(&channel);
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
	tcase_add_test(tc_sender, test_sender_tracks);
	tcase_add_test(tc_sender, test_sender_live);
	tcase_add_test(tc_sender, test_sender_skip);
	tcase_add_test(tc_sender, test_sender_stuck);
	tcase_add_test(tc_sender, test_sender_metadata);
	tcase_add_test(tc_sender, test_sender_stdin);
	tcase_add_test(tc_sender, test_sender_reconnect);
	tcase_add_test(tc_sender, test_sender_gives_up);
	tcase_add_test(tc_sender, test_sender_never_connects);
	tcase_add_test(tc_sender, test_sender_invalid);
	tcase_add_test(tc_sender, test_sender_hang_up);
	tcase_add_test(tc_sender, test_sender_read_fails);
	tcase_add_test(tc_sender, test_sender_status);
	tcase_add_test(tc_sender, test_sender_compose_track_long);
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
	log_libc.vsyslog = log_fake_;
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
	sender_libc.clock_gettime = clock_fake_;
	sender_libc.poll = poll_fake_;
	sender_libc.read = read_fake_;
	saved_libshout = stream_libshout;
	stream_libshout.shout_open = open_fake_;
	stream_libshout.shout_close = close_fake_;
	stream_libshout.shout_set_metadata = set_metadata_fake_;
	stream_libshout.shout_send = send_fake_;
	stream_libshout.shout_delay = delay_fake_;

	memcpy(tags, names, sizeof(tags));
	position = "";
	length = 0;
	trace_len = 0;
	now = 0;
	deaf = 0;
	stall_at = fail_at = 0;
	first_failure = last_failure = 0;
	metadata_error = SHOUTERR_SUCCESS;
	read_errors = poll_errors = 0;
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
