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

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "relay.h"
#include "relay_private.h"

#define RAW_SIZE	300000
#define PIECE_SIZE	1000
#define TIMEOUT_MS	3000

Suite * relay_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static struct relay_libc	saved_libc;
static struct relay		relay;
static int			decoder;
static int			encoder;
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
close_changes_errno_(int fd)
{
	const int	ret = close(fd);

	errno = 0;

	return (ret);
}

static void
start_(void)
{
	int	from[2], to[2];

	ck_assert_int_eq(pipe(from), 0);
	ck_assert_int_eq(pipe(to), 0);
	decoder = from[1];
	encoder = to[0];
	relay_start(&relay, from[0], to[1]);
}

static void
expect_watch_(int fd, short events)
{
	struct pollfd	fds;

	relay_watch(&relay, &fds);
	ck_assert_int_eq(fds.fd, fd);
	ck_assert_int_eq(fds.events, events);
}

static int
is_ready_(int timeout)
{
	struct pollfd	fds;

	relay_watch(&relay, &fds);

	return (poll(&fds, 1, timeout));
}

static int
pass_(void)
{
	ck_assert_int_eq(is_ready_(TIMEOUT_MS), 1);

	return (relay_pass(&relay));
}

static void
decode_(const char *str)
{
	const size_t	len = strlen(str);

	ck_assert_int_eq(write(decoder, str, len), (ssize_t)len);
}

static void
expect_encoder_gets_(const char *expected)
{
	char	buf[64];
	ssize_t n;

	n = read(encoder, buf, sizeof(buf) - 1);
	ck_assert_int_ge(n, 0);
	buf[n] = '\0';
	ck_assert_str_eq(buf, expected);
}

static void
expect_encoder_input_ends_(void)
{
	char	c;

	ck_assert_int_eq(read(encoder, &c, 1), 0);
}

static void
expect_closed_(int from, int to)
{
	ck_assert_int_eq(fcntl(from, F_GETFD), -1);
	ck_assert_int_eq(errno, EBADF);
	ck_assert_int_eq(fcntl(to, F_GETFD), -1);
	ck_assert_int_eq(errno, EBADF);
	expect_watch_(-1, POLLIN);
}

START_TEST(test_relay_init)
{
	expect_watch_(-1, POLLIN);
	relay_stop(&relay);
	expect_watch_(-1, POLLIN);
}
END_TEST

START_TEST(test_relay_pass)
{
	int	from, to;

	start_();
	from = relay.from;
	to = relay.to;
	expect_watch_(from, POLLIN);
	ck_assert_int_eq(is_ready_(0), 0);

	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	expect_watch_(to, POLLOUT);
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_("abc");
	expect_watch_(from, POLLIN);

	decode_("de");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 0);
	expect_encoder_gets_("de");
	expect_encoder_input_ends_();
	expect_closed_(from, to);
	ck_assert_int_eq(close(encoder), 0);
}
END_TEST

START_TEST(test_relay_unchanged)
{
	char	*raw = malloc(RAW_SIZE), *got = malloc(RAW_SIZE + 1);
	size_t	 written = 0, len = 0;
	ssize_t  n;
	int	 i, ret = 1;

	ck_assert_ptr_ne(raw, NULL);
	ck_assert_ptr_ne(got, NULL);
	for (i = 0; i < RAW_SIZE; i++)
		raw[i] = (char)(i * 31 + i / 251);
	if (_i)
		relay_libc.write = write_piece_;
	start_();
	ck_assert_int_ne(fcntl(decoder, F_SETFL, O_NONBLOCK), -1);
	ck_assert_int_ne(fcntl(encoder, F_SETFL, O_NONBLOCK), -1);
	for (i = 0; 0 < ret; i++) {
		if (RAW_SIZE > written) {
			n = write(decoder, &raw[written], RAW_SIZE - written);
			written += 0 < n ? (size_t)n : 0;
			if (RAW_SIZE == written)
				ck_assert_int_eq(close(decoder), 0);
		}
		if (0 < is_ready_(0))
			ret = relay_pass(&relay);
		else {
			n = read(encoder, &got[len], RAW_SIZE + 1 - len);
			ck_assert_int_gt(n, 0);
			len += (size_t)n;
		}
	}
	ck_assert_int_eq(ret, 0);
	while (0 < (n = read(encoder, &got[len], RAW_SIZE + 1 - len)))
		len += (size_t)n;
	ck_assert_int_eq(n, 0);
	ck_assert_uint_eq(len, RAW_SIZE);
	ck_assert(0 == memcmp(got, raw, RAW_SIZE));
	ck_assert_int_eq(close(encoder), 0);
	free(raw);
	free(got);
}
END_TEST

