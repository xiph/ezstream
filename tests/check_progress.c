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
#include <imsg.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "log_private.h"
#include "progress.h"
#include "progress_private.h"
#include "streamer.h"
#include "xalloc.h"

#include "hooks.h"

Suite * progress_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	log_fake_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

static struct progress_libc	saved_libc;
static struct progress		progress;
static struct imsgbuf		ends[2];
static long long		now_ms;
static char			logged[1024];

static int
clock_fake_(clockid_t id, struct timespec *ts)
{
	ck_assert_int_eq((int)id, (int)CLOCK_MONOTONIC);
	ts->tv_sec = 1000 + (time_t)(now_ms / 1000);
	ts->tv_nsec = (long)(now_ms % 1000) * 1000000L;

	return (0);
}

static void
log_fake_(int priority, const char *fmt, va_list ap)
{
	const size_t	len = strlen(logged);
	const int	num = snprintf(&logged[len], sizeof(logged) - len,
			    "%d ", priority);

	(void)vsnprintf(&logged[len + (size_t)num],
	    sizeof(logged) - len - (size_t)num, fmt, ap);
	(void)snprintf(&logged[strlen(logged)],
	    sizeof(logged) - strlen(logged), "\n");
}

static void
expect_logged_(const char *expected)
{
	ck_assert_str_eq(logged, expected);
	logged[0] = '\0';
}

static int
receive_(size_t who)
{
	struct imsg	msg;
	int		ret;

	ck_assert_int_eq(imsgbuf_flush(&ends[0]), 0);
	ck_assert_int_eq(imsgbuf_read(&ends[1]), 1);
	ck_assert_int_eq((int)imsgbuf_get(&ends[1], &msg), 1);
	ret = progress_receive(&progress, who, &msg);
	imsg_free(&msg);

	return (ret);
}

static void
tell_(size_t who, int pause, const char *what)
{
	progress_report(&ends[0], pause, what, "");
	ck_assert_int_eq(receive_(who), 1);
}

static void
tell_meanwhile_(size_t who, const char *what)
{
	progress_report_meanwhile(&ends[0], what, "");
	ck_assert_int_eq(receive_(who), 1);
}

START_TEST(test_progress_report)
{
	struct imsg	 msg;
	struct ibuf	 data;
	char		*name;

	progress_report(&ends[0], 70000, "file ", "/dir/a b");
	ck_assert_uint_eq(imsgbuf_queuelen(&ends[0]), 0);
	ck_assert_int_eq(imsgbuf_read(&ends[1]), 1);
	ck_assert_int_eq((int)imsgbuf_get(&ends[1], &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), STREAMER_WAITS);
	ck_assert_uint_eq(imsg_get_id(&msg), 70000);
	ck_assert_int_eq(imsg_get_ibuf(&msg, &data), 0);
	ck_assert_uint_eq(ibuf_size(&data), 14);
	ck_assert_str_eq(ibuf_data(&data), "file /dir/a b");
	imsg_free(&msg);

	/* No file has a longer name. */
	name = calloc(PATH_MAX * 2, 1);
	ck_assert_ptr_ne(name, NULL);
	memset(name, 'n', PATH_MAX * 2 - 1);
	progress_report(&ends[0], 0, "file ", name);
	ck_assert_int_eq(imsgbuf_read(&ends[1]), 1);
	ck_assert_int_eq((int)imsgbuf_get(&ends[1], &msg), 1);
	ck_assert_int_eq(imsg_get_ibuf(&msg, &data), 0);
	ck_assert_uint_eq(ibuf_size(&data), PATH_MAX + 64);
	ck_assert_uint_eq(strlen(ibuf_data(&data)), PATH_MAX + 63);
	imsg_free(&msg);
	free(name);

	progress_report_meanwhile(&ends[0], "server ", "x");
	ck_assert_int_eq(imsgbuf_read(&ends[1]), 1);
	ck_assert_int_eq((int)imsgbuf_get(&ends[1], &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), STREAMER_MEANWHILE);
	ck_assert_uint_eq(imsg_get_id(&msg), 0);
	ck_assert_int_eq(imsg_get_ibuf(&msg, &data), 0);
	ck_assert_uint_eq(ibuf_size(&data), 9);
	ck_assert_str_eq(ibuf_data(&data), "server x");
	imsg_free(&msg);
}
END_TEST

