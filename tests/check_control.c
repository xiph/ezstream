#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <sys/types.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <check.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "control.h"
#include "log.h"
#include "log_private.h"
#include "process.h"
#include "process_private.h"
#include "util.h"
#include "worker.h"
#include "worker_private.h"

#include "hooks.h"

#define TEST_TIMEOUT_S		60
#define WORKER_TIMEOUT_S	50
#define CONTROL_TIMEOUT_MS	3000
#define CLEANUP_MS		100
#define AT_ONCE_MS		800
#define BEFORE_KILL_MS		600
#define SLOW_LOG_MS		300
#define NOTHING_TO_RUN		BUILDDIR "/check_control-empty"
#define PIDFILE			BUILDDIR "/check_control.pid"
#define REPORT_ENV		"CHECK_CONTROL_REPORT"
#define WATCHER			BUILDDIR "/check_control-watcher"
#define NO_WATCHER		BUILDDIR "/check_control-no-watcher"
#define NOTICE			"notice: INT or TERM signal received\n"
#define KILLED			"warning: some processes did not end on" \
				    " SIGTERM and were killed\n"
#define LEFT			"error: some processes may still be" \
				    " running\n"
#define LEFT_SOMETHING		99

Suite * control_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	sleep_ms_(long);
static void	report_(const char *);
static void	noop_(int);
static void	catch_(int);
static int	wait_signal_(int);
static int	wait_relayed_(int);
static int	stand_in_config_(int);
static int	stand_in_relayed_(void);
static int	stand_in_storm_(int);
static void	stand_in_program_(int);
static void	stand_in_uncollected_(int);
static void	stand_in_ask_(int);
static int	stand_in_stop_(int);
static pid_t	read_watcher_(const char *);
static int	stand_in_end_watcher_(int);
static int	stand_in_watcher_(void);
static int	stand_in_(int, char *[]);
static int	control_(char *, const char *, const char *);
static int	run_(char *, const char *, const char *);
static int	open_fds_(void);
static int	left_nothing_(int);
static void	hide_pid_(char *);
static void	hide_numeric_arguments_(char *);
static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	ignore_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	block_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	continue_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	continue_block_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	slow_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	ask_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	ask_block_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	kill_not_permitted_(pid_t, int);
static ssize_t	write_full_(int, const void *, size_t);
static ssize_t	write_broken_(int, const void *, size_t);
static ssize_t	write_checked_(int, const void *, size_t);
static int	wait_exit_(pid_t);
static long	expect_ended_(const char *, int, int, const char *);
static void	expect_logged_(const char *, int);
static void	describe_start_(const char *);

static const int	signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGCHLD, SIGPIPE, SIGALRM
};
static struct sigaction	saved_actions[8];
static struct process_libc	saved_process;
static struct worker_libc	saved_worker;
static int		wait_for_end_ms;
static int		asks_with;
static void		(*logger)(int, const char *, va_list);
static char		watcher_start[PATH_MAX + 128];
static char		worker_start[2 * PATH_MAX + 256];
static char		*self;

/*
 * The suite's own program stands in for the worker: control starts it again,
 * as ezstream does. Its first argument says what it does. What it starts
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

/* HUP, USR1 and USR2 only travel through the pipe. */
static int
wait_relayed_(int sig)
{
	struct pollfd	fds;

	(void)kill(getppid(), sig);
	fds.fd = worker_signals_fd();
	fds.events = POLLIN;
	while (1 != poll(&fds, 1, -1))
		;

	return (sig == worker_next_signal() ? 0 : 1);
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
		if (0 != wait_relayed_(relayed[i]) ||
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
		if (0 != wait_relayed_(SIGUSR1))
			return (1);
	}

	return (0);
}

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

/* The parent of all has to continue it. */
static int
stand_in_stop_(int status)
{
	(void)kill(getpid(), SIGSTOP);

	return (status);
}

static pid_t
read_watcher_(const char *path)
{
	FILE	*file = fopen(path, "r");
	long	 pid = 0;

	if (NULL == file || 1 != fscanf(file, "%ld", &pid))
		exit(103);
	(void)fclose(file);

	return ((pid_t)pid);
}

