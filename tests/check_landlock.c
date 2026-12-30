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

#include <sys/stat.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "landlock.h"
#include "landlock_private.h"

#include "hooks.h"

#ifdef HAVE_LANDLOCK
# include <sys/prctl.h>
# include <sys/syscall.h>
#endif

#define FILE_ONE	BUILDDIR "/check_landlock-one"
#define DIRECTORY	BUILDDIR "/check_landlock-dir"
#define NOWHERE 	BUILDDIR "/check_landlock-nowhere"

Suite * landlock_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

#ifdef HAVE_LANDLOCK
# define MAX_RULES	8

struct rule {
	uint64_t	allowed;
	dev_t		dev;
	ino_t		ino;
};

static long	system_(long, ...);
static int	prctl_(int, ...);
static char *	log_link_(const char *, char *);
static char *	no_link_(const char *, char *);
static void	expect_rule_(int, const char *, uint64_t);

static struct {
	long		abi, failing;
	int		error, set, no_new_privs, is_restricted, num_rules;
	uint64_t	fs, net, scoped;
	struct rule	rules[MAX_RULES];
}	kernel;

/* A kernel with the ABI that the test wants, which records what it is told. */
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
	size_t		 size;
	long		 ret = 0;

	va_start(ap, number);
	if (SYS_landlock_create_ruleset == number) {
		data = va_arg(ap, const void *);
		size = va_arg(ap, size_t);
		if (NULL == data) {
			ck_assert_uint_eq(size, 0);
			ck_assert_uint_eq(va_arg(ap, unsigned int), 1);
			va_end(ap);
			if (0 > kernel.abi)
				errno = kernel.error;
			return (kernel.abi);
		}
		ck_assert_uint_eq(size, sizeof(rights));
		ck_assert_uint_eq(va_arg(ap, unsigned int), 0);
		memcpy(rights, data, sizeof(rights));
		kernel.fs = rights[0];
		kernel.net = rights[1];
		kernel.scoped = rights[2];
		if (number != kernel.failing)
			ret = kernel.set = open("/dev/null", O_RDONLY);
	} else if (SYS_landlock_add_rule == number) {
		ck_assert_int_eq(va_arg(ap, int), kernel.set);
		ck_assert_int_eq(va_arg(ap, int), 1);
		memcpy(&rule, va_arg(ap, const void *), sizeof(rule));
		ck_assert_uint_eq(va_arg(ap, unsigned int), 0);
		ck_assert_int_eq(fcntl(rule.fd, F_GETFL) & O_PATH, O_PATH);
		ck_assert_int_eq(fstat(rule.fd, &st), 0);
		ck_assert_int_lt(kernel.num_rules, MAX_RULES);
		kernel.rules[kernel.num_rules].allowed = rule.allowed;
		kernel.rules[kernel.num_rules].dev = st.st_dev;
		kernel.rules[kernel.num_rules].ino = st.st_ino;
		kernel.num_rules++;
	} else {
		ck_assert_int_eq(number, SYS_landlock_restrict_self);
		ck_assert_int_eq(va_arg(ap, int), kernel.set);
		ck_assert_uint_eq(va_arg(ap, unsigned int), 0);
		ck_assert_int_eq(kernel.no_new_privs, 1);
		if (number != kernel.failing)
			kernel.is_restricted = 1;
	}
	va_end(ap);
	if (number == kernel.failing) {
		errno = kernel.error;
		return (-1);
	}

	return (ret);
}

static int
prctl_(int option, ...)
{
	va_list ap;
	int	i;

	ck_assert_int_eq(option, PR_SET_NO_NEW_PRIVS);
	va_start(ap, option);
	ck_assert_uint_eq(va_arg(ap, unsigned long), 1);
	for (i = 0; i < 3; i++)
		ck_assert_uint_eq(va_arg(ap, unsigned long), 0);
	va_end(ap);
	if (option == kernel.failing) {
		errno = kernel.error;
		return (-1);
	}
	kernel.no_new_privs = 1;

	return (0);
}

static char *
log_link_(const char *path, char *real)
{
	ck_assert_str_eq(path, "/dev/log");
	(void)snprintf(real, PATH_MAX, "%s/log", DIRECTORY);

	return (real);
}

