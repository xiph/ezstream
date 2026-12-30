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
#include <sys/stat.h>

#include <check.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "confine.h"
#include "landlock_private.h"
#include "seccomp_private.h"

#include "hooks.h"

#if defined(HAVE_LANDLOCK) && defined(SECCOMP_ARCH)
# define HAVE_BOTH	1
# include <linux/filter.h>
# include <sys/prctl.h>
# include <sys/syscall.h>
#endif

#define TRACK	BUILDDIR "/check_confine-track.ogg"

Suite * confine_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	watcher_(void);
static void	parser_(void);
static void	tags_(void);

static void	(*const processes[])(void) = { watcher_, parser_, tags_ };

static void
watcher_(void)
{
	confine_watcher();
}

static void
parser_(void)
{
	confine_parser();
}

static void
tags_(void)
{
	confine_tags(TRACK);
}

#ifdef HAVE_BOTH
# define MAX_RULES	8

static long	system_(long, ...);
static int	prctl_(int, ...);
static int	may_read_(const char *);

static struct {
	int		landlock, seccomp;	/* 0, or the error */
	int		num_rules, num_lists;
	uint64_t	scoped;
	ino_t		readable[MAX_RULES];
	unsigned short	len;
}	kernel;

static long
system_(long number, ...)
{
	struct __attribute__((packed)) {
		uint64_t	allowed;
		int32_t 	fd;
	}		 rule;
	uint64_t	 rights[3];
	const void	*data;
	struct stat	 st;
	va_list 	 ap;

	va_start(ap, number);
	if (SYS_landlock_create_ruleset == number) {
		data = va_arg(ap, const void *);
		if (NULL != data) {
			memcpy(rights, data, sizeof(rights));
			kernel.scoped = rights[2];
		}
	} else if (SYS_landlock_add_rule == number) {
		(void)va_arg(ap, int);
		(void)va_arg(ap, int);
		memcpy(&rule, va_arg(ap, const void *), sizeof(rule));
		ck_assert_int_lt(kernel.num_rules, MAX_RULES);
		ck_assert_int_eq(fstat(rule.fd, &st), 0);
		kernel.readable[kernel.num_rules++] = st.st_ino;
	}
	va_end(ap);
	if (0 != kernel.landlock) {
		errno = kernel.landlock;
		return (-1);
	}
	if (SYS_landlock_create_ruleset != number)
		return (0);

	return (NULL == data ? 7 : dup(STDERR_FILENO));
}

static int
prctl_(int option, ...)
{
	const struct sock_fprog *program = NULL;
	va_list 		 ap;

	va_start(ap, option);
	if (PR_SET_SECCOMP == option) {
		(void)va_arg(ap, unsigned long);
		program = va_arg(ap, const struct sock_fprog *);
	}
	va_end(ap);
	if (PR_SET_SECCOMP != option)
		return (0);
	if (NULL != program) {
		kernel.num_lists++;
		kernel.len = program->len;
		return (0);
	}
	errno = 0 != kernel.seccomp ? kernel.seccomp : EFAULT;

	return (-1);
}

static int
may_read_(const char *path)
{
	struct stat	st;
	int		i;

	ck_assert_int_eq(stat(path, &st), 0);
	for (i = 0; i < kernel.num_rules; i++)
		if (kernel.readable[i] == st.st_ino)
			return (1);

	return (0);
}

START_TEST(test_confine_watcher)
{
	unsigned short	len;

	confine_watcher();
	ck_assert_int_eq(kernel.num_rules, 0);
	ck_assert_uint_eq(kernel.scoped, 0x1);
	ck_assert_int_eq(kernel.num_lists, 1);
	len = kernel.len;

	/* The others' list has the signals, too. */
	confine_tags(TRACK);
	ck_assert_uint_lt(len, kernel.len);
}
END_TEST

START_TEST(test_confine_parser)
{
	static const char *const	libraries[] = {
		"/usr", "/lib", "/lib64"
	};
	int				i;

	confine_parser();
	for (i = 0; i < 3; i++)
		if (0 == access(libraries[i], F_OK))
			ck_assert_int_eq(may_read_(libraries[i]), 1);
	ck_assert_int_eq(may_read_("/"), 0);
	ck_assert_int_eq(may_read_("/etc"), 0);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
}
END_TEST