START_TEST(test_progress_late)
{
	tell_(STREAMER_STREAM, 0, "server x");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 9999;
	ck_assert_int_eq(progress_timeout(&progress), 1);
	progress_check(&progress);
	expect_logged_("");

	now_ms++;
	ck_assert_int_eq(progress_timeout(&progress), 0);
	progress_check(&progress);
	expect_logged_("4 still waiting for server x\n");
	ck_assert_int_eq(progress_timeout(&progress), -1);
	now_ms += 50000;
	progress_check(&progress);
	expect_logged_("");

	tell_(STREAMER_STREAM, 0, "server x");
	expect_logged_("4 waited 60 seconds for server x\n");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 20000;
	ck_assert_int_eq(progress_timeout(&progress), 0);
	tell_(STREAMER_STREAM, 0, "data from y");
	expect_logged_("");
}
END_TEST

START_TEST(test_progress_meanwhile)
{
	tell_(STREAMER_STREAM, 0, "data from y");
	now_ms += 4200;
	tell_meanwhile_(STREAMER_STREAM, "server x");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 1300;
	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 5800);
	now_ms += 5799;
	progress_check(&progress);
	expect_logged_("");
	now_ms++;
	progress_check(&progress);
	expect_logged_("4 still waiting for data from y\n");

	now_ms += 1000;
	tell_meanwhile_(STREAMER_STREAM, "server x");
	expect_logged_("");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 1300;
	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), -1);
	now_ms += 2700;
	progress_check(&progress);
	expect_logged_("");
	tell_(STREAMER_STREAM, 0, "server x");
	expect_logged_("4 waited 13 seconds for data from y\n");
	ck_assert_int_eq(progress_timeout(&progress), 10000);

	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	expect_logged_("");
}
END_TEST

START_TEST(test_progress_meanwhile_late)
{
	tell_(STREAMER_STREAM, 0, "data from y");
	now_ms += 9000;
	tell_meanwhile_(STREAMER_STREAM, "server x");
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for server x\n");
	now_ms += 5000;
	tell_(STREAMER_STREAM, 0, "data from y");
	expect_logged_("4 waited 15 seconds for server x\n");
	ck_assert_int_eq(progress_timeout(&progress), 1000);
	now_ms += 2000;
	progress_check(&progress);
	expect_logged_("4 still waiting for data from y\n");

	tell_meanwhile_(STREAMER_STREAM, "server x");
	now_ms += 3000;
	tell_(STREAMER_STREAM, 0, "data from z");
	expect_logged_("4 waited 11 seconds for data from y\n");
	ck_assert_int_eq(progress_timeout(&progress), 10000);

	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for data from z\n");
	tell_meanwhile_(STREAMER_STREAM, "server x");
	now_ms += 1000;
	progress_note_end(&progress, STREAMER_STREAM);
	expect_logged_("4 waited 10 seconds for data from z\n");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
}
END_TEST

START_TEST(test_progress_meanwhile_incomplete)
{
	tell_(STREAMER_STREAM, 0, "data from y");
	now_ms += 3000;
	tell_meanwhile_(STREAMER_STREAM, "server x");
	now_ms += 1000;
	tell_meanwhile_(STREAMER_STREAM, "server x");
	now_ms += 1000;
	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 7000);

	tell_meanwhile_(STREAMER_STREAM, "server x");
	tell_(STREAMER_STREAM, 0, "");
	tell_meanwhile_(STREAMER_STREAM, "server x");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 1000;
	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	expect_logged_("");
}
END_TEST

START_TEST(test_progress_pause)
{
	now_ms = 900;
	tell_(STREAMER_STREAM, 12300, "the stream process");
	ck_assert_int_eq(progress_timeout(&progress), 22300);
	now_ms += 22299;
	progress_check(&progress);
	expect_logged_("");
	now_ms++;
	progress_check(&progress);
	expect_logged_("4 still waiting for the stream process\n");
	now_ms += 3000;
	tell_(STREAMER_STREAM, 0, "server x");
	expect_logged_("4 waited 13 seconds for the stream process\n");

	tell_(STREAMER_STREAM, -1, "a very long pause");
	ck_assert_int_eq(progress_timeout(&progress), INT_MAX);
}
END_TEST

START_TEST(test_progress_both)
{
	tell_(STREAMER_STREAM, 0, "");
	now_ms += 4000;
	tell_(STREAMER_INTAKE, 0, "playlist program p");
	now_ms += 3000;
	tell_(STREAMER_STREAM, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 7000);
	now_ms += 7000;
	ck_assert_int_eq(progress_timeout(&progress), 0);
	progress_check(&progress);
	expect_logged_("4 still waiting for playlist program p\n");
	ck_assert_int_eq(progress_timeout(&progress), 3000);
	now_ms += 3000;
	progress_check(&progress);
	expect_logged_("4 still waiting for data from y\n");
	ck_assert_int_eq(progress_timeout(&progress), -1);
	tell_(STREAMER_INTAKE, 0, "");
	expect_logged_("4 waited 13 seconds for playlist program p\n");
	ck_assert_int_eq(progress_timeout(&progress), -1);
	tell_(STREAMER_STREAM, 0, "server x");
	expect_logged_("4 waited 10 seconds for data from y\n");
	now_ms += 1000;
	tell_(STREAMER_INTAKE, 0, "file f");
	ck_assert_int_eq(progress_timeout(&progress), 9000);
}
END_TEST

