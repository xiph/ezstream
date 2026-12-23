#include <sys/types.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "control.h"
#include "log.h"
#include "log_private.h"
#include "util.h"
#include "worker.h"

#include "hooks.h"

#define WORKER_TIMEOUT_S	10
#define CONTROL_TIMEOUT_MS	3000
#define CLEANUP_MS		100
#define NOTHING_TO_RUN		BUILDDIR "/check_control-empty"
#define PIDFILE			BUILDDIR "/check_control.pid"
#define REPORT_ENV		"CHECK_CONTROL_REPORT"
#define NOTICE			"notice: INT or TERM signal received\n"
#define LEFT_SOMETHING		99

Suite * control_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	sleep_ms_(long);
static void	report_(const char *);
static void	noop_(int);
static void	catch_(int);
static int	wait_signal_(int);
static int	stand_in_config_(int);
static int	stand_in_relayed_(void);
static int	stand_in_storm_(int);
static void	stand_in_program_(int);
static void	stand_in_uncollected_(int);
static void	stand_in_ask_(int);
static int	stand_in_(int, char *[]);
static int	control_(char *, const char *, const char *);
static int	run_(char *, const char *, const char *);
static int	open_fds_(void);
static int	left_nothing_(int);
static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	block_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	wait_exit_(pid_t);
static long	expect_ended_(const char *, int, const char *);
static void	expect_logged_(const char *, int);

static const int	signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGCHLD, SIGPIPE, SIGALRM
};
static struct sigaction	saved_actions[8];
static char		*self;
static int		 blocked_stdout = -1;

/*
 * The suite's own program stands in for the worker: control starts it again,
 * as ezstream does.  Its first argument says what it does.  What it starts
 * reports to the test through a pipe that all of them hold open.
 */
static void
sleep_ms_(long ms)
{
	struct timespec	ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	(void)nanosleep(&ts, NULL);
}

static void
report_(const char *text)
{
	ssize_t	written;

	written = write(atoi(getenv(REPORT_ENV)), text, strlen(text));
	(void)written;
}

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
stand_in_storm_(int num)
{
	while (0 < num--) {
		if (0 != wait_signal_(SIGUSR1) ||
		    SIGUSR1 != worker_next_signal())
			return (1);
	}

	return (0);
}

/* A program that ignores TERM, or cleans up when it gets it. */
static void
stand_in_program_(int stubborn)
{
	sigset_t	term, previous;

	(void)sigemptyset(&term);
	(void)sigaddset(&term, SIGTERM);
	(void)sigprocmask(SIG_BLOCK, &term, &previous);
	if (0 == fork()) {
		(void)alarm(WORKER_TIMEOUT_S);
		if (stubborn)
			(void)signal(SIGTERM, SIG_IGN);
		else
			catch_(SIGTERM);
		(void)sigsuspend(&previous);
		sleep_ms_(CLEANUP_MS);
		report_("program: cleaned up\n");
		_exit(0);
	}
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
}

/*
 * A process that nobody collects after it has ended, because its parent has
 * left the group.
 */
static void
stand_in_uncollected_(int cfg_fd)
{
	char	c;
	int	ready[2];
	ssize_t n;

	if (0 > pipe(ready))
		return;
	if (0 == fork()) {
		if (0 == fork()) {
			(void)close(ready[1]);
			(void)alarm(WORKER_TIMEOUT_S);
			for (;;)
				(void)pause();
		}
		(void)setsid();
		(void)close(atoi(getenv(REPORT_ENV)));
		(void)close(STDOUT_FILENO);
		(void)close(ready[0]);
		(void)close(ready[1]);
		while (0 < read(cfg_fd, &c, sizeof(c)))
			;
		_exit(0);
	}
	(void)close(ready[1]);
	n = read(ready[0], &c, sizeof(c));
	(void)n;
}