static int
stand_in_end_watcher_(int sig)
{
	const pid_t	first = read_watcher_(WATCHER);

	(void)rename(WATCHER, WATCHER "-first");
	(void)kill(first, sig);
	while (0 != access(WATCHER, F_OK))
		sleep_ms_(1);

	return (wait_relayed_(SIGUSR1));
}

static int
stand_in_watcher_(void)
{
	FILE	*file;

	if (0 == access(NO_WATCHER, F_OK))
		return (1);
	if (NULL == (file = fopen(WATCHER "-new", "w")))
		return (1);
	(void)fprintf(file, "%ld\n", (long)getpid());
	(void)fclose(file);
	(void)rename(WATCHER "-new", WATCHER);
	log_libc.vsyslog = ignore_log_;

	return (process_watch());
}

static int
stand_in_(int argc, char *argv[])
{
	const char	*path;
	char		 input[16];
	int		 cfg_fd;

	(void)alarm(WORKER_TIMEOUT_S);
	if (1 != worker_init(&argc, &argv, &path, &cfg_fd) || 3 != argc)
		return (100);
	if (0 == strcmp(argv[1], "exit"))
		return (atoi(argv[2]));
	if (0 == strcmp(argv[1], "config"))
		return (stand_in_config_(cfg_fd));
	if (0 == strcmp(argv[1], "path"))
		return (0 == access(path, X_OK) ? 0 : 1);
	if (0 == strcmp(argv[1], "relayed"))
		return (stand_in_relayed_());
	if (0 == strcmp(argv[1], "storm"))
		return (stand_in_storm_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "exit with program")) {
		stand_in_program_(0);
		return (atoi(argv[2]));
	}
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
	if (0 == strcmp(argv[1], "stop"))
		return (stand_in_stop_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "stop with program")) {
		stand_in_program_(0);
		return (stand_in_stop_(atoi(argv[2])));
	}
	if (0 == strcmp(argv[1], "stop and signal")) {
		(void)stand_in_stop_(0);
		(void)wait_relayed_(SIGUSR1);
		return (atoi(argv[2]));
	}
	if (0 == strcmp(argv[1], "stop and raise"))
		(void)raise(stand_in_stop_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "signal and exit")) {
		(void)kill(getppid(), SIGUSR1);
		(void)wait_relayed_(SIGUSR2);
		return (atoi(argv[2]));
	}
	if (0 == strcmp(argv[1], "signal and wait")) {
		(void)kill(getppid(), SIGUSR1);
		for (;;)
			(void)pause();
	}
	if (0 == strcmp(argv[1], "input"))
		return (5 == read(STDIN_FILENO, input, sizeof(input)) &&
		    0 == memcmp(input, "input", 5) ? 0 : 104);
	if (0 == strcmp(argv[1], "end watcher"))
		return (stand_in_end_watcher_(atoi(argv[2])));
	if (0 == strcmp(argv[1], "end watcher and wait")) {
		(void)kill(read_watcher_(WATCHER), atoi(argv[2]));
		for (;;)
			(void)pause();
	}
	if (0 == strcmp(argv[1], "end last watcher")) {
		(void)close(open(NO_WATCHER, O_CREAT | O_WRONLY, 0600));
		stand_in_program_(0);
		(void)kill(read_watcher_(WATCHER), atoi(argv[2]));
		for (;;)
			(void)pause();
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

/* Reports what a message has left behind, before control passes a signal on. */
static ssize_t
write_checked_(int fd, const void *data, size_t len)
{
	struct itimerval	timer;
	struct sigaction	act;
	sigset_t		mask;

	(void)sigprocmask(SIG_SETMASK, NULL, &mask);
	if (1 != sigismember(&mask, SIGTERM) ||
	    1 != sigismember(&mask, SIGALRM))
		report_("signals not held\n");
	(void)getitimer(ITIMER_REAL, &timer);
	if (0 != timer.it_value.tv_sec || 0 != timer.it_value.tv_usec ||
	    0 != timer.it_interval.tv_usec)
		report_("timer still running\n");
	(void)sigaction(SIGALRM, NULL, &act);
	if (SIG_DFL != act.sa_handler)
		report_("handler still installed\n");

	return (write(fd, data, len));
}

static void
hide_pid_(char *message)
{
	char	*pid = strstr(message, "process "), *rest;

	if (NULL == pid || 0 == isdigit((unsigned char)pid[strlen("process ")]))
		return;
	if (0 == strncmp(message, "watcher", strlen("watcher")) &&
	    atol(pid + strlen("process ")) != read_watcher_(WATCHER "-first"))
		return;
	pid += strlen("process ");
	rest = pid + strspn(pid, "0123456789");
	*pid++ = 'N';
	memmove(pid, rest, strlen(rest) + 1);
}

static void
hide_numeric_arguments_(char *message)
{
	char	*number = message;
	size_t	 len;

	while (NULL != (number = strchr(number, '\''))) {
		len = strspn(++number, "0123456789");
		if (0 == len || '\'' != number[len])
			continue;
		*number++ = 'N';
		memmove(number, &number[len - 1], strlen(&number[len - 1]) + 1);
		number++;
	}
}

static void
report_log_(int priority, const char *format, va_list ap)
{
	char	message[2 * PATH_MAX], line[2 * PATH_MAX + 64];

	(void)vsnprintf(message, sizeof(message), format, ap);
	hide_pid_(message);
	hide_numeric_arguments_(message);
	(void)snprintf(line, sizeof(line), "%s%s: %s\n",
	    LOG_WARNING != priority && LOG_DEBUG != priority &&
	    0 == access(PIDFILE, F_OK) ? "pidfile still there, " : "",
	    LOG_DEBUG == priority ? "debug" :
	    LOG_NOTICE == priority ? "notice" :
	    LOG_INFO == priority ? "info" :
	    LOG_WARNING == priority ? "warning" :
	    LOG_ERR == priority ? "error" : "other",
	    message);
	report_(line);
}

static void
continue_log_(int priority, const char *format, va_list ap)
{
	va_list	ap2;
	char	message[128];
	long	pid;

	va_copy(ap2, ap);
	(void)vsnprintf(message, sizeof(message), format, ap2);
	va_end(ap2);
	report_log_(priority, format, ap);
	if (1 == sscanf(message, "worker process %ld stopped", &pid) &&
	    1 < pid)
		(void)kill((pid_t)pid, SIGCONT);
}

static void
continue_block_log_(int priority, const char *format, va_list ap)
{
	continue_log_(priority, format, ap);
	block_log_(priority, format, ap);
}

static void
slow_log_(int priority, const char *format, va_list ap)
{
	struct timespec	start, now;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	do {
		sleep_ms_(10);
		(void)clock_gettime(CLOCK_MONOTONIC, &now);
	} while (SLOW_LOG_MS > (now.tv_sec - start.tv_sec) * 1000 +
	    (now.tv_nsec - start.tv_nsec) / 1000000);
	continue_log_(priority, format, ap);
}

static void
ask_log_(int priority, const char *format, va_list ap)
{
	log_libc.vsyslog = report_log_;
	report_log_(priority, format, ap);
	(void)raise(SIGTERM);
}

static void
ask_block_log_(int priority, const char *format, va_list ap)
{
	(void)raise(asks_with);
	block_log_(priority, format, ap);
}

static int
kill_not_permitted_(pid_t pid, int sig)
{
	(void)pid;
	(void)sig;
	errno = EPERM;

	return (-1);
}

static ssize_t
write_full_(int fd, const void *data, size_t len)
{
	(void)fd;
	(void)data;
	(void)len;
	worker_libc.write = write_checked_;
	errno = EAGAIN;

	return (-1);
}

static ssize_t
write_broken_(int fd, const void *data, size_t len)
{
	(void)fd;
	(void)data;
	(void)len;
	worker_libc.write = write;
	errno = EPIPE;

	return (-1);
}

static void
ignore_log_(int priority, const char *format, va_list ap)
{
	(void)priority;
	(void)format;
	(void)ap;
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

/* In a process of its own, because control may end that process. */
static long
expect_ended_(const char *action, int number, int status,
    const char *expected)
{
	char		parameter[16], text[4 * PATH_MAX];
	int		fds[2], num_fds, ret;
	pid_t		pid;
	ssize_t 	n;
	size_t		len = 0;
	struct pollfd	pfd;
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
		log_libc.vsyslog = logger;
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
	pfd.fd = fds[0];
	pfd.events = POLLIN;
	do {
		ck_assert_int_eq(poll(&pfd, 1, wait_for_end_ms), 1);
		n = read(fds[0], text + len, sizeof(text) - len - 1);
		ck_assert_int_ge(n, 0);
		len += (size_t)n;
	} while (0 < n);
	text[len] = '\0';
	ck_assert_int_eq(close(fds[0]), 0);

	ck_assert_int_eq(ret, status);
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

static void
describe_start_(const char *action)
{
	char	*path = util_shellquote(self);

	(void)snprintf(watcher_start, sizeof(watcher_start),
	    "debug: started watcher process N: %s '-L'\n", path);
	(void)snprintf(worker_start, sizeof(worker_start),
	    "debug: started worker process N: %s '-W' '" PACKAGE_VERSION
	    "' %s 'N' 'N' '%s' 'N'\n", path, path, action);
	free(path);
}

START_TEST(test_control_status)
{
	ck_assert_int_eq(run_(self, "exit", "0"), 0);
	ck_assert_int_eq(run_(self, "exit", "3"), 3);
	ck_assert_int_eq(run_(self, "config", ""), 0);
	ck_assert_int_eq(run_(self, "path", ""), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_control_leaves_input)
{
	int	fds[2], saved, ret, is_null;

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(write(fds[1], "input", 5), 5);
	ck_assert_int_eq(close(fds[1]), 0);
	saved = dup(STDIN_FILENO);
	ck_assert_int_eq(dup2(fds[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(fds[0]), 0);
	ret = run_(self, "input", "");
	is_null = hooks_is_null(STDIN_FILENO);
	ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(ret, 0);
	ck_assert(is_null);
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

START_TEST(test_control_worker_ends)
{
	log_set_verbosity(2);
	expect_ended_("exit with program", 0, 0, "program: cleaned up\n");
	expect_ended_("exit with program", 3, 3, "program: cleaned up\n");
}
END_TEST

START_TEST(test_control_worker_dies)
{
	expect_ended_("raise with program", SIGKILL, 1,
	    "program: cleaned up\n"
	    "error: worker process ended by signal 9\n");
}
END_TEST

START_TEST(test_control_worker_dies_log_blocked)
{
	logger = block_log_;
	expect_ended_("raise", SIGKILL, 1, "");
}
END_TEST

START_TEST(test_control_asked)
{
	log_set_verbosity(2);
	expect_ended_("ask with program", SIGTERM, 0,
	    "program: cleaned up\n" NOTICE "info: exiting\n");
	expect_ended_("ask with program", SIGINT, 0,
	    "program: cleaned up\n" NOTICE "info: exiting\n");
}
END_TEST

START_TEST(test_control_asked_at_once)
{
	log_set_verbosity(1);
	ck_assert_int_lt(expect_ended_("ask", SIGTERM, 0, NOTICE), AT_ONCE_MS);
}
END_TEST

START_TEST(test_control_asked_worker_only)
{
	log_set_verbosity(1);
	expect_ended_("raise with program", SIGTERM, 0,
	    "program: cleaned up\n" NOTICE);
	expect_ended_("raise with program", SIGINT, 0,
	    "program: cleaned up\n" NOTICE);
}
END_TEST

START_TEST(test_control_asked_worker_answers)
{
	log_set_verbosity(1);
	expect_ended_("ask and exit", 7, 0, NOTICE);
}
END_TEST

START_TEST(test_control_asked_and_ignored)
{
	log_set_verbosity(1);
	expect_ended_("ask and ignore", SIGTERM, 0, NOTICE KILLED);
}
END_TEST

START_TEST(test_control_asked_uncollected)
{
	log_set_verbosity(1);
	expect_ended_("ask uncollected", SIGTERM, 1, NOTICE LEFT);
}
END_TEST

START_TEST(test_control_asked_not_permitted)
{
	log_set_verbosity(2);
	process_libc.kill = kill_not_permitted_;
	expect_ended_("ask", SIGTERM, 1, NOTICE LEFT "info: exiting\n");
	expect_ended_("exit", 0, 1, LEFT);
}
END_TEST

START_TEST(test_control_worker_stopped)
{
	char	expected[128];

	(void)snprintf(expected, sizeof(expected), "warning: worker process N"
	    " stopped by signal %d; new programs, HUP, USR1 and USR2 wait"
	    " until it continues\n", SIGSTOP);
	logger = continue_log_;
	expect_ended_("stop", 3, 3, expected);
	logger = slow_log_;
	expect_ended_("stop", 3, 3, expected);
	worker_libc.write = write_checked_;
	expect_ended_("stop and signal", 3, 3, expected);
}
END_TEST

START_TEST(test_control_worker_ends_while_log_blocks)
{
	logger = continue_block_log_;
	wait_for_end_ms = CONTROL_TIMEOUT_MS;
	ck_assert_int_lt(expect_ended_("stop with program", 3, 3, NULL),
	    AT_ONCE_MS);
	expect_ended_("stop and raise", SIGKILL, 1, NULL);
	expect_ended_("stop and raise", SIGTERM, 0, NULL);
}
END_TEST

START_TEST(test_control_asked_while_logging)
{
	char	expected[256];

	(void)snprintf(expected, sizeof(expected), "warning: worker process N"
	    " stopped by signal %d; new programs, HUP, USR1 and USR2 wait"
	    " until it continues\n" NOTICE KILLED, SIGSTOP);
	log_set_verbosity(1);
	logger = ask_log_;
	expect_ended_("stop", 3, 0, expected);
}
END_TEST

/* The watcher kills the worker, which is stopped, once control is gone. */
START_TEST(test_control_asked_while_log_blocks)
{
	long	ms;

	logger = ask_block_log_;
	wait_for_end_ms = CONTROL_TIMEOUT_MS;
	ms = expect_ended_("stop with program", 3, 0, "program: cleaned up\n");
	ck_assert_int_ge(ms, BEFORE_KILL_MS);

	asks_with = SIGINT;
	worker_libc.write = write_full_;
	ck_assert_int_lt(expect_ended_("signal and wait", 0, 0, ""),
	    BEFORE_KILL_MS);
}
END_TEST

START_TEST(test_control_logs_starts)
{
	char	expected[sizeof(worker_start) + 3 * sizeof(watcher_start)];

	log_set_verbosity(3);
	worker_libc.write = write_checked_;
	describe_start_("storm");
	(void)snprintf(expected, sizeof(expected), "%s%s", watcher_start,
	    worker_start);
	expect_ended_("storm", 1, 0, expected);

	describe_start_("end watcher");
	(void)snprintf(expected, sizeof(expected), "%s%swarning: watcher"
	    " process N ended or stopped; started a new one\n%s",
	    watcher_start, worker_start, watcher_start);
	expect_ended_("end watcher", SIGKILL, 0, expected);
}
END_TEST

START_TEST(test_control_watcher_replaced)
{
	static const char	expected[] = "warning: watcher process N ended"
				    " or stopped; started a new one\n";

	worker_libc.write = write_checked_;
	expect_ended_("end watcher", SIGKILL, 0, expected);
	expect_ended_("end watcher", SIGSTOP, 0, expected);

	logger = ask_block_log_;
	wait_for_end_ms = CONTROL_TIMEOUT_MS;
	ck_assert_int_lt(expect_ended_("end watcher and wait", SIGKILL, 0,
	    ""), BEFORE_KILL_MS);
}
END_TEST

START_TEST(test_control_watcher_not_replaced)
{
	char	expected[256];

	(void)unlink(NO_WATCHER);
	(void)snprintf(expected, sizeof(expected), "program: cleaned up\n"
	    "error: cannot start a new watcher process: %s\n",
	    strerror(ENOEXEC));
	expect_ended_("end last watcher", SIGKILL, 1, expected);
	ck_assert_int_eq(unlink(NO_WATCHER), 0);
}
END_TEST

START_TEST(test_control_signal_lost)
{
	char	expected[128];

	(void)snprintf(expected, sizeof(expected), "warning: signal %d lost:"
	    " the worker process does not respond\n", SIGUSR1);
	worker_libc.write = write_full_;
	expect_ended_("signal and exit", 3, 3, expected);
	worker_libc.write = write_broken_;
	expect_ended_("signal and exit", 3, 3, "");
}
END_TEST

START_TEST(test_control_asked_log_blocked)
{
	log_set_verbosity(1);
	logger = block_log_;
	expect_ended_("ask", SIGTERM, 0, "");
	log_set_verbosity(3);
	expect_ended_("ask", SIGTERM, 0, "");
}
END_TEST

START_TEST(test_control_cannot_start)
{
	char		program[] = NOTHING_TO_RUN;
	const char	*const scarce[] = { "/dev/null", "pipe", "pipe" };
	char		expected[128];
	struct rlimit	limit, full;
	int		fd, ret;
	size_t		i;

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
	for (i = 0; i < sizeof(scarce) / sizeof(scarce[0]); i++) {
		full.rlim_cur = (rlim_t)hooks_next_fd() + 2 + i;
		ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &full), 0);
		ret = run_(program, "exit", "0");
		ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &limit), 0);
		ck_assert_int_eq(ret, 1);
		(void)snprintf(expected, sizeof(expected), "%s: %s",
		    scarce[i], strerror(EMFILE));
		expect_logged_(expected, LOG_ERR);
	}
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
	tcase_set_timeout(tc_control, TEST_TIMEOUT_S);
	tcase_add_test(tc_control, test_control_status);
	tcase_add_test(tc_control, test_control_leaves_input);
	tcase_add_test(tc_control, test_control_signals);
	tcase_add_test(tc_control, test_control_signal_storm);
	tcase_add_test(tc_control, test_control_ignores_sigpipe);
	tcase_add_test(tc_control, test_control_worker_ends);
	tcase_add_test(tc_control, test_control_worker_dies);
	tcase_add_test(tc_control, test_control_worker_dies_log_blocked);
	tcase_add_test(tc_control, test_control_asked);
	tcase_add_test(tc_control, test_control_asked_at_once);
	tcase_add_test(tc_control, test_control_asked_worker_only);
	tcase_add_test(tc_control, test_control_asked_worker_answers);
	tcase_add_test(tc_control, test_control_asked_and_ignored);
	tcase_add_test(tc_control, test_control_asked_uncollected);
	tcase_add_test(tc_control, test_control_asked_log_blocked);
	tcase_add_test(tc_control, test_control_asked_not_permitted);
	tcase_add_test(tc_control, test_control_asked_while_logging);
	tcase_add_test(tc_control, test_control_asked_while_log_blocks);
	tcase_add_test(tc_control, test_control_worker_stopped);
	tcase_add_test(tc_control,
	    test_control_worker_ends_while_log_blocks);
	tcase_add_test(tc_control, test_control_logs_starts);
	tcase_add_test(tc_control, test_control_watcher_replaced);
	tcase_add_test(tc_control, test_control_watcher_not_replaced);
	tcase_add_test(tc_control, test_control_signal_lost);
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
	log_set_verbosity(0);
	hooks_capture_log();
	logger = report_log_;
	wait_for_end_ms = 0;
	asks_with = SIGTERM;
	saved_process = process_libc;
	saved_worker = worker_libc;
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
	(void)unlink(WATCHER);
	(void)unlink(WATCHER "-first");
	process_libc = saved_process;
	worker_libc = saved_worker;
	hooks_restore();
	log_exit();
}

int
main(int argc, char *argv[])
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	if (process_is_watcher(argc, argv))
		return (stand_in_watcher_());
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
