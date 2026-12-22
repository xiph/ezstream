#include <sys/types.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "control.h"
#include "log.h"
#include "worker.h"

#include "hooks.h"

#define WORKER_TIMEOUT_S	10
#define NOTHING_TO_RUN		BUILDDIR "/check_control-empty"

Suite * control_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	noop_(int);
static void	catch_(int);
static int	wait_signal_(int);
static int	stand_in_config_(int);
static int	stand_in_relayed_(void);
static int	stand_in_interrupted_(void);
static int	stand_in_storm_(int);
static int	stand_in_(int, char *[]);
static int	run_(char *, const char *, const char *);
static int	open_fds_(void);
static void	expect_logged_(const char *, int);

static const int	signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGCHLD, SIGPIPE
};
static struct sigaction	saved_actions[7];
static char		*self;

/*
 * The suite's own program stands in for the worker: control starts it again,
 * as ezstream does.  Its first argument says what it does.
 */
static void
noop_(int sig)
{
	(void)sig;
}

static void
catch_(int sig)
{
	struct sigaction	act;

	memset(&act, 0, sizeof(act));
	act.sa_handler = noop_;
	(void)sigaction(sig, &act, NULL);
}

static int
wait_signal_(int sig)
{
	sigset_t	set, previous;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, sig);
	(void)sigprocmask(SIG_BLOCK, &set, &previous);
	catch_(sig);
	(void)kill(getppid(), sig);
	(void)sigsuspend(&previous);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);

	return (EINTR == errno ? 0 : 1);
}

static int
stand_in_config_(int cfg_fd)
{
	char	text[16];
	ssize_t n = read(cfg_fd, text, sizeof(text));

	return (6 == n && 0 == memcmp(text, "config", 6) ? 0 : 1);
}

static int
stand_in_relayed_(void)
{
	static const int	relayed[] = { SIGHUP, SIGUSR1, SIGUSR2 };
	size_t			i;

	for (i = 0; i < sizeof(relayed) / sizeof(relayed[0]); i++) {
		if (0 != wait_signal_(relayed[i]) ||
		    relayed[i] != worker_next_signal() ||
		    0 != worker_next_signal())
			return (1);
		(void)raise(relayed[i]);
		if (0 != worker_next_signal())
			return (2);
	}

	return (0);
}

static int
stand_in_interrupted_(void)
{
	pid_t	program;
	int	status;

	program = fork();
	if (0 == program)
		for (;;)
			(void)pause();
	if (0 != wait_signal_(SIGINT) || 0 != worker_next_signal())
		return (1);
	if (program != waitpid(program, &status, 0) ||
	    !WIFSIGNALED(status) || SIGINT != WTERMSIG(status))
		return (2);

	return (0);
}

static int
stand_in_storm_(int num)
{
	while (0 < num--) {
		if (0 != wait_signal_(SIGUSR1) ||
		    SIGUSR1 != worker_next_signal())
			return (1);
	}

	return (0);
}

static int
stand_in_(int argc, char *argv[])
{
	int	cfg_fd;

	(void)alarm(WORKER_TIMEOUT_S);
	if (1 != worker_init(&argc, &argv, &cfg_fd) || 3 != argc)
		return (100);
	if (0 == strcmp(argv[1], "exit"))
		return (atoi(argv[2]));
	if (0 == strcmp(argv[1], "config"))
		return (stand_in_config_(cfg_fd));
	if (0 == strcmp(argv[1], "relayed"))
		return (stand_in_relayed_());
	if (0 == strcmp(argv[1], "interrupted"))
		return (stand_in_interrupted_());
	if (0 == strcmp(argv[1], "storm"))
		return (stand_in_storm_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "terminated"))
		return (0 == wait_signal_(SIGTERM) &&
		    0 == worker_next_signal() ? atoi(argv[2]) : 101);
	if (0 == strcmp(argv[1], "raise"))
		(void)raise(atoi(argv[2]));
	if (0 == strcmp(argv[1], "ask")) {
		(void)kill(getppid(), atoi(argv[2]));
		for (;;)
			(void)pause();
	}

	return (102);
}

static int
run_(char *program, const char *action, const char *parameter)
{
	char	 texts[2][32];
	char	*argv[4];
	int	 cfg[2], num_fds, ret;

	(void)snprintf(texts[0], sizeof(texts[0]), "%s", action);
	(void)snprintf(texts[1], sizeof(texts[1]), "%s", parameter);
	argv[0] = program;
	argv[1] = texts[0];
	argv[2] = texts[1];
	argv[3] = NULL;
	num_fds = open_fds_();
	ck_assert_int_eq(pipe(cfg), 0);
	ck_assert_int_eq(fcntl(cfg[1], F_SETFD, FD_CLOEXEC), 0);
	ck_assert_int_eq(write(cfg[1], "config", 6), 6);
	ret = control_run(argv, cfg[0]);
	ck_assert_int_eq(close(cfg[1]), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);

	return (ret);
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < 64; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static void
expect_logged_(const char *expected, int priority)
{
	ck_assert_ptr_ne(hooks_logged(), NULL);
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), priority);
}

