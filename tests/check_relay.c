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

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "relay.h"
#include "relay_private.h"

#define ENCODERS	3
#define RAW_SIZE	(5 * RELAY_AHEAD_MAX / 2)
#define PIECE_SIZE	1000
#define UNEVEN_SIZE	5000
#define HEAD_SIZE	4096
#define STEP		10080
#define MAX_TURNS	100000
#define TIMEOUT_MS	3000

Suite * relay_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static struct relay_libc	saved_libc;
static struct relay		relay;
static struct pollfd		fds[ENCODERS + 1];
static int			decoder;
static int			from;
static int			encoders[ENCODERS];
static int			to[ENCODERS];
static int			error;

static ssize_t
read_fail_(int fd, void *buf, size_t size)
{
	(void)fd;
	(void)buf;
	(void)size;
	relay_libc.read = saved_libc.read;
	errno = error;

	return (-1);
}

static ssize_t
write_fail_(int fd, const void *buf, size_t len)
{
	(void)fd;
	(void)buf;
	(void)len;
	relay_libc.write = saved_libc.write;
	errno = error;

	return (-1);
}

static ssize_t
write_piece_(int fd, const void *buf, size_t len)
{
	return (write(fd, buf, PIECE_SIZE < len ? PIECE_SIZE : len));
}

static int
close_nothing_(int fd)
{
	ck_abort_msg("closes %d", fd);

	return (-1);
}

static int
close_changes_errno_(int fd)
{
	const int	ret = close(fd);

	errno = 0;

	return (ret);
}

static void
start_with_(const char *digits)
{
	int	p[2], i;

	ck_assert_int_eq(pipe(p), 0);
	from = p[0];
	decoder = p[1];
	for (i = 0; i < ENCODERS; i++) {
		encoders[i] = to[i] = -1;
		if (NULL == strchr(digits, '0' + i))
			continue;
		ck_assert_int_eq(pipe(p), 0);
		encoders[i] = p[0];
		to[i] = p[1];
	}
	relay_start(&relay, from, to);
}

static void
start_(void)
{
	start_with_("012");
}

/* d is the decoder, a digit an encoder. */
static void
expect_watched_(const char *expected)
{
	char	watched[ENCODERS + 2] = "";
	int	i, len = 0;

	memset(fds, 0xfe, sizeof(fds));
	relay_watch(&relay, fds);
	if (-1 != fds[0].fd) {
		ck_assert_int_eq(fds[0].fd, from);
		ck_assert_int_eq(fds[0].events, POLLIN);
		watched[len++] = 'd';
	}
	for (i = 0; i < ENCODERS; i++) {
		if (-1 == fds[i + 1].fd)
			continue;
		ck_assert_int_eq(fds[i + 1].fd, to[i]);
		ck_assert_int_eq(fds[i + 1].events, POLLOUT);
		watched[len++] = (char)('0' + i);
	}
	ck_assert_str_eq(watched, expected);
}

static int
is_ready_(int timeout)
{
	relay_watch(&relay, fds);

	return (0 < poll(fds, ENCODERS + 1, timeout));
}

static int
pass_(void)
{
	ck_assert_int_eq(is_ready_(TIMEOUT_MS), 1);

	return (relay_pass(&relay, fds));
}

static void
decode_(const char *str)
{
	const size_t	len = strlen(str);

	ck_assert_int_eq(write(decoder, str, len), (ssize_t)len);
}

static void
expect_encoder_gets_(int i, const char *expected)
{
	char	buf[64];
	ssize_t n;

	n = read(encoders[i], buf, sizeof(buf) - 1);
	ck_assert_int_ge(n, 0);
	buf[n] = '\0';
	ck_assert_str_eq(buf, expected);
}

static void
expect_all_get_(const char *expected)
{
	int	i;

	for (i = 0; i < ENCODERS; i++)
		expect_encoder_gets_(i, expected);
}

static void
expect_fed_(const char *expected)
{
	char	fed[ENCODERS + 1] = "";
	int	i, len = 0;

	for (i = 0; i < ENCODERS; i++) {
		if (relay_has_all(&relay, (size_t)i))
			fed[len++] = (char)('0' + i);
	}
	ck_assert_str_eq(fed, expected);
}

static void
expect_closed_(int fd)
{
	ck_assert_int_eq(fcntl(fd, F_GETFD), -1);
	ck_assert_int_eq(errno, EBADF);
}