/* Each of them says that it's the other one's turn. */
START_TEST(test_progress_nobody)
{
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	tell_(STREAMER_STREAM, 0, "server x");
	now_ms += 1000;
	tell_(STREAMER_INTAKE, 0, "file f");
	tell_(STREAMER_STREAM, 0, "");
	tell_(STREAMER_INTAKE, 0, "");
	tell_(STREAMER_STREAM, 0, "");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for the next track\n");
	now_ms += 1000;
	tell_(STREAMER_STREAM, 0, "data from y");
	expect_logged_("4 waited 11 seconds for the next track\n");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 9000;

	progress_note_end(&progress, STREAMER_STREAM);
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	expect_logged_("");
}
END_TEST

START_TEST(test_progress_nobody_but_the_intake)
{
	tell_(STREAMER_STREAM, 0, "");
	now_ms += 4200;
	tell_(STREAMER_INTAKE, 0, "program p");
	now_ms += 700;
	tell_(STREAMER_INTAKE, 0, "program q");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 600;
	tell_(STREAMER_INTAKE, 0, "");
	tell_(STREAMER_INTAKE, 0, "");
	ck_assert_int_eq(progress_timeout(&progress), 5800);
	now_ms += 5799;
	progress_check(&progress);
	expect_logged_("");
	now_ms++;
	progress_check(&progress);
	expect_logged_("4 still waiting for the next track\n");

	now_ms += 1000;
	tell_(STREAMER_INTAKE, 0, "program p");
	now_ms += 500;
	tell_(STREAMER_INTAKE, 0, "");
	ck_assert_int_eq(progress_timeout(&progress), -1);
	expect_logged_("");
	now_ms += 2000;
	tell_(STREAMER_INTAKE, 0, "program p");
	tell_(STREAMER_STREAM, 0, "data from y");
	expect_logged_("4 waited 13 seconds for the next track\n");

	tell_(STREAMER_STREAM, 0, "");
	tell_(STREAMER_INTAKE, 0, "");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 9000;
	tell_(STREAMER_STREAM, 0, "data from y");
	tell_(STREAMER_STREAM, 0, "");
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	expect_logged_("");

	now_ms += 4000;
	tell_(STREAMER_INTAKE, 0, "program p");
	progress_note_end(&progress, STREAMER_INTAKE);
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for the next track\n");
	tell_(STREAMER_INTAKE, 0, "program p");
	expect_logged_("");
	progress_note_end(&progress, STREAMER_INTAKE);
	expect_logged_("4 waited 10 seconds for the next track\n");
}
END_TEST

START_TEST(test_progress_several)
{
	progress_stop(&progress);
	progress_start(&progress, 3);
	ck_assert_int_eq(progress_timeout(&progress), 10000);
	tell_(2, 0, "server z");
	now_ms += 4000;
	tell_(1, 0, "server y");
	tell_(0, 0, "file f");
	ck_assert_int_eq(progress_timeout(&progress), 6000);
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for file f\n"
	    "4 still waiting for server y\n4 still waiting for server z\n");
	tell_(0, 0, "");
	tell_(1, 0, "");
	expect_logged_("4 waited 10 seconds for file f\n"
	    "4 waited 10 seconds for server y\n");
	ck_assert_int_eq(progress_timeout(&progress), -1);

	tell_(1, 0, "data from y");
	now_ms += 5000;
	tell_meanwhile_(1, "server y");
	tell_(2, 0, "data from y");
	expect_logged_("4 waited 19 seconds for server z\n");
	tell_(1, 0, "data from y");
	ck_assert_int_eq(progress_timeout(&progress), 5000);
	tell_(1, 0, "");
	progress_note_end(&progress, 2);
	expect_logged_("");
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for the next track\n");
}
END_TEST

START_TEST(test_progress_invalid)
{
	ck_assert_int_eq(imsg_compose(&ends[0], STREAMER_WAITS, 0, 0, -1,
	    NULL, 0), 1);
	ck_assert_int_eq(receive_(STREAMER_STREAM), -1);
	ck_assert_int_eq(imsg_compose(&ends[0], STREAMER_WAITS, 0, 0, -1,
	    "text", 4), 1);
	ck_assert_int_eq(receive_(STREAMER_STREAM), -1);
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for the next track\n");
	ck_assert_ptr_eq(progress_last_input(&progress, STREAMER_STREAM),
	    NULL);
}
END_TEST