START_TEST(test_relay_encoder_does_not_read)
{
	char	buf[4096];
	size_t	len = 0;
	ssize_t n;

	start_();
	while (1 == write(relay.to, "x", 1))
		len++;
	ck_assert_int_eq(errno, EAGAIN);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(is_ready_(0), 0);
	ck_assert_int_eq(relay_pass(&relay), 1);
	expect_watch_(relay.to, POLLOUT);

	for (; 0 < len; len -= (size_t)n) {
		n = read(encoder, buf, sizeof(buf) < len ? sizeof(buf) : len);
		ck_assert_int_gt(n, 0);
	}
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_("abc");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(close(encoder), 0);
}
END_TEST

START_TEST(test_relay_encoder_gone)
{
	int	from, to;

	start_();
	from = relay.from;
	to = relay.to;
	ck_assert_int_eq(close(encoder), 0);
	decode_("abc");
	ck_assert_int_eq(pass_(), 1);
	relay_libc.close = close_changes_errno_;
	ck_assert_int_eq(pass_(), -1);
	ck_assert_int_eq(errno, EPIPE);
	expect_closed_(from, to);
	ck_assert_int_eq(write(decoder, "abc", 3), -1);
	ck_assert_int_eq(errno, EPIPE);
	ck_assert_int_eq(close(decoder), 0);
}
END_TEST

START_TEST(test_relay_read_fails)
{
	int	from, to;

	start_();
	from = relay.from;
	to = relay.to;
	decode_("abc");
	relay_libc.read = read_fail_;
	error = EIO;
	ck_assert_int_eq(pass_(), -1);
	ck_assert_int_eq(errno, EIO);
	expect_closed_(from, to);
	expect_encoder_input_ends_();
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(close(encoder), 0);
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
	expect_watch_(relay.from, POLLIN);
	ck_assert_int_eq(pass_(), 1);
	relay_libc.write = write_fail_;
	ck_assert_int_eq(pass_(), 1);
	expect_watch_(relay.to, POLLOUT);
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_("abc");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(close(encoder), 0);
}
END_TEST

START_TEST(test_relay_stop)
{
	int	from, to;

	start_();
	from = relay.from;
	to = relay.to;
	decode_("old");
	ck_assert_int_eq(pass_(), 1);
	relay_stop(&relay);
	expect_closed_(from, to);
	expect_encoder_input_ends_();
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(close(encoder), 0);

	start_();
	decode_("new");
	ck_assert_int_eq(pass_(), 1);
	ck_assert_int_eq(pass_(), 1);
	expect_encoder_gets_("new");
	ck_assert_int_eq(close(decoder), 0);
	ck_assert_int_eq(close(encoder), 0);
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
	tcase_add_loop_test(tc_relay, test_relay_unchanged, 0, 2);
	tcase_add_test(tc_relay, test_relay_encoder_does_not_read);
	tcase_add_test(tc_relay, test_relay_encoder_gone);
	tcase_add_test(tc_relay, test_relay_read_fails);
	tcase_add_loop_test(tc_relay, test_relay_interrupted, 0, 2);
	tcase_add_test(tc_relay, test_relay_stop);
	suite_add_tcase(s, tc_relay);

	return (s);
}

void
setup_checked(void)
{
	(void)signal(SIGPIPE, SIG_IGN);
	saved_libc = relay_libc;
	memset(&relay, 0xff, sizeof(relay));
	relay_init(&relay);
}

void
teardown_checked(void)
{
	relay_stop(&relay);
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