static void
expect_all_closed_(void)
{
	int	i;

	expect_closed_(from);
	for (i = 0; i < ENCODERS; i++)
		expect_closed_(to[i]);
	expect_watched_("");
}

static void
fill_(int i, size_t *len)
{
	for (*len = 0; 1 == write(to[i], "x", 1); (*len)++)
		;
	ck_assert_int_eq(errno, EAGAIN);
}

static void
drain_(int i, size_t len)
{
	char	buf[4096];
	ssize_t n;

	for (; 0 < len; len -= (size_t)n) {
		n = read(encoders[i], buf,
		    sizeof(buf) < len ? sizeof(buf) : len);
		ck_assert_int_gt(n, 0);
	}
}

static void
fill_in_(char *data, size_t len, size_t offset)
{
	size_t	i;

	for (i = 0; i < len; i++, offset++)
		data[i] = (char)(offset * 31 + offset / 251);
}

static void
pass_all_(void)
{
	while (is_ready_(0))
		ck_assert_int_eq(relay_pass(&relay, fds), 1);
}

static size_t
read_at_(int i, size_t offset)
{
	char	got[UNEVEN_SIZE], expected[UNEVEN_SIZE];
	ssize_t n;

	n = read(encoders[i], got, sizeof(got));
	if (0 > n)
		return (0);
	fill_in_(expected, sizeof(expected), offset);
	ck_assert(0 == memcmp(got, expected, (size_t)n));

	return ((size_t)n);
}

static void
feed_(size_t len, size_t piece)
{
	char	raw[UNEVEN_SIZE];
	size_t	n, offset;

	for (; 0 < len; len -= n) {
		n = piece < len ? piece : len;
		offset = (size_t)relay.total;
		fill_in_(raw, n, offset);
		ck_assert_int_eq(write(decoder, raw, n), (ssize_t)n);
		pass_all_();
		ck_assert_uint_eq(read_at_(0, offset), n);
		ck_assert_uint_eq(read_at_(2, offset), n);
	}
}

static unsigned long long
join_(unsigned long long position)
{
	int	p[2];

	ck_assert_int_eq(pipe(p), 0);
	encoders[1] = p[0];
	to[1] = p[1];

	return (relay_join(&relay, 1, to[1], position));
}

static void
expect_joined_gets_(size_t skip, size_t offset, size_t end)
{
	char	got[UNEVEN_SIZE], expected[UNEVEN_SIZE];
	size_t	len;
	ssize_t n;

	for (; offset < end; offset += (size_t)n) {
		if (is_ready_(0))
			(void)relay_pass(&relay, fds);
		n = read(encoders[1], got, sizeof(got));
		ck_assert_int_gt(n, 0);
		len = HEAD_SIZE > offset ? HEAD_SIZE - offset : 0;
		fill_in_(expected, sizeof(expected), offset + skip);
		fill_in_(expected, len, offset);
		ck_assert(0 == memcmp(got, expected, (size_t)n));
	}
	ck_assert_uint_eq(offset, end);
}

static void
close_encoders_(void)
{
	int	i;

	for (i = 0; i < ENCODERS; i++) {
		if (0 <= encoders[i])
			ck_assert_int_eq(close(encoders[i]), 0);
		encoders[i] = -1;
	}
}

static void
close_programs_(void)
{
	ck_assert_int_eq(close(decoder), 0);
	close_encoders_();
}

START_TEST(test_relay_init)
{
	int	i;

	relay_libc.close = close_nothing_;
	expect_watched_("");
	relay_stop(&relay);
	for (i = 0; i < ENCODERS; i++)
		relay_drop(&relay, (size_t)i);
	expect_watched_("");
	expect_fed_("");
}
END_TEST

START_TEST(test_relay_pass)
{
	start_();
	expect_watched_("d");
	ck_assert_int_eq(is_ready_(0), 0);

	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("012");
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("abc");
	expect_watched_("d");

	decode_("de");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_fed_("");
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("012");
	expect_all_get_("de");
	expect_all_get_("");
	expect_all_closed_();
	close_encoders_();

	start_();
	expect_fed_("");
	relay_stop(&relay);
	expect_fed_("");
	close_programs_();
}
END_TEST

