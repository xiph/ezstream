#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "cfg.h"
#include "child.h"
#include "log.h"
#include "log_private.h"
#include "process.h"
#include "streamer.h"
#include "worker.h"
#include "xalloc.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define STREAM_LIMIT_S	50
#define NUM_FDS 	64
#define LOG		BUILDDIR "/check_streamer-messages"
#define ROLE_ENV	"CHECK_STREAMER_ROLE"
#define READY_ENV	"CHECK_STREAMER_READY"

Suite * streamer_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	noop_(int);
static int	relayed_(void);
static void	report_settings_(void);
static int	stand_in_(int, char *[]);
static int	open_fds_(void);
static int	run_(const char *);
static void	expect_logged_(const char *);
static void	expect_end_(const char *, int, const char *);
static void	start_alone_(struct child *, const char *, const char *);

static const int	signals[] = { SIGHUP, SIGUSR1, SIGUSR2 };
static struct sigaction	saved_actions[3], saved_sigpipe;
static const char	*role = "worker";
static char		*self;
static char		**worker_args;
static int		control[2];

static void
report_log_(int priority, const char *fmt, va_list ap)
{
	FILE	*file = fopen(LOG, "a");

	if (NULL == file)
		abort();
	(void)fprintf(file, "%s: %d: ", role, priority);
	(void)vfprintf(file, fmt, ap);
	(void)fprintf(file, "\n");
	(void)fclose(file);
}

static void
noop_(int sig)
{
	(void)sig;
}

/* The test has queued the signals; each only counts once it wakes us. */
static int
relayed_(void)
{
	struct sigaction	act;
	sigset_t		set, previous;
	size_t			i;

	memset(&act, 0, sizeof(act));
	act.sa_handler = noop_;
	for (i = 0; i < 3; i++) {
		(void)sigemptyset(&set);
		(void)sigaddset(&set, signals[i]);
		(void)sigprocmask(SIG_BLOCK, &set, &previous);
		(void)sigaction(signals[i], &act, NULL);
		(void)kill(getppid(), signals[i]);
		(void)sigsuspend(&previous);
		(void)sigprocmask(SIG_SETMASK, &previous, NULL);
		if (signals[i] != worker_next_signal())
			return (1);
	}

	return (0 == worker_next_signal() ? 0 : 2);
}

static void
report_settings_(void)
{
	cfg_server_t	s = cfg_server_list_find(cfg_get_servers(), "s");
	char		input[16];
	ssize_t 	n;

	n = read(STDIN_FILENO, input, sizeof(input) - 1);
	input[0 < n ? n : 0] = '\0';
	log_error("%s, %u, %s, %s", NULL != s ? cfg_server_get_hostname(s) :
	    "", cfg_get_program_verbosity(), input,
	    FD_CLOEXEC == fcntl(worker_signals_fd(), F_GETFD) ? "closed" :
	    "open");
}