static void
stand_in_ask_(int sig)
{
	(void)kill(getppid(), sig);
	for (;;)
		(void)pause();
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
	if (0 == strcmp(argv[1], "storm"))
		return (stand_in_storm_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "raise"))
		(void)raise(atoi(argv[2]));
	if (0 == strcmp(argv[1], "raise with program")) {
		stand_in_program_(0);
		(void)raise(atoi(argv[2]));
	}
	if (0 == strcmp(argv[1], "ask"))
		stand_in_ask_(atoi(argv[2]));
	if (0 == strcmp(argv[1], "ask with program")) {
		stand_in_program_(0);
		stand_in_ask_(atoi(argv[2]));
	}
	if (0 == strcmp(argv[1], "ask and exit"))
		return (0 == wait_signal_(SIGTERM) ? atoi(argv[2]) : 101);
	if (0 == strcmp(argv[1], "ask and ignore")) {
		(void)signal(SIGTERM, SIG_IGN);
		stand_in_program_(1);
		stand_in_ask_(atoi(argv[2]));
	}
	if (0 == strcmp(argv[1], "ask uncollected")) {
		stand_in_uncollected_(cfg_fd);
		stand_in_ask_(atoi(argv[2]));
	}

	return (102);
}

static int
control_(char *program, const char *action, const char *parameter)
{
	char	 texts[2][32];
	char	*argv[4];
	int	 cfg[2], ret;

	(void)snprintf(texts[0], sizeof(texts[0]), "%s", action);
	(void)snprintf(texts[1], sizeof(texts[1]), "%s", parameter);
	argv[0] = program;
	argv[1] = texts[0];
	argv[2] = texts[1];
	argv[3] = NULL;
	if (0 > pipe(cfg) ||
	    0 > fcntl(cfg[1], F_SETFD, FD_CLOEXEC) ||
	    6 != write(cfg[1], "config", 6))
		return (-1);
	ret = control_run(argv, cfg[0]);
	(void)close(cfg[1]);

	return (ret);
}

