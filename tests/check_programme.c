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

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <check.h>

#include "cfg.h"
#include "log.h"
#include "log_private.h"
#include "programme.h"
#include "xalloc.h"

#include "hooks.h"

#define OTHER_INTAKE(name, first)					\
	"4: stream: " name ": not started: stream " first		\
	" has another intake\n"
#define CANNOT_SHARE(name)						\
	"4: stream: " name ": not started: only streams that reencode "	\
	"the output of a decoder can share an intake\n"
#define TAKEN(name, mountpoint, by)					\
	"3: stream: " name ": mountpoint: " mountpoint " is already "	\
	"used by stream " by " on the same server\n"

Suite * programme_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	note_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	server_(const char *, const char *, const char *);
static cfg_stream_t
		stream_(const char *);
static cfg_stream_t
		stream_at_(const char *, const char *, const char *);
static void	set_intake_(cfg_stream_t, const char *);
static void	set_encoder_(cfg_stream_t, const char *);
static void	expect_(const char *, const char *);

static char	logged[1024];

static void
note_log_(int priority, const char *fmt, va_list ap)
{
	size_t	len = strlen(logged);

	len += (size_t)snprintf(&logged[len], sizeof(logged) - len, "%d: ",
	    priority);
	len += (size_t)vsnprintf(&logged[len], sizeof(logged) - len, fmt, ap);
	ck_assert_uint_lt(len + 1, sizeof(logged));
	logged[len] = '\n';
}

static void
server_(const char *name, const char *host, const char *port)
{
	cfg_server_list_t	servers = cfg_get_servers();
	cfg_server_t		s = cfg_server_list_get(servers, name);

	ck_assert_int_eq(cfg_server_set_hostname(s, servers, host, NULL), 0);
	ck_assert_int_eq(cfg_server_set_port(s, servers, port, NULL), 0);
}

static cfg_stream_t
stream_(const char *name)
{
	cfg_stream_t	s = cfg_stream_list_get(cfg_get_streams(), name);

	set_encoder_(s, "raw");

	return (s);
}

static cfg_stream_t
stream_at_(const char *name, const char *server, const char *mountpoint)
{
	cfg_stream_t	s = stream_(name);

	ck_assert_int_eq(cfg_stream_set_server(s, cfg_get_streams(), server,
	    NULL), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(s, cfg_get_streams(),
	    mountpoint, NULL), 0);

	return (s);
}

static void
set_intake_(cfg_stream_t s, const char *intake)
{
	ck_assert_int_eq(cfg_stream_set_intake(s, cfg_get_streams(), intake,
	    NULL), 0);
}

static void
set_encoder_(cfg_stream_t s, const char *encoder)
{
	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(),
	    encoder, NULL), 0);
}

static void
expect_(const char *expected, const char *messages)
{
	const char	**names;
	char		  found[128] = "";
	size_t		  i, num = 99;

	memset(logged, 0, sizeof(logged));
	names = programme_find_streams(&num);
	ck_assert_str_eq(logged, messages);
	if (NULL == expected) {
		ck_assert_ptr_eq(names, NULL);
		return;
	}
	ck_assert_ptr_ne(names, NULL);
	for (i = 0; i < num; i++) {
		(void)strlcat(found, names[i], sizeof(found));
		(void)strlcat(found, " ", sizeof(found));
	}
	ck_assert_str_eq(found, expected);
	xfree(names);
}

START_TEST(test_programme_no_stream)
{
	expect_("default ", "");
}
END_TEST

START_TEST(test_programme_default)
{
	(void)stream_("a");
	expect_("a ", "");
	(void)stream_("b");
	expect_("a b ", "");
	(void)stream_("Default");
	(void)stream_("c");
	expect_("Default a b c ", "");
}
END_TEST

START_TEST(test_programme_intakes)
{
	cfg_stream_t	a = stream_("a"), b = stream_("b");

	(void)stream_("c");

	set_intake_(b, "DEFAULT");
	expect_("a b c ", "");
	set_intake_(b, "I");
	expect_("a c ", OTHER_INTAKE("b", "a"));
	set_intake_(a, "i");
	expect_("a b ", OTHER_INTAKE("c", "a"));
}
END_TEST