START_TEST(test_relay_unchanged)
{
	enum { STAYS, ENDS, IS_DROPPED, WAYS };
	const int	 way = _i % WAYS;
	const int	 leaves_at = way == STAYS ? -1 : _i / WAYS * 7;
	char		*raw = malloc(RAW_SIZE), *got[ENCODERS];
	size_t		 written = 0, len[ENCODERS] = { 0, 0, 0 };
	ssize_t 	 n;
	int		 i, turn, ret = 1;

	ck_assert_ptr_ne(raw, NULL);
	fill_in_(raw, RAW_SIZE, 0);
	if (_i / WAYS % 2)
		relay_libc.write = write_piece_;
	start_();
	ck_assert_int_ne(fcntl(decoder, F_SETFL, O_NONBLOCK), -1);
	for (i = 0; i < ENCODERS; i++) {
		got[i] = malloc(RAW_SIZE + 1);
		ck_assert_ptr_ne(got[i], NULL);
		ck_assert_int_ne(fcntl(encoders[i], F_SETFL, O_NONBLOCK), -1);
	}
	for (turn = 0; 0 < ret && MAX_TURNS > turn; turn++) {
		if (RAW_SIZE > written) {
			n = write(decoder, &raw[written], RAW_SIZE - written);
			written += 0 < n ? (size_t)n : 0;
			if (RAW_SIZE == written)
				ck_assert_int_eq(close(decoder), 0);
		}
		if (leaves_at == turn) {
			if (IS_DROPPED == way)
				relay_drop(&relay, 1);
			ck_assert_int_eq(close(encoders[1]), 0);
			encoders[1] = -1;
		}
		if (is_ready_(0))
			ret = relay_pass(&relay, fds);
		for (i = 0; i < ENCODERS; i++) {
			if (0 > encoders[i] || 0 != turn % (2 * i + 1))
				continue;
			n = read(encoders[i], &got[i][len[i]],
			    RAW_SIZE + 1 - len[i]);
			len[i] += 0 < n ? (size_t)n : 0;
		}
	}
	ck_assert_int_eq(ret, 0);
	expect_fed_(0 <= encoders[1] ? "012" : "02");
	for (i = 0; i < ENCODERS; i++) {
		while (0 <= encoders[i] && 0 < (n = read(encoders[i],
		    &got[i][len[i]], RAW_SIZE + 1 - len[i])))
			len[i] += (size_t)n;
		if (0 <= encoders[i]) {
			ck_assert_int_eq(n, 0);
			ck_assert_uint_eq(len[i], RAW_SIZE);
		}
		ck_assert(0 == memcmp(got[i], raw, len[i]));
		free(got[i]);
	}
	close_encoders_();
	free(raw);
}
END_TEST

START_TEST(test_relay_encoder_does_not_read)
{
	size_t	len;

	start_();
	fill_(1, &len);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("012");
	decode_("de");
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(0, "abc");
	expect_encoder_gets_(2, "abc");
	expect_watched_("d1");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("012");
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(0, "de");
	expect_encoder_gets_(2, "de");
	expect_watched_("d1");
	ck_assert_int_eq(is_ready_(0), 0);
	fds[2].revents = POLLOUT;
	ck_assert_int_eq(relay_pass(&relay, fds), 1);
	expect_watched_("d1");

	drain_(1, len);
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(1, "abcde");
	expect_watched_("d");
	close_programs_();
}
END_TEST

START_TEST(test_relay_one_encoder)
{
	const char	digit[] = { (char)('0' + _i), '\0' };
	size_t		len;

	start_with_(digit);
	fill_(_i, &len);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_(digit);
	drain_(_i, len);
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(_i, "abc");
	expect_watched_("d");
	close_programs_();
}
END_TEST