static int
run_(char *program, const char *action, const char *parameter)
{
	int	num_fds, ret;

	num_fds = open_fds_();
	ret = control_(program, action, parameter);
	ck_assert(left_nothing_(num_fds));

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

static int
left_nothing_(int num_fds)
{
	struct itimerval	timer;

	return (num_fds == open_fds_() &&
	    -1 == waitpid(-1, NULL, WNOHANG) && ECHILD == errno &&
	    0 == getitimer(ITIMER_REAL, &timer) &&
	    0 == timer.it_value.tv_sec && 0 == timer.it_value.tv_usec);
}

static void
report_log_(int priority, const char *format, va_list ap)
{
	char	message[128], line[256];

	(void)vsnprintf(message, sizeof(message), format, ap);
	(void)snprintf(line, sizeof(line), "%s%s: %s\n",
	    0 == access(PIDFILE, F_OK) ? "pidfile still there, " : "",
	    LOG_NOTICE == priority ? "notice" :
	    LOG_INFO == priority ? "info" : "other",
	    message);
	report_(line);
}

static void
block_log_(int priority, const char *format, va_list ap)
{
	(void)priority;
	(void)format;
	(void)ap;
	for (;;)
		(void)pause();
}

static int
wait_exit_(pid_t pid)
{
	int	status, ms;

	for (ms = 0; ms < CONTROL_TIMEOUT_MS; ms += 10) {
		if (pid == waitpid(pid, &status, WNOHANG))
			return (WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		sleep_ms_(10);
	}
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, &status, 0);

	return (-2);
}

/*
 * Runs control in a process of its own, because it may end that process.
 * Without an expected report, only the way it ends counts.  Returns how many
 * milliseconds that took.
 */
static long
expect_ended_(const char *action, int number, const char *expected)
{
	char		parameter[16], text[256];
	int		fds[2], num_fds, ret;
	pid_t		pid;
	ssize_t 	n;
	struct timespec start, end;

	(void)snprintf(parameter, sizeof(parameter), "%d", number);
	ck_assert_int_eq(pipe(fds), 0);
	(void)snprintf(text, sizeof(text), "%d", fds[1]);
	ck_assert_int_eq(setenv(REPORT_ENV, text, 1), 0);
	(void)fflush(NULL);
	ck_assert_int_eq(clock_gettime(CLOCK_MONOTONIC, &start), 0);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		(void)close(fds[0]);
		(void)dup2(0 > blocked_stdout ? fds[1] : blocked_stdout,
		    STDOUT_FILENO);
		if (block_log_ != log_libc.vsyslog)
			log_libc.vsyslog = report_log_;
		control_init();
		num_fds = open_fds_();
		if (0 > util_write_pid_file(PIDFILE))
			exit(LEFT_SOMETHING);
		ret = control_(self, action, parameter);
		exit(left_nothing_(num_fds) ? ret : LEFT_SOMETHING);
	}
	ck_assert_int_eq(close(fds[1]), 0);
	ret = wait_exit_(pid);
	ck_assert_int_eq(clock_gettime(CLOCK_MONOTONIC, &end), 0);
	ck_assert_int_eq(fcntl(fds[0], F_SETFL, O_NONBLOCK), 0);
	n = read(fds[0], text, sizeof(text) - 1);
	ck_assert_int_ge(n, 0);
	text[n] = '\0';
	if (0 < n)
		ck_assert_int_eq(read(fds[0], parameter, 1), 0);
	ck_assert_int_eq(close(fds[0]), 0);

	ck_assert_int_eq(ret, 0);
	ck_assert_int_ne(access(PIDFILE, F_OK), 0);
	if (NULL != expected)
		ck_assert_str_eq(text, expected);

	return ((long)(end.tv_sec - start.tv_sec) * 1000 +
	    (end.tv_nsec - start.tv_nsec) / 1000000);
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

START_TEST(test_control_asked)
{
	log_set_verbosity(2);
	expect_ended_("ask with program", SIGTERM,
	    "program: cleaned up\n" NOTICE "info: exiting\n");
	expect_ended_("ask with program", SIGINT,
	    "program: cleaned up\n" NOTICE "info: exiting\n");
}
END_TEST

START_TEST(test_control_asked_at_once)
{
	log_set_verbosity(1);
	ck_assert_int_lt(expect_ended_("ask", SIGTERM, NOTICE), 500);
}
END_TEST

START_TEST(test_control_asked_worker_only)
{
	log_set_verbosity(1);
	expect_ended_("raise with program", SIGTERM,
	    "program: cleaned up\n" NOTICE);
	expect_ended_("raise with program", SIGINT,
	    "program: cleaned up\n" NOTICE);
}
END_TEST

START_TEST(test_control_asked_worker_answers)
{
	log_set_verbosity(1);
	expect_ended_("ask and exit", 7, NOTICE);
}
END_TEST

START_TEST(test_control_asked_and_ignored)
{
	log_set_verbosity(1);
	expect_ended_("ask and ignore", SIGTERM, NOTICE);
}
END_TEST

START_TEST(test_control_asked_uncollected)
{
	expect_ended_("ask uncollected", SIGTERM, NULL);
}
END_TEST

START_TEST(test_control_asked_log_blocked)
{
	log_set_verbosity(1);
	log_libc.vsyslog = block_log_;
	expect_ended_("ask", SIGTERM, "");
}
END_TEST

START_TEST(test_control_asked_stdout_blocked)
{
	int	fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(fcntl(fds[1], F_SETFL, O_NONBLOCK), 0);
	while (1 == write(fds[1], "x", 1))
		;
	ck_assert_int_eq(errno, EAGAIN);
	ck_assert_int_eq(fcntl(fds[1], F_SETFL, 0), 0);
	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(1, NULL), 0);
	log_set_verbosity(1);
	blocked_stdout = fds[1];
	expect_ended_("ask", SIGTERM, NOTICE);
	blocked_stdout = -1;
	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

START_TEST(test_control_asked_quiet_stderr)
{
	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(0, NULL), 0);
	expect_ended_("ask", SIGTERM, "");
	log_set_verbosity(1);
	ck_assert_int_eq(cfg_set_program_verbosity(1, NULL), 0);
	expect_ended_("ask", SIGTERM, NOTICE "\r");
	ck_assert_int_eq(cfg_set_program_quiet_stderr(0, NULL), 0);
	expect_ended_("ask", SIGTERM, NOTICE);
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
	tcase_add_test(tc_control, test_control_asked);
	tcase_add_test(tc_control, test_control_asked_at_once);
	tcase_add_test(tc_control, test_control_asked_worker_only);
	tcase_add_test(tc_control, test_control_asked_worker_answers);
	tcase_add_test(tc_control, test_control_asked_and_ignored);
	tcase_add_test(tc_control, test_control_asked_uncollected);
	tcase_add_test(tc_control, test_control_asked_log_blocked);
	tcase_add_test(tc_control, test_control_asked_stdout_blocked);
	tcase_add_test(tc_control, test_control_asked_quiet_stderr);
	tcase_add_test(tc_control, test_control_cannot_start);
	suite_add_tcase(s, tc_control);

	return (s);
}

void
setup_checked(void)
{
	size_t	i;

	if (0 < cfg_init() || 0 < log_init("check_control"))
		ck_abort_msg("setup_checked failed");
	log_set_verbosity(0);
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
	cfg_exit();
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