static void
expect_last_input_(size_t who, const char *expected)
{
	char	*input = progress_last_input(&progress, who);

	if (NULL == expected)
		ck_assert_ptr_eq(input, NULL);
	else {
		ck_assert_ptr_ne(input, NULL);
		ck_assert_str_eq(input, expected);
	}
	xfree(input);
}

START_TEST(test_progress_last_input)
{
	char	names[200];

	expect_last_input_(STREAMER_STREAM, NULL);
	tell_(STREAMER_STREAM, 0, "");
	tell_(STREAMER_STREAM, 500, "the stream process");
	expect_last_input_(STREAMER_STREAM, NULL);

	tell_(STREAMER_STREAM, 0, "server x");
	expect_last_input_(STREAMER_STREAM, "server x");
	tell_(STREAMER_STREAM, 0, "server x");
	expect_last_input_(STREAMER_STREAM, "server x");
	tell_(STREAMER_STREAM, 0, "data from y");
	expect_last_input_(STREAMER_STREAM, "data from y, server x");
	tell_meanwhile_(STREAMER_STREAM, "server x");
	expect_last_input_(STREAMER_STREAM, "server x, data from y");
	tell_(STREAMER_STREAM, 500, "the stream process");
	tell_(STREAMER_STREAM, 0, "server x");
	tell_(STREAMER_STREAM, 0, "");
	expect_last_input_(STREAMER_STREAM, "server x, data from y");
	tell_(STREAMER_STREAM, 0, "data from z");
	expect_last_input_(STREAMER_STREAM, "data from z, server x");

	expect_last_input_(STREAMER_INTAKE, NULL);
	memset(names, 'n', sizeof(names));
	names[0] = 'm';
	names[99] = names[sizeof(names) - 1] = '\0';
	tell_(STREAMER_INTAKE, 0, &names[101]);
	tell_(STREAMER_INTAKE, 0, names);
	names[99] = ',';
	names[100] = ' ';
	expect_last_input_(STREAMER_INTAKE, names);

	tell_(STREAMER_INTAKE, 0, "file e");
	tell_(STREAMER_INTAKE, 0, "file f");
	progress_note_end(&progress, STREAMER_INTAKE);
	expect_last_input_(STREAMER_INTAKE, "file f, file e");
	expect_last_input_(STREAMER_STREAM, "data from z, server x");
	expect_logged_("");
}
END_TEST

/* The end of ezstream has its own messages. */
START_TEST(test_progress_stop)
{
	tell_(STREAMER_INTAKE, 0, "file f");
	now_ms += 10000;
	progress_check(&progress);
	expect_logged_("4 still waiting for file f\n");
	tell_meanwhile_(STREAMER_INTAKE, "server x");
	progress_stop(&progress);
	expect_logged_("");
	ck_assert_int_eq(progress_timeout(&progress), -1);
}
END_TEST

Suite *
progress_suite(void)
{
	Suite	*s;
	TCase	*tc_progress;

	s = suite_create("Progress");

	tc_progress = tcase_create("Progress");
	tcase_add_checked_fixture(tc_progress, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_progress, test_progress_report);
	tcase_add_test(tc_progress, test_progress_late);
	tcase_add_test(tc_progress, test_progress_meanwhile);
	tcase_add_test(tc_progress, test_progress_meanwhile_late);
	tcase_add_test(tc_progress, test_progress_meanwhile_incomplete);
	tcase_add_test(tc_progress, test_progress_pause);
	tcase_add_test(tc_progress, test_progress_both);
	tcase_add_test(tc_progress, test_progress_nobody);
	tcase_add_test(tc_progress, test_progress_nobody_but_the_intake);
	tcase_add_test(tc_progress, test_progress_several);
	tcase_add_test(tc_progress, test_progress_invalid);
	tcase_add_test(tc_progress, test_progress_last_input);
	tcase_add_test(tc_progress, test_progress_stop);
	suite_add_tcase(s, tc_progress);

	return (s);
}

void
setup_checked(void)
{
	int	pair[2], i;

	if (0 > log_init("check_progress"))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_libc.vsyslog = log_fake_;
	saved_libc = progress_libc;
	progress_libc.clock_gettime = clock_fake_;
	now_ms = 0;
	logged[0] = '\0';
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	for (i = 0; i < 2; i++)
		ck_assert_int_eq(imsgbuf_init(&ends[i], pair[i]), 0);
	memset(&progress, 0xff, sizeof(progress));
	progress_start(&progress, 2);
}

void
teardown_checked(void)
{
	int	i;

	progress_stop(&progress);
	for (i = 0; i < 2; i++) {
		(void)close(ends[i].fd);
		imsgbuf_clear(&ends[i]);
	}
	progress_libc = saved_libc;
	hooks_restore();
	log_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = progress_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