START_TEST(test_relay_ahead)
{
	const int	a = (_i + 1) % ENCODERS, b = (_i + 2) % ENCODERS;
	const size_t	limit = UNEVEN_SIZE + RELAY_AHEAD_MAX;
	const char	both[] = { 'd', (char)('0' + _i), '\0' };
	char		raw[UNEVEN_SIZE];
	size_t		written = 0, offset = 0, filled, len;

	start_();
	ck_assert_int_ne(fcntl(encoders[_i], F_SETFL, O_NONBLOCK), -1);
	while (offset < limit) {
		expect_watched_(UNEVEN_SIZE < offset ? both : "d");
		fill_in_(raw, sizeof(raw), written);
		ck_assert_int_eq(write(decoder, raw, sizeof(raw)),
		    sizeof(raw));
		written += sizeof(raw);
		pass_all_();
		len = sizeof(raw) < limit - offset ? sizeof(raw) :
		    limit - offset;
		ck_assert_uint_eq(read_at_(a, offset), len);
		ck_assert_uint_eq(read_at_(b, offset), len);
		if (0 == offset) {
			ck_assert_uint_eq(read_at_(_i, offset), len);
			fill_(_i, &filled);
		}
		offset += len;
	}
	ck_assert_uint_lt(offset, written);
	expect_watched_(&both[1]);

	drain_(_i, filled);
	for (offset = sizeof(raw); offset < written;
	    offset += read_at_(_i, offset))
		pass_all_();
	expect_watched_("d");
	ck_assert_uint_eq(read_at_(a, limit), written - limit);
	ck_assert_uint_eq(read_at_(b, limit), written - limit);
	close_programs_();
}
END_TEST

START_TEST(test_relay_is_held_up)
{
	const char	raw[4096] = { 0 };
	size_t		left = RELAY_AHEAD_MAX - 1, len, n;

	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 0);
	start_();
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 0);
	fill_(1, &len);
	for (; 0 < left; left -= n) {
		n = sizeof(raw) < left ? sizeof(raw) : left;
		ck_assert_int_eq(write(decoder, raw, n), (ssize_t)n);
		pass_all_();
		drain_(0, n);
		drain_(2, n);
	}
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 0);
	decode_("a");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 0);
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("1");
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 1);
	ck_assert_int_eq(relay_is_held_up(&relay, 2, 1), 1);
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 2), 0);
	ck_assert_int_eq(relay_is_held_up(&relay, 1, 0), 0);
	ck_assert_int_eq(relay_is_held_up(&relay, 1, 1), 0);

	relay_drop(&relay, 0);
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1), 0);
	ck_assert_int_eq(relay_is_held_up(&relay, 2, 1), 1);
	drain_(1, len);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(relay_is_held_up(&relay, 2, 1), 0);
	close_programs_();
}
END_TEST

START_TEST(test_relay_limit)
{
	start_();
	relay_limit(&relay, 3);
	decode_("abcde");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_uint_eq(relay.total, 3);
	expect_watched_("012");
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("abc");
	expect_watched_("");
	relay_limit(&relay, 2);
	expect_watched_("");
	relay_limit(&relay, 4);
	expect_watched_("d");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_uint_eq(relay.total, 4);
	expect_all_get_("d");
	expect_watched_("");
	relay_stop(&relay);
	ck_assert_uint_eq(relay.total, 4);
	close_programs_();

	start_();
	ck_assert_uint_eq(relay.total, 0);
	decode_("abcde");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_uint_eq(relay.total, 5);
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("abcde");
	relay_stop(&relay);
	close_programs_();
}
END_TEST

START_TEST(test_relay_limit_at_the_end)
{
	start_();
	relay_limit(&relay, 2);
	decode_("ab");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("");
	expect_fed_("");
	relay_limit(&relay, 3);
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("012");
	ck_assert_uint_eq(relay.total, 2);
	expect_all_get_("ab");
	expect_all_closed_();
	close_encoders_();
}
END_TEST