START_TEST(test_confine_tags)
{
	confine_tags(TRACK);
	ck_assert_int_eq(kernel.num_rules, 1);
	ck_assert_int_eq(may_read_(TRACK), 1);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
}
END_TEST

static const struct {
	int		 landlock, seccomp;
	const char	*result, *first;
	int		 first_error;
	const char	*second;
	int		 second_error;
}	failures[] = {
	{ EPERM, 0, "degraded", "Landlock: ", EPERM, "", 0 },
	{ 0, EPERM, "degraded", "seccomp: ", EPERM, "", 0 },
	{ EPERM, EACCES, "failed", "Landlock: ", EPERM, ", seccomp: ", EACCES },
	{ E2BIG, EINVAL, "failed", "Landlock: ", E2BIG, ", seccomp missing",
	    0 },
	{ ENOSYS, EPERM, "failed", "Landlock missing", 0, ", seccomp: ",
	    EPERM },
};
# define NUM_FAILURES	(int)(sizeof(failures) / sizeof(failures[0]))

START_TEST(test_confine_failed)
{
	const int	a = failures[_i].first_error;
	const int	b = failures[_i].second_error;
	char		text[512];

	kernel.landlock = failures[_i].landlock;
	kernel.seccomp = failures[_i].seccomp;
	(void)snprintf(text, sizeof(text), "confinement %s: %s%s",
	    failures[_i].result, failures[_i].first, a ? strerror(a) : "");
	(void)snprintf(text + strlen(text), sizeof(text) - strlen(text),
	    "%s%s", failures[_i].second, b ? strerror(b) : "");

	/* The others are started more than once, and fail the same way. */
	confine_watcher();
	confine_tags(TRACK);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	confine_parser();
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
}
END_TEST

START_TEST(test_confine_missing)
{
	static const struct {
		int	landlock, seccomp;
	}	missing[] = {
		{ ENOSYS, 0 }, { EOPNOTSUPP, 0 }, { 0, EINVAL },
		{ ENOSYS, EINVAL }
	};

	kernel.landlock = missing[_i].landlock;
	kernel.seccomp = missing[_i].seccomp;
	confine_parser();
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(kernel.num_lists, 0 == missing[_i].seccomp);
}
END_TEST
#endif /* HAVE_BOTH */

START_TEST(test_confine_works)
{
	processes[_i]();
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

/* The log reads the time zone, which may be out of reach later. */
START_TEST(test_confine_time_zone)
{
	ck_assert_int_eq(setenv("TZ", "ABC-1", 1), 0);
	tzset();
	ck_assert_int_eq(setenv("TZ", "XYZ-2", 1), 0);
	processes[_i]();
	ck_assert_str_eq(tzname[0], "XYZ");
}
END_TEST

Suite *
confine_suite(void)
{
	Suite	*s;
	TCase	*tc_confine;

	s = suite_create("Confine");

	tc_confine = tcase_create("Confine");
	tcase_add_checked_fixture(tc_confine, setup_checked, teardown_checked);
	tcase_add_loop_test(tc_confine, test_confine_works, 0, 3);
	tcase_add_loop_test(tc_confine, test_confine_time_zone, 0, 3);
#ifdef HAVE_BOTH
	tcase_add_test(tc_confine, test_confine_watcher);
	tcase_add_test(tc_confine, test_confine_parser);
	tcase_add_test(tc_confine, test_confine_tags);
	tcase_add_loop_test(tc_confine, test_confine_failed, 0, NUM_FAILURES);
	tcase_add_loop_test(tc_confine, test_confine_missing, 0, 4);
#endif
	suite_add_tcase(s, tc_confine);

	return (s);
}

void
setup_checked(void)
{
	FILE	*file = fopen(TRACK, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_eq(fclose(file), 0);
	hooks_capture_log();
#ifdef HAVE_BOTH
	memset(&kernel, 0, sizeof(kernel));
	landlock_libc.syscall = system_;
	landlock_libc.prctl = prctl_;
	seccomp_libc.prctl = prctl_;
#endif
}

void
teardown_checked(void)
{
	hooks_restore();
	(void)unsetenv("TZ");
	(void)unlink(TRACK);
}

int
main(void)
{
	int	 num_failed;
	SRunner	*sr;

	sr = srunner_create(confine_suite());

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
