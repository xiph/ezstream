#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "log.h"
#include "worker.h"

#include "hooks.h"

Suite * worker_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	expect_refused_(const char *, const char *, const char *,
		    const char *);

static char		 name[] = "ezstream", option[] = "-c", file[] = "file";
static const char	*path;

START_TEST(test_worker_argv)
{
	char	 *argv[4], *copy[9], **created, **args = copy;
	int	  cfg[2], signals[2], argc, cfg_fd;

	argv[0] = name;
	argv[1] = option;
	argv[2] = file;
	argv[3] = NULL;
	ck_assert_int_eq(pipe(cfg), 0);
	ck_assert_int_eq(worker_pipe(signals), 0);
	ck_assert_int_eq(fcntl(signals[0], F_GETFD), 0);
	ck_assert_int_eq(fcntl(signals[1], F_GETFD), FD_CLOEXEC);

	created = worker_argv_create(argv, "/path/ezstream", cfg[0],
	    signals[0]);
	ck_assert_str_eq(created[0], "ezstream: worker");
	ck_assert_str_eq(created[1], "-W");
	ck_assert_str_eq(created[2], PACKAGE_VERSION);
	ck_assert_ptr_eq(created[6], option);
	ck_assert_ptr_eq(created[7], file);
	ck_assert_ptr_eq(created[8], NULL);

	memcpy(copy, created, sizeof(copy));
	argc = 8;
	ck_assert_int_eq(worker_init(&argc, &args, &path, &cfg_fd), 1);
	/* ps(1) may show the arguments as they are now. */
	ck_assert_int_eq(memcmp(copy, created, sizeof(copy)), 0);
	ck_assert_str_eq(path, "/path/ezstream");
	ck_assert_int_eq(cfg_fd, cfg[0]);
	ck_assert_int_eq(argc, 3);
	ck_assert_ptr_eq(args[0], created[0]);
	ck_assert_ptr_eq(args[1], option);
	ck_assert_ptr_eq(args[2], file);
	ck_assert_ptr_eq(args[3], NULL);
	ck_assert_int_eq(fcntl(signals[0], F_GETFD), FD_CLOEXEC);
	ck_assert_ptr_eq(hooks_logged(), NULL);

	ck_assert_int_eq(worker_next_signal(), 0);
	ck_assert_int_eq(worker_send_signal(signals[1], SIGUSR1), 0);
	ck_assert_int_eq(worker_send_signal(signals[1], SIGHUP), 0);
	ck_assert_int_eq(worker_next_signal(), SIGUSR1);
	ck_assert_int_eq(worker_next_signal(), SIGHUP);
	ck_assert_int_eq(worker_next_signal(), 0);
	ck_assert_int_eq(close(signals[1]), 0);
	ck_assert_int_eq(worker_next_signal(), 0);

	worker_argv_destroy(created);
	ck_assert_int_eq(close(signals[0]), 0);
	ck_assert_int_eq(close(cfg[0]), 0);
	ck_assert_int_eq(close(cfg[1]), 0);
}
END_TEST

START_TEST(test_worker_signals_for_a_child)
{
	char	*argv[2], **created, **args, number[16];
	int	 signals[2], argc = 6, cfg_fd, other;

	argv[0] = name;
	argv[1] = NULL;
	ck_assert_int_eq(worker_pipe(signals), 0);
	created = args = worker_argv_create(argv, "/path/ezstream", signals[0],
	    signals[0]);
	ck_assert_int_eq(worker_init(&argc, &args, &path, &cfg_fd), 1);
	ck_assert_int_eq(worker_signals_fd(), signals[0]);

	other = dup(signals[0]);
	ck_assert_int_ge(other, 0);
	(void)snprintf(number, sizeof(number), "%d", other);
	ck_assert_int_eq(worker_take_signals(number), 0);
	ck_assert_int_eq(worker_signals_fd(), other);
	ck_assert_int_eq(fcntl(other, F_GETFD), FD_CLOEXEC);
	ck_assert_int_eq(close(signals[0]), 0);
	ck_assert_int_eq(worker_send_signal(signals[1], SIGUSR2), 0);
	ck_assert_int_eq(worker_next_signal(), SIGUSR2);
	ck_assert_int_eq(close(other), 0);

	ck_assert_int_eq(worker_take_signals(number), -1);
	ck_assert_int_eq(worker_take_signals("x"), -1);

	worker_argv_destroy(created);
	ck_assert_int_eq(close(signals[1]), 0);
}
END_TEST