START_TEST(test_control_status)
{
	ck_assert_int_eq(run_(self, "exit", "0"), 0);
	ck_assert_int_eq(run_(self, "exit", "3"), 3);
	ck_assert_int_eq(run_(self, "config", ""), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_control_signals)
{
	ck_assert_int_eq(run_(self, "relayed", ""), 0);
	ck_assert_int_eq(run_(self, "interrupted", ""), 0);
	ck_assert_int_eq(run_(self, "terminated", "7"), 7);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_control_signal_storm)
{
	ck_assert_int_eq(run_(self, "storm", "5000"), 0);
}
END_TEST

START_TEST(test_control_ignores_sigpipe)
{
	struct sigaction	act;

	ck_assert_int_eq(sigaction(SIGPIPE, NULL, &act), 0);
	ck_assert(SIG_IGN == act.sa_handler);
}
END_TEST

START_TEST(test_control_worker_dies)
{
	char	parameter[16], expected[64];

	(void)snprintf(parameter, sizeof(parameter), "%d", SIGKILL);
	(void)snprintf(expected, sizeof(expected),
	    "worker process ended by signal %d", SIGKILL);
	ck_assert_int_eq(run_(self, "raise", parameter), 1);
	expect_logged_(expected, LOG_ERR);
}
END_TEST

START_TEST(test_control_worker_dies_as_asked)
{
	static const int	asked[] = { SIGTERM, SIGINT };
	char			parameter[16];
	size_t			i;

	log_set_verbosity(1);
	for (i = 0; i < sizeof(asked) / sizeof(asked[0]); i++) {
		(void)snprintf(parameter, sizeof(parameter), "%d", asked[i]);
		hooks_capture_log();
		control_init();
		ck_assert_int_eq(run_(self, "ask", parameter), 0);
		expect_logged_("INT or TERM signal received", LOG_NOTICE);
	}
	log_set_verbosity(0);
}
END_TEST

START_TEST(test_control_cannot_start)
{
	char		program[] = NOTHING_TO_RUN;
	char		expected[128];
	struct rlimit	limit, full;
	int		fd, ret;

	(void)unlink(NOTHING_TO_RUN);
	ck_assert_int_eq(run_(program, "exit", "0"), 1);
	expect_logged_(NOTHING_TO_RUN ": program file not found; use the full"
	    " path to start ezstream", LOG_ERR);

	fd = open(NOTHING_TO_RUN, O_CREAT | O_WRONLY, 0700);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(run_(program, "exit", "0"), 1);
	(void)snprintf(expected, sizeof(expected), "%s: %s", NOTHING_TO_RUN,
	    strerror(ENOEXEC));
	expect_logged_(expected, LOG_ERR);

	ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &limit), 0);
	full = limit;
	full.rlim_cur = (rlim_t)hooks_next_fd() + 2;
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &full), 0);
	ret = run_(program, "exit", "0");
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &limit), 0);
	ck_assert_int_eq(ret, 1);
	(void)snprintf(expected, sizeof(expected), "pipe: %s",
	    strerror(EMFILE));
	expect_logged_(expected, LOG_ERR);
	ck_assert_int_eq(unlink(NOTHING_TO_RUN), 0);
}
END_TEST

Suite *
control_suite(void)
{
	Suite	*s;
	TCase	*tc_control;

	s = suite_create("Control");

	tc_control = tcase_create("Control");
	tcase_add_checked_fixture(tc_control, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_control, test_control_status);
	tcase_add_test(tc_control, test_control_signals);
	tcase_add_test(tc_control, test_control_signal_storm);
	tcase_add_test(tc_control, test_control_ignores_sigpipe);
	tcase_add_test(tc_control, test_control_worker_dies);
	tcase_add_test(tc_control, test_control_worker_dies_as_asked);
	tcase_add_test(tc_control, test_control_cannot_start);
	suite_add_tcase(s, tc_control);

	return (s);
}

void
setup_checked(void)
{
	size_t	i;

	if (0 < log_init("check_control"))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
		(void)sigaction(signals[i], NULL, &saved_actions[i]);
	control_init();
}

void
teardown_checked(void)
{
	size_t	i;

	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
		(void)sigaction(signals[i], &saved_actions[i], NULL);
	hooks_restore();
	log_exit();
}

int
main(int argc, char *argv[])
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	if (1 < argc)
		return (stand_in_(argc, argv));

	self = argv[0];
	s = control_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