static char *
no_link_(const char *path, char *real)
{
	(void)path;
	(void)real;
	errno = ENOENT;

	return (NULL);
}

static void
expect_rule_(int num, const char *path, uint64_t allowed)
{
	struct stat	st;

	ck_assert_int_lt(num, kernel.num_rules);
	ck_assert_int_eq(stat(path, &st), 0);
	ck_assert_uint_eq(kernel.rules[num].dev, st.st_dev);
	ck_assert_uint_eq(kernel.rules[num].ino, st.st_ino);
	ck_assert_uint_eq(kernel.rules[num].allowed, allowed);
}

/* What each ABI knows, by the kernel's documentation. */
static const struct {
	long		abi;
	uint64_t	fs, net, scoped;
}	abis[] = {
	{ 1, 0x1fff, 0, 0 },
	{ 2, 0x3fff, 0, 0 },
	{ 3, 0x7fff, 0, 0 },
	{ 4, 0x7fff, 0x3, 0 },
	{ 5, 0xffff, 0x3, 0 },
	{ 6, 0xffff, 0x3, 0x3 },
	{ 8, 0xffff, 0x3, 0x3 },
	{ 9, 0x1ffff, 0x3, 0x3 },
	{ 10, 0x1ffff, 0xf, 0x3 },
	{ 99, 0x1ffff, 0xf, 0x3 }
};
# define NUM_ABIS	(int)(sizeof(abis) / sizeof(abis[0]))

START_TEST(test_landlock_refuses_all_it_can)
{
	const char *const	none[] = { NULL };
	const int		fd = hooks_next_fd();

	kernel.abi = abis[_i].abi;
	ck_assert_int_eq(landlock_confine(none, 0), 1);
	ck_assert_uint_eq(kernel.fs, abis[_i].fs);
	ck_assert_uint_eq(kernel.net, abis[_i].net);
	ck_assert_uint_eq(kernel.scoped, abis[_i].scoped);
	ck_assert_int_eq(kernel.is_restricted, 1);
	ck_assert_int_eq(kernel.num_rules, 9 <= kernel.abi);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_landlock_signals)
{
	const char *const	none[] = { NULL };

	kernel.abi = abis[_i].abi;
	ck_assert_int_eq(landlock_confine(none, 1), 1);
	ck_assert_uint_eq(kernel.fs, abis[_i].fs);
	ck_assert_uint_eq(kernel.scoped, abis[_i].scoped & 0x1);
	ck_assert_int_eq(kernel.is_restricted, 1);
}
END_TEST

START_TEST(test_landlock_reads_all)
{
	kernel.abi = abis[_i].abi;
	ck_assert_int_eq(landlock_confine(NULL, 0), 1);
	ck_assert_uint_eq(kernel.fs, abis[_i].fs & ~(uint64_t)0xc);
	ck_assert_uint_eq(kernel.net, abis[_i].net);
	ck_assert_uint_eq(kernel.scoped, abis[_i].scoped);
	ck_assert_int_eq(kernel.is_restricted, 1);
	ck_assert_int_eq(kernel.num_rules, 9 <= kernel.abi);
}
END_TEST