START_TEST(test_relay_is_waiting)
{
	ck_assert_int_eq(relay_is_waiting(&relay, 0), 0);
	start_with_("01");
	ck_assert_int_eq(relay_is_waiting(&relay, 0), 1);
	ck_assert_int_eq(relay_is_waiting(&relay, 2), 0);
	decode_("a");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(relay_is_waiting(&relay, 0), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(relay_is_waiting(&relay, 0), 1);
	relay_drop(&relay, 0);
	ck_assert_int_eq(relay_is_waiting(&relay, 0), 0);
	ck_assert_int_eq(relay_is_waiting(&relay, 1), 1);
	close_programs_();
}
END_TEST

START_TEST(test_relay_decoder_ends)
{
	enum { GOES_ON, ENDS, IS_DROPPED };
	const int	fails = _i / 3;
	size_t		len;

	start_();
	fill_(1, &len);
	decode_("abc");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_fed_("");
	if (fails) {
		relay_libc.read = read_fail_;
		error = EIO;
	}
	ck_assert_int_eq(pass_(), fails ? -1 : 1);
	if (fails)
		ck_assert_int_eq(errno, EIO);
	expect_fed_("02");
	expect_closed_(from);
	expect_closed_(to[0]);
	expect_closed_(to[2]);
	expect_watched_("1");

	switch (_i % 3) {
	case GOES_ON:
		drain_(1, len);
		ck_assert_int_eq(pass_(), 0);
		expect_fed_("012");
		expect_all_get_("abc");
		break;
	case ENDS:
		ck_assert_int_eq(close(encoders[1]), 0);
		encoders[1] = -1;
		ck_assert_int_eq(pass_(), 0);
		expect_fed_("02");
		break;
	default:
		relay_drop(&relay, 1);
		expect_fed_("02");
		break;
	}
	expect_all_closed_();
	close_encoders_();
}
END_TEST

START_TEST(test_relay_encoder_ends)
{
	start_();
	ck_assert_int_eq(close(encoders[1]), 0);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_closed_(to[1]);
	expect_watched_("d");
	decode_("de");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("02");
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(0, "abcde");
	expect_encoder_gets_(2, "abcde");
	encoders[1] = -1;
	close_encoders_();

	decode_("f");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	relay_stop_unused(&relay);
	expect_all_closed_();
	ck_assert_int_eq(write(decoder, "g", 1), -1);
	ck_assert_int_eq(errno, EPIPE);
	ck_assert_int_eq(close(decoder), 0);
}
END_TEST

START_TEST(test_relay_drop)
{
	size_t	len;
	int	i;

	start_();
	fill_(1, &len);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("d1");
	relay_drop(&relay, 1);
	expect_closed_(to[1]);
	drain_(1, len);
	expect_encoder_gets_(1, "");
	expect_watched_("d");
	relay_drop(&relay, 1);

	decode_("de");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("02");
	relay_drop(&relay, 0);
	relay_stop_unused(&relay);
	expect_watched_("2");
	expect_encoder_gets_(0, "abc");
	expect_encoder_gets_(0, "");
	relay_drop(&relay, 2);
	expect_watched_("d");
	relay_stop_unused(&relay);
	expect_all_closed_();
	relay_stop_unused(&relay);
	for (i = 0; i < ENCODERS; i++)
		relay_drop(&relay, (size_t)i);
	expect_watched_("");
	close_programs_();
}
END_TEST

START_TEST(test_relay_start_without_one)
{
	const char	*others[ENCODERS] = { "12", "02", "01" };
	int		 i;

	start_with_(others[_i]);
	expect_watched_("d");
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("d");
	for (i = 0; i < ENCODERS; i++) {
		if (i != _i)
			expect_encoder_gets_(i, "abc");
	}
	close_programs_();
}
END_TEST

START_TEST(test_relay_start_without_any)
{
	int	p[2], i;

	ck_assert_int_eq(pipe(p), 0);
	from = p[0];
	for (i = 0; i < ENCODERS; i++)
		to[i] = -1;
	relay_start(&relay, from, to);
	expect_watched_("d");
	relay_stop_unused(&relay);
	expect_all_closed_();
	ck_assert_int_eq(close(p[1]), 0);
}
END_TEST

START_TEST(test_relay_read_fails)
{
	start_();
	decode_("abc");
	relay_libc.read = read_fail_;
	relay_libc.close = close_changes_errno_;
	error = EIO;
	ck_assert_int_eq(pass_(), -1);
	ck_assert_int_eq(errno, EIO);
	expect_fed_("012");
	expect_all_closed_();
	expect_all_get_("");
	close_programs_();
}
END_TEST

START_TEST(test_relay_interrupted)
{
	static const int	errors[] = { EINTR, EAGAIN };

	error = errors[_i];
	start_();
	decode_("abc");
	relay_libc.read = read_fail_;
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("d");
	ck_assert_int_eq(pass_(), 1);
	relay_libc.write = write_fail_;
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("d0");
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("abc");
	expect_watched_("d");
	close_programs_();
}
END_TEST

static const struct {
	size_t			total;
	unsigned long long	position;
	size_t			start;
} joins[] = {
	{ 0, 0, 0 },
	{ 0, 1, 0 },
	{ 4000, 4000, 0 },
	{ HEAD_SIZE, HEAD_SIZE, 0 },
	{ STEP + HEAD_SIZE - 1, STEP, 0 },
	{ STEP + HEAD_SIZE, STEP, STEP },
	{ 50000, 0, 0 },
	{ 50000, STEP - 1, 0 },
	{ 50000, STEP, STEP },
	{ 50000, 2 * STEP - 1, STEP },
	{ 50000, 45903, 4 * STEP },
	{ 50000, 50000, 4 * STEP },
	{ 50000, ULLONG_MAX, 4 * STEP }
};
#define NUM_JOINS	(int)(sizeof(joins) / sizeof(joins[0]))

START_TEST(test_relay_join)
{
	const size_t	total = joins[_i / 2].total;
	const size_t	start = joins[_i / 2].start;

	if (_i % 2)
		relay_libc.write = write_piece_;
	start_with_("02");
	feed_(total, _i % 2 ? PIECE_SIZE : UNEVEN_SIZE);
	expect_watched_("d");
	ck_assert_uint_eq(join_(joins[_i / 2].position), start);
	ck_assert_int_eq(fcntl(to[1], F_GETFL) & O_NONBLOCK, O_NONBLOCK);
	expect_watched_(0 < total ? "d1" : "d");
	expect_joined_gets_(start, 0, total - start);
	expect_watched_("d");

	feed_(STEP, UNEVEN_SIZE);
	expect_joined_gets_(start, total - start, total - start + STEP);
	expect_fed_("");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("012");
	expect_all_get_("");
	expect_all_closed_();
	close_encoders_();
}
END_TEST

static const struct {
	size_t			more;
	unsigned long long	position;
	size_t			start;
} long_tracks[] = {
	{ 0, 0, 0 },
	{ 1, 0, STEP },
	{ STEP, 0, STEP },
	{ STEP + 1, 2 * STEP - 1, 2 * STEP },
	{ STEP + 1, 4 * STEP - 1, 3 * STEP },
	{ STEP + 1, ULLONG_MAX, 832 * STEP }
};
#define NUM_LONG_TRACKS	(int)(sizeof(long_tracks) / sizeof(long_tracks[0]))

START_TEST(test_relay_join_long_track)
{
	const size_t	total = RELAY_AHEAD_MAX + long_tracks[_i].more;
	const size_t	start = long_tracks[_i].start;

	start_with_("02");
	feed_(total, UNEVEN_SIZE);
	ck_assert_uint_eq(join_(long_tracks[_i].position), start);
	expect_watched_(RELAY_AHEAD_MAX == total - start ? "1" : "d1");
	ck_assert_int_eq(relay_is_held_up(&relay, 0, 1),
	    RELAY_AHEAD_MAX == total - start);
	expect_joined_gets_(start, 0, total - start);
	expect_watched_("d");
	close_programs_();
}
END_TEST

START_TEST(test_relay_join_does_not_read)
{
	size_t	len;

	start_with_("02");
	feed_(STEP + HEAD_SIZE + 3, UNEVEN_SIZE);
	ck_assert_uint_eq(join_(STEP), STEP);
	fill_(1, &len);
	fds[0].revents = fds[1].revents = fds[3].revents = 0;
	fds[2].revents = POLLOUT;
	ck_assert_int_eq(relay_pass(&relay, fds), 1);
	expect_watched_("d1");
	drain_(1, len);
	expect_joined_gets_(STEP, 0, HEAD_SIZE + 3);
	relay_drop(&relay, 1);
	expect_closed_(to[1]);
	expect_watched_("d");
	close_programs_();
}
END_TEST

START_TEST(test_relay_join_after_the_end)
{
	char	last;
	size_t	len;

	start_with_("02");
	feed_(30000, UNEVEN_SIZE);
	fill_(0, &len);
	fill_in_(&last, 1, 30000);
	ck_assert_int_eq(write(decoder, &last, 1), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_uint_eq(read_at_(2, 30000), 1);
	expect_fed_("2");

	ck_assert_uint_eq(join_(STEP), STEP);
	expect_watched_("01");
	expect_joined_gets_(STEP, 0, 30001 - STEP);
	expect_encoder_gets_(1, "");
	expect_fed_("12");
	expect_closed_(to[1]);
	ck_assert_int_eq(close(encoders[1]), 0);

	drain_(0, len);
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("012");
	encoders[1] = -1;
	close_encoders_();
}
END_TEST

START_TEST(test_relay_join_without_data)
{
	start_with_("02");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("02");
	ck_assert_uint_eq(join_(0), 0);
	expect_fed_("012");
	expect_closed_(to[1]);
	expect_watched_("");
	close_encoders_();
}
END_TEST

START_TEST(test_relay_join_next_track)
{
	start_();
	decode_("old");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 0);
	expect_fed_("012");
	close_encoders_();
	relay_stop(&relay);

	start_with_("02");
	feed_(STEP + HEAD_SIZE, PIECE_SIZE);
	ck_assert_uint_eq(join_(STEP), STEP);
	expect_fed_("");
	expect_joined_gets_(STEP, 0, HEAD_SIZE);
	relay_drop(&relay, 1);
	ck_assert_int_eq(close(encoders[1]), 0);
	ck_assert_uint_eq(join_(STEP), STEP);
	relay_stop(&relay);
	close_programs_();

	start_();
	decode_("new");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("new");
	close_programs_();
}
END_TEST

START_TEST(test_relay_can_join)
{
	ck_assert_int_eq(relay_can_join(&relay, 0), 0);
	start_with_("02");
	ck_assert_int_eq(relay_can_join(&relay, 0), 1);
	ck_assert_int_eq(relay_can_join(&relay, ULLONG_MAX), 1);
	decode_("abc");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(relay_can_join(&relay, 3), 1);
	ck_assert_int_eq(pass_(), 0);
	ck_assert_int_eq(relay_can_join(&relay, 2), 1);
	ck_assert_int_eq(relay_can_join(&relay, 3), 0);
	relay_stop(&relay);
	ck_assert_int_eq(relay_can_join(&relay, 0), 0);
	close_encoders_();

	start_with_("02");
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	relay_drop(&relay, 0);
	ck_assert_int_eq(relay_can_join(&relay, 0), 1);
	relay_drop(&relay, 2);
	ck_assert_int_eq(relay_can_join(&relay, 0), 1);
	relay_stop_unused(&relay);
	ck_assert_int_eq(relay_can_join(&relay, 0), 0);
	close_programs_();
}
END_TEST

START_TEST(test_relay_goes_on_without_encoders)
{
	const size_t	fed = STEP + HEAD_SIZE, more = 2 * PIECE_SIZE;
	char		raw[2 * PIECE_SIZE];

	start_with_("02");
	feed_(fed, PIECE_SIZE);
	relay_drop(&relay, 0);
	relay_drop(&relay, 2);
	fill_in_(raw, more, fed);
	ck_assert_int_eq(write(decoder, raw, more), (ssize_t)more);
	relay_limit(&relay, fed + 1);
	pass_all_();
	ck_assert_uint_eq(relay.total, fed + 1);
	expect_watched_("");
	relay_limit(&relay, ULLONG_MAX);
	pass_all_();
	ck_assert_uint_eq(relay.total, fed + more);
	expect_watched_("d");
	ck_assert_uint_eq(join_(STEP), STEP);
	expect_joined_gets_(STEP, 0, HEAD_SIZE + more);
	expect_watched_("d");
	relay_stop(&relay);
	close_programs_();
}
END_TEST

static void
start_live_(void)
{
	int	p[2], i;

	ck_assert_int_eq(pipe(p), 0);
	from = p[0];
	decoder = p[1];
	for (i = 0; i < ENCODERS; i++)
		encoders[i] = to[i] = -1;
	relay_start_live(&relay, from);
}

START_TEST(test_relay_live)
{
	char	raw[4096];
	size_t	written, filled;

	ck_assert_int_eq(relay_is_reading(&relay), 0);
	start_live_();
	ck_assert_int_eq(relay_is_reading(&relay), 1);
	expect_watched_("d");
	decode_("abc");
	pass_all_();
	ck_assert_uint_eq(join_(3), 0);
	expect_watched_("d1");
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_(1, "abc");

	fill_(1, &filled);
	memset(raw, 0, sizeof(raw));
	for (written = 0; written < RELAY_AHEAD_MAX;
	    written += sizeof(raw)) {
		ck_assert_int_eq(relay_is_full(&relay, 1), 0);
		expect_watched_(0 == written ? "d" : "d1");
		ck_assert_int_eq(write(decoder, raw, sizeof(raw)),
		    sizeof(raw));
		pass_all_();
	}
	ck_assert_int_eq(relay_is_full(&relay, 1), 1);
	ck_assert_int_eq(relay_is_full(&relay, 0), 0);
	expect_watched_("1");
	relay_drop(&relay, 1);
	ck_assert_int_eq(relay_is_full(&relay, 1), 0);
	expect_watched_("d");

	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 0);
	ck_assert_int_eq(relay_is_reading(&relay), 0);
	close_encoders_();
	relay_stop(&relay);
	start_();
	fill_(1, &filled);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	expect_watched_("012");
	close_programs_();
}
END_TEST