START_TEST(test_programme_cannot_share)
{
	cfg_stream_t	a = stream_("a"), b = stream_("b");

	(void)stream_("c");

	set_encoder_(b, NULL);
	expect_("a c ", CANNOT_SHARE("b"));
	set_encoder_(b, "file");
	expect_("a c ", CANNOT_SHARE("b"));
	set_encoder_(b, "raw");
	set_encoder_(a, NULL);
	expect_("a ", CANNOT_SHARE("b") CANNOT_SHARE("c"));
	set_encoder_(a, "file");
	expect_("a ", CANNOT_SHARE("b") CANNOT_SHARE("c"));
}
END_TEST

START_TEST(test_programme_stdin)
{
	cfg_intake_list_t	intakes = cfg_get_intakes();
	cfg_intake_t		i = cfg_intake_list_get(intakes, CFG_DEFAULT);

	(void)stream_("a");
	(void)stream_("b");

	ck_assert_int_eq(cfg_intake_set_type(i, intakes, "playlist", NULL),
	    0);
	expect_("a b ", "");
	ck_assert_int_eq(cfg_intake_set_type(i, intakes, "stdin", NULL), 0);
	expect_("a ", CANNOT_SHARE("b"));
}
END_TEST

START_TEST(test_programme_mountpoints)
{
	server_("one", "localhost", "8000");
	server_("two", "localhost", "8001");
	server_("three", "example.org", "8000");
	server_("again", "LOCALHOST", "8000");
	(void)stream_at_("a", "one", "/a");
	(void)stream_at_("b", "one", "/b");
	(void)stream_at_("c", "two", "/b");
	(void)stream_at_("d", "three", "/b");
	expect_("a b c d ", "");

	(void)stream_at_("e", "again", "/a");
	expect_(NULL, TAKEN("e", "/a", "a"));
	(void)stream_at_("e", "again", "/b");
	expect_(NULL, TAKEN("e", "/b", "b"));

	set_intake_(stream_("e"), "I");
	expect_("a b c d ", OTHER_INTAKE("e", "a"));
}
END_TEST

/* The stream processes refuse these streams. */
START_TEST(test_programme_incomplete)
{
	(void)stream_("a");
	set_encoder_(stream_("b"), "unknown");
	expect_("a b ", "");

	server_(CFG_DEFAULT, "localhost", "8000");
	(void)stream_at_("b", CFG_DEFAULT, "/s");
	expect_("a b ", "");
	(void)stream_at_("a", "unknown", "/s");
	expect_("a b ", "");
	(void)stream_at_("a", CFG_DEFAULT, "/s");
	(void)stream_at_("b", "unknown", "/s");
	expect_("a b ", "");
}
END_TEST

Suite *
programme_suite(void)
{
	Suite	*s = suite_create("Programme");
	TCase	*tc_programme = tcase_create("Programme");

	tcase_add_checked_fixture(tc_programme, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_programme, test_programme_no_stream);
	tcase_add_test(tc_programme, test_programme_default);
	tcase_add_test(tc_programme, test_programme_intakes);
	tcase_add_test(tc_programme, test_programme_cannot_share);
	tcase_add_test(tc_programme, test_programme_stdin);
	tcase_add_test(tc_programme, test_programme_mountpoints);
	tcase_add_test(tc_programme, test_programme_incomplete);
	suite_add_tcase(s, tc_programme);

	return (s);
}

void
setup_checked(void)
{
	cfg_encoder_list_t	encoders;
	cfg_encoder_t		e;

	if (0 > cfg_init() ||
	    0 > cfg_set_program_name("check_programme", NULL) ||
	    0 > log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	hooks_capture_log();
	log_libc.vsyslog = note_log_;
	encoders = cfg_get_encoders();
	(void)cfg_encoder_list_get(encoders, "raw");
	e = cfg_encoder_list_get(encoders, "file");
	ck_assert_int_eq(cfg_encoder_add_match(e, encoders, ".mkv", NULL), 0);
}

void
teardown_checked(void)
{
	hooks_restore();
	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = programme_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