START_TEST(test_landlock_readable)
{
	const char *const	readable[] = {
		FILE_ONE, NOWHERE, DIRECTORY, NULL
	};
	const int		fd = hooks_next_fd();

	ck_assert_int_eq(landlock_confine(readable, 0), 1);
	ck_assert_int_eq(kernel.num_rules, 2);
	expect_rule_(0, FILE_ONE, 0x4);
	expect_rule_(1, DIRECTORY, 0xc);
	ck_assert_int_eq(kernel.is_restricted, 1);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

/* A daemon that restarts makes a new socket in the same directory. */
START_TEST(test_landlock_log)
{
	const char *const	none[] = { NULL };

	kernel.abi = 9;
	ck_assert_int_eq(landlock_confine(none, 0), 1);
	ck_assert_int_eq(kernel.num_rules, 1);
	expect_rule_(0, DIRECTORY, 0x10000);
}
END_TEST

START_TEST(test_landlock_no_log)
{
	const char *const	none[] = { NULL };

	kernel.abi = 9;
	landlock_libc.realpath = no_link_;
	ck_assert_int_eq(landlock_confine(none, 0), 1);
	ck_assert_int_eq(kernel.num_rules, 1);
	expect_rule_(0, "/dev", 0x10000);
}
END_TEST

START_TEST(test_landlock_log_failed)
{
	const char *const	none[] = { NULL };

	kernel.abi = 9;
	kernel.failing = SYS_landlock_add_rule;
	kernel.error = ENOMEM;
	ck_assert_int_eq(landlock_confine(none, 0), -1);
	ck_assert_int_eq(errno, ENOMEM);
	ck_assert_int_eq(kernel.is_restricted, 0);
}
END_TEST

START_TEST(test_landlock_missing)
{
	static const int	errors[] = { ENOSYS, EOPNOTSUPP };
	const char *const	none[] = { NULL };

	kernel.abi = -1;
	kernel.error = errors[_i];
	ck_assert_int_eq(landlock_confine(none, 0), 0);
	ck_assert_int_eq(kernel.no_new_privs, 0);
	ck_assert_int_eq(kernel.is_restricted, 0);
}
END_TEST

START_TEST(test_landlock_failed)
{
	static const long	calls[] = {
		0, SYS_landlock_create_ruleset, SYS_landlock_add_rule,
		PR_SET_NO_NEW_PRIVS, SYS_landlock_restrict_self
	};
	const char *const	readable[] = { FILE_ONE, DIRECTORY, NULL };
	const int		fd = hooks_next_fd();

	kernel.failing = calls[_i];
	kernel.error = E2BIG;
	if (0 == calls[_i])
		kernel.abi = -1;
	errno = 0;
	ck_assert_int_eq(landlock_confine(readable, 0), -1);
	ck_assert_int_eq(errno, E2BIG);
	ck_assert_int_eq(kernel.is_restricted, 0);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST
#else
START_TEST(test_landlock_not_built)
{
	const char *const	none[] = { NULL };

	ck_assert_int_eq(landlock_confine(none, 0), 0);
}
END_TEST
#endif /* HAVE_LANDLOCK */

Suite *
landlock_suite(void)
{
	Suite	*s;
	TCase	*tc_landlock;

	s = suite_create("Landlock");

	tc_landlock = tcase_create("Landlock");
	tcase_add_checked_fixture(tc_landlock, setup_checked,
	    teardown_checked);
#ifdef HAVE_LANDLOCK
	tcase_add_loop_test(tc_landlock, test_landlock_refuses_all_it_can, 0,
	    NUM_ABIS);
	tcase_add_loop_test(tc_landlock, test_landlock_signals, 0, NUM_ABIS);
	tcase_add_loop_test(tc_landlock, test_landlock_reads_all, 0, NUM_ABIS);
	tcase_add_test(tc_landlock, test_landlock_readable);
	tcase_add_test(tc_landlock, test_landlock_log);
	tcase_add_test(tc_landlock, test_landlock_no_log);
	tcase_add_test(tc_landlock, test_landlock_log_failed);
	tcase_add_loop_test(tc_landlock, test_landlock_missing, 0, 2);
	tcase_add_loop_test(tc_landlock, test_landlock_failed, 0, 5);
#else
	tcase_add_test(tc_landlock, test_landlock_not_built);
#endif
	suite_add_tcase(s, tc_landlock);

	return (s);
}

void
setup_checked(void)
{
	FILE	*file = fopen(FILE_ONE, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert(0 == mkdir(DIRECTORY, 0700) || EEXIST == errno);
#ifdef HAVE_LANDLOCK
	memset(&kernel, 0, sizeof(kernel));
	kernel.abi = 7;
	kernel.failing = -1;
	landlock_libc.syscall = system_;
	landlock_libc.prctl = prctl_;
	landlock_libc.realpath = log_link_;
#endif
}

void
teardown_checked(void)
{
	(void)unlink(FILE_ONE);
	(void)rmdir(DIRECTORY);
}

int
main(void)
{
	int	 num_failed;
	SRunner	*sr;

	sr = srunner_create(landlock_suite());

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