START_TEST(test_relay_step_holds_whole_samples)
{
	int	channels, bytes;

	for (channels = 1; channels <= 8; channels++) {
		for (bytes = 1; bytes <= 4; bytes++)
			ck_assert_int_eq(RELAY_STEP % (channels * bytes), 0);
	}
}
END_TEST

START_TEST(test_relay_stop)
{
	start_();
	decode_("old");
	ck_assert_int_eq(pass_(), 1);
	relay_drop(&relay, 1);
	relay_stop(&relay);
	expect_all_closed_();
	expect_all_get_("");
	close_programs_();

	start_();
	expect_watched_("d");
	decode_("new");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_all_get_("new");
	close_programs_();
}
END_TEST

START_TEST(test_relay_destroy)
{
	int	i;

	start_();
	relay_destroy(&relay);
	expect_closed_(from);
	for (i = 0; i < ENCODERS; i++)
		expect_closed_(to[i]);
	expect_all_get_("");
	close_programs_();
	relay_init(&relay, ENCODERS);
}
END_TEST

Suite *
relay_suite(void)
{
	Suite	*s;
	TCase	*tc_relay;

	s = suite_create("Relay");

	tc_relay = tcase_create("Relay");
	tcase_set_timeout(tc_relay, 30);
	tcase_add_checked_fixture(tc_relay, setup_checked, teardown_checked);
	tcase_add_test(tc_relay, test_relay_init);
	tcase_add_test(tc_relay, test_relay_pass);
	tcase_add_loop_test(tc_relay, test_relay_unchanged, 0, 48);
	tcase_add_test(tc_relay, test_relay_encoder_does_not_read);
	tcase_add_loop_test(tc_relay, test_relay_one_encoder, 0, ENCODERS);
	tcase_add_loop_test(tc_relay, test_relay_ahead, 0, ENCODERS);
	tcase_add_test(tc_relay, test_relay_is_held_up);
	tcase_add_test(tc_relay, test_relay_limit);
	tcase_add_test(tc_relay, test_relay_limit_at_the_end);
	tcase_add_test(tc_relay, test_relay_is_waiting);
	tcase_add_loop_test(tc_relay, test_relay_decoder_ends, 0, 6);
	tcase_add_test(tc_relay, test_relay_encoder_ends);
	tcase_add_test(tc_relay, test_relay_drop);
	tcase_add_loop_test(tc_relay, test_relay_start_without_one, 0,
	    ENCODERS);
	tcase_add_test(tc_relay, test_relay_start_without_any);
	tcase_add_test(tc_relay, test_relay_read_fails);
	tcase_add_loop_test(tc_relay, test_relay_interrupted, 0, 2);
	tcase_add_loop_test(tc_relay, test_relay_join, 0, 2 * NUM_JOINS);
	tcase_add_loop_test(tc_relay, test_relay_join_long_track, 0,
	    NUM_LONG_TRACKS);
	tcase_add_test(tc_relay, test_relay_join_does_not_read);
	tcase_add_test(tc_relay, test_relay_join_after_the_end);
	tcase_add_test(tc_relay, test_relay_join_without_data);
	tcase_add_test(tc_relay, test_relay_join_next_track);
	tcase_add_test(tc_relay, test_relay_can_join);
	tcase_add_test(tc_relay, test_relay_goes_on_without_encoders);
	tcase_add_test(tc_relay, test_relay_live);
	tcase_add_test(tc_relay, test_relay_step_holds_whole_samples);
	tcase_add_test(tc_relay, test_relay_stop);
	tcase_add_test(tc_relay, test_relay_destroy);
	suite_add_tcase(s, tc_relay);

	return (s);
}

void
setup_checked(void)
{
	(void)signal(SIGPIPE, SIG_IGN);
	saved_libc = relay_libc;
	memset(&relay, 0xff, sizeof(relay));
	relay_init(&relay, ENCODERS);
}

void
teardown_checked(void)
{
	relay_destroy(&relay);
	relay_libc = saved_libc;
	(void)signal(SIGPIPE, SIG_DFL);
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = relay_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