START_TEST(test_worker_not_requested)
{
	char	 worker[] = "-W", version[] = PACKAGE_VERSION, fd[] = "0";
	char	*argv[7], **args = argv;
	int	 argc, cfg_fd;

	argv[0] = name;
	argv[1] = option;
	argv[2] = file;
	argv[3] = option;
	argv[4] = file;
	argv[5] = file;
	argv[6] = NULL;
	argc = 6;
	ck_assert_int_eq(worker_init(&argc, &args, &path, &cfg_fd), 0);
	ck_assert_int_eq(argc, 6);
	ck_assert_ptr_eq(args, argv);

	argv[1] = worker;
	argv[2] = version;
	argv[3] = file;
	argv[4] = fd;
	argv[5] = NULL;
	argc = 5;
	ck_assert_int_eq(worker_init(&argc, &args, &path, &cfg_fd), 0);
	ck_assert_int_eq(argc, 5);
	ck_assert_ptr_eq(args, argv);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

static void
expect_refused_(const char *version, const char *cfg, const char *signals,
    const char *expected)
{
	char	 texts[4][64];
	char	*argv[7], **args = argv;
	int	 argc = 6, cfg_fd;

	(void)snprintf(texts[0], sizeof(texts[0]), "-W");
	(void)snprintf(texts[1], sizeof(texts[1]), "%s", version);
	(void)snprintf(texts[2], sizeof(texts[2]), "%s", cfg);
	(void)snprintf(texts[3], sizeof(texts[3]), "%s", signals);
	argv[0] = name;
	argv[1] = texts[0];
	argv[2] = texts[1];
	argv[3] = file;
	argv[4] = texts[2];
	argv[5] = texts[3];
	argv[6] = NULL;
	ck_assert_int_eq(worker_init(&argc, &args, &path, &cfg_fd), -1);
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}

START_TEST(test_worker_refused)
{
	const char	*internal =
			    "-W: only ezstream itself uses this option";
	char		 open_fd[16], closed_fd[16];
	int		 fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	(void)snprintf(open_fd, sizeof(open_fd), "%d", fds[0]);
	(void)snprintf(closed_fd, sizeof(closed_fd), "%d",
	    hooks_next_fd());

	expect_refused_("0.0", open_fd, open_fd, "this is ezstream "
	    PACKAGE_VERSION ", but ezstream 0.0 started it; use the full path"
	    " to start ezstream");
	expect_refused_(PACKAGE_VERSION, closed_fd, open_fd, internal);
	expect_refused_(PACKAGE_VERSION, open_fd, closed_fd, internal);
	expect_refused_(PACKAGE_VERSION, "0", open_fd, internal);
	expect_refused_(PACKAGE_VERSION, open_fd, "2", internal);
	expect_refused_(PACKAGE_VERSION, "x", open_fd, internal);
	expect_refused_(PACKAGE_VERSION, open_fd, "", internal);

	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

START_TEST(test_worker_send_signal_full)
{
	int	fds[2], num;
	char	c;

	ck_assert_int_eq(worker_pipe(fds), 0);
	for (num = 0; 1 == write(fds[1], "x", 1); num++)
		;
	ck_assert_int_gt(num, 0);
	ck_assert_int_eq(worker_send_signal(fds[1], SIGHUP), -1);
	ck_assert_int_eq(errno, EAGAIN);
	while (0 < num--) {
		ck_assert_int_eq(read(fds[0], &c, 1), 1);
		ck_assert_int_eq(c, 'x');
	}
	ck_assert_int_eq(worker_send_signal(fds[1], SIGHUP), 0);
	ck_assert_int_eq(read(fds[0], &c, 1), 1);
	ck_assert_int_eq(c, SIGHUP);
	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

Suite *
worker_suite(void)
{
	Suite	*s;
	TCase	*tc_worker;

	s = suite_create("Worker");

	tc_worker = tcase_create("Worker");
	tcase_add_checked_fixture(tc_worker, setup_checked, teardown_checked);
	tcase_add_test(tc_worker, test_worker_argv);
	tcase_add_test(tc_worker, test_worker_signals_for_a_child);
	tcase_add_test(tc_worker, test_worker_not_requested);
	tcase_add_test(tc_worker, test_worker_refused);
	tcase_add_test(tc_worker, test_worker_send_signal_full);
	suite_add_tcase(s, tc_worker);

	return (s);
}

void
setup_checked(void)
{
	if (0 < log_init("check_worker"))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
}

void
teardown_checked(void)
{
	hooks_restore();
	log_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = worker_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