/* The suite's own program is the process that streams. */
static int
stand_in_(int argc, char *argv[])
{
	const char	*what = getenv(ROLE_ENV);
	char		 noise[64], old[] = "0.0";
	ssize_t 	 n;
	int		 ret;

	role = "stream";
	log_libc.vsyslog = report_log_;
	(void)alarm(STREAM_LIMIT_S);
	if (!streamer_is_requested(argc, argv))
		return (100);

	if (0 == strcmp(what, "raise early"))
		(void)raise(SIGKILL);
	if (0 == strcmp(what, "old"))
		argv[2] = old;
	ret = streamer_init(argv);
	if (0 != ret)
		return (-1 == ret ? 5 : 6);
	if (0 == strcmp(what, "settings")) {
		report_settings_();
		return (3);
	}
	if (0 == strcmp(what, "relayed"))
		return (relayed_());
	if (0 == strncmp(what, "raise ", 6))
		(void)raise(atoi(&what[6]));
	if (0 == strcmp(what, "ready")) {
		n = write(atoi(getenv(READY_ENV)), "r", 1);
		(void)n;
	}
	if (0 == strcmp(what, "noise")) {
		memset(noise, 'x', sizeof(noise));
		n = write(PROCESS_PARENT_CHANNEL, noise, sizeof(noise));
		(void)n;
	}
	(void)signal(SIGTERM, SIG_IGN);
	for (;;)
		(void)pause();
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static int
run_(const char *what)
{
	struct sigaction	act;
	int			num_fds, ret;
	size_t			i;

	ck_assert_int_eq(setenv(ROLE_ENV, what, 1), 0);
	(void)unlink(LOG);
	num_fds = open_fds_();
	(void)fflush(NULL);
	ret = streamer_run(self);
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	ck_assert_int_eq(fcntl(worker_signals_fd(), F_GETFD), FD_CLOEXEC);
	for (i = 0; i < 3; i++) {
		ck_assert_int_eq(sigaction(signals[i], NULL, &act), 0);
		ck_assert(SIG_IGN == act.sa_handler);
	}

	return (ret);
}

static void
expect_logged_(const char *expected)
{
	char	 text[1024];
	size_t	 len = 0;
	FILE	*file = fopen(LOG, "r");

	if (NULL != file) {
		len = fread(text, 1, sizeof(text) - 1, file);
		(void)fclose(file);
	}
	text[len] = '\0';
	ck_assert_str_eq(text, expected);
}

static void
expect_end_(const char *what, int status, const char *logged)
{
	ck_assert_int_eq(run_(what), status);
	expect_logged_(logged);
}

START_TEST(test_streamer_is_requested)
{
	char	 name[] = "ezstream", option[] = "-S", other[] = "-c";
	char	 text[] = "text";
	char	*argv[6];

	argv[0] = name;
	argv[1] = option;
	argv[2] = argv[3] = argv[4] = text;
	argv[5] = NULL;
	ck_assert_int_eq(streamer_is_requested(4, argv), 1);
	ck_assert_int_eq(streamer_is_requested(3, argv), 0);
	ck_assert_int_eq(streamer_is_requested(5, argv), 0);
	argv[1] = other;
	ck_assert_int_eq(streamer_is_requested(4, argv), 0);
}
END_TEST

START_TEST(test_streamer_settings)
{
	cfg_server_t	s;
	int		in[2], saved;

	s = cfg_server_list_get(cfg_get_servers(), "s");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_int_eq(cfg_server_set_hostname(s, cfg_get_servers(), "host",
	    NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
	saved = dup(STDIN_FILENO);
	ck_assert_int_eq(pipe(in), 0);
	ck_assert_int_eq(write(in[1], "input", 5), 5);
	ck_assert_int_eq(dup2(in[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(in[1]), 0);

	expect_end_("settings", 3, "stream: 3: host, 2, input, closed\n");

	ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(close(in[0]), 0);
}
END_TEST

START_TEST(test_streamer_signals)
{
	size_t	i;

	for (i = 0; i < 3; i++)
		ck_assert_int_eq(worker_send_signal(control[1], signals[i]),
		    0);
	expect_end_("relayed", 0, "");
}
END_TEST

START_TEST(test_streamer_dies)
{
	const char	expected[] =
			    "worker: 3: stream process ended by signal 9\n";
	const size_t	len = 1000000;
	char		*format;

	expect_end_("raise 9", 1, expected);
	expect_end_("raise early", 1, expected);

	format = xmalloc(len + 1);
	memset(format, 'x', len);
	format[len] = '\0';
	ck_assert_int_eq(cfg_set_metadata_format_str(format, NULL), 0);
	xfree(format);
	expect_end_("raise early", 1, expected);
}
END_TEST

START_TEST(test_streamer_asked)
{
	pid_t	pid;
	int	status;

	(void)fflush(NULL);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		(void)signal(SIGTERM, SIG_DFL);
		(void)run_("raise 15");
		_exit(0);
	}
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert(WIFSIGNALED(status));
	ck_assert_int_eq(WTERMSIG(status), SIGTERM);
	expect_logged_("");
}
END_TEST

START_TEST(test_streamer_invalid)
{
	expect_end_("noise", 1,
	    "worker: 3: stream process sent an invalid message\n");
}
END_TEST

/* Nothing is left of the group once control's end of the pipe is closed. */
START_TEST(test_streamer_control_gone)
{
	char	c, fd[16];
	int	alive[2], status;
	pid_t	pid;

	ck_assert_int_eq(pipe(alive), 0);
	(void)snprintf(fd, sizeof(fd), "%d", alive[1]);
	ck_assert_int_eq(setenv(READY_ENV, fd, 1), 0);
	(void)fflush(NULL);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		(void)setpgid(0, 0);
		(void)close(control[1]);
		(void)close(alive[0]);
		(void)run_("ready");
		_exit(0);
	}
	ck_assert_int_eq(close(alive[1]), 0);
	ck_assert_int_eq(read(alive[0], &c, sizeof(c)), 1);
	ck_assert_int_eq(close(control[1]), 0);
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert(WIFSIGNALED(status));
	ck_assert_int_eq(WTERMSIG(status), SIGKILL);
	ck_assert_int_eq(read(alive[0], &c, sizeof(c)), 0);
	ck_assert_int_eq(close(alive[0]), 0);
}
END_TEST

START_TEST(test_streamer_start_fails)
{
	char	expected[256];

	(void)unlink(LOG);
	ck_assert_int_eq(streamer_run(BUILDDIR "/check_streamer-missing"), 1);
	ck_assert_int_eq(fcntl(worker_signals_fd(), F_GETFD), FD_CLOEXEC);
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the stream process: %s\n",
	    strerror(ENOENT));
	expect_logged_(expected);
}
END_TEST

static void
start_alone_(struct child *c, const char *option, const char *fd)
{
	ck_assert_int_eq(setenv(ROLE_ENV, "", 1), 0);
	(void)unlink(LOG);
	(void)fflush(NULL);
	ck_assert_int_eq(child_start(c, self, "stream", option, fd,
	    STDIN_FILENO), 0);
}

START_TEST(test_streamer_init_fails)
{
	struct child	c;

	expect_end_("old", 5, "stream: 3: this is ezstream " PACKAGE_VERSION
	    ", but ezstream 0.0 started it; start ezstream again\n");

	start_alone_(&c, "-S", "0");
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_("stream: 3: -S: only ezstream itself uses this"
	    " option\n");

	ck_assert_int_eq(fcntl(control[0], F_SETFD, 0), 0);
	start_alone_(&c, "-S", worker_args[5]);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_("stream: 3: cannot read the settings\n");

	start_alone_(&c, "-S", worker_args[5]);
	ck_assert_int_eq(imsg_compose(&c.channel, UINT16_MAX, 0, 0, -1, NULL,
	    0), 1);
	ck_assert_int_eq(imsgbuf_flush(&c.channel), 0);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_("stream: 3: cannot read the settings\n");
}
END_TEST

Suite *
streamer_suite(void)
{
	Suite	*s;
	TCase	*tc_streamer;

	s = suite_create("Streamer");

	tc_streamer = tcase_create("Streamer");
	tcase_add_checked_fixture(tc_streamer, setup_checked,
	    teardown_checked);
	tcase_set_timeout(tc_streamer, TEST_TIMEOUT_S);
	tcase_add_test(tc_streamer, test_streamer_is_requested);
	tcase_add_test(tc_streamer, test_streamer_settings);
	tcase_add_test(tc_streamer, test_streamer_signals);
	tcase_add_test(tc_streamer, test_streamer_dies);
	tcase_add_test(tc_streamer, test_streamer_asked);
	tcase_add_test(tc_streamer, test_streamer_invalid);
	tcase_add_test(tc_streamer, test_streamer_control_gone);
	tcase_add_test(tc_streamer, test_streamer_start_fails);
	tcase_add_test(tc_streamer, test_streamer_init_fails);
	suite_add_tcase(s, tc_streamer);

	return (s);
}

void
setup_checked(void)
{
	struct sigaction	  act;
	char			 *argv[2], **args;
	const char		 *path;
	size_t			  i;
	int			  argc = 6, cfg_fd;

	argv[0] = self;
	argv[1] = NULL;
	if (0 < log_init("check_streamer") || 0 > cfg_init() ||
	    0 > cfg_set_program_verbosity(0, NULL) ||
	    0 > worker_pipe(control))
		ck_abort_msg("setup_checked failed");
	worker_args = args = worker_argv_create(argv, self, control[0],
	    control[0]);
	if (1 != worker_init(&argc, &args, &path, &cfg_fd))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_libc.vsyslog = report_log_;
	for (i = 0; i < 3; i++)
		(void)sigaction(signals[i], NULL, &saved_actions[i]);
	/* As control does for all of ezstream's processes. */
	memset(&act, 0, sizeof(act));
	act.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &act, &saved_sigpipe);
}

void
teardown_checked(void)
{
	size_t	i;

	for (i = 0; i < 3; i++)
		(void)sigaction(signals[i], &saved_actions[i], NULL);
	(void)sigaction(SIGPIPE, &saved_sigpipe, NULL);
	worker_argv_destroy(worker_args);
	(void)close(control[0]);
	(void)close(control[1]);
	(void)unlink(LOG);
	hooks_restore();
	cfg_exit();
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
	s = streamer_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
