#include <sys/resource.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "log.h"
#include "log_private.h"
#include "process.h"
#include "process_private.h"
#include "util_private.h"
#include "xalloc.h"

#include "hooks.h"

#define DIR_A		BUILDDIR "/check_process-a"
#define DIR_B		BUILDDIR "/check_process-b"
#define LONG_NAME	"check_process-01234567890123456789012345678901"
#define NO_WATCHER	BUILDDIR "/check_process-no-watcher"
#define TIMEOUT_MS	5000
#define FIRST_FD	20
#define NUM_FDS 	64
#define TEST_TIMEOUT_S	30
#define STAND_IN_TIMEOUT_S	10

extern char	**environ;

Suite * process_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	create_file_(const char *, mode_t);
static void	expect_path_(const char *, const char *);
static int	open_fds_(void);
static int	has_own_session_(pid_t);
static int	start_(struct process *, const char *, int [2]);
static void	expect_output_(int, const char *);
static void	end_(struct process *);
static void	expect_killed_(struct process *);
static pid_t	start_control_(struct process *, int [2]);
static int	pipe_numbered_(int [2]);
static int	pipe_fail_(int [2]);
static int	open_fail_(const char *, int, ...);
static pid_t	fork_fail_(void);
static pid_t	fork_die_before_(void);
static pid_t	fork_die_after_(void);
static pid_t	fork_watcher_dies_(void);
static void	expect_failure_(const char *, const char *, int);
static void	create_no_watcher_(const char *);
static void	expect_watch_refused_(int);
static pid_t	start_member_(void);
static int	start_watch_(struct process *);
static int	kill_nobody_leaves_(pid_t, int);
static int	kill_not_permitted_(pid_t, int);
static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	ignore_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	block_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	expect_given_up_(int (*)(pid_t, int));
static void	expect_replaced_(int);
static void	interrupt_(int);
static int	start_child_(struct process_child *, const char *, int);
static int	socketpair_fail_(int, int, int, int [2]);
static int	socketpair_as_channel_(int, int, int, int [2]);
static int	pipe_swapped_(int [2]);
static int	start_with_free_channel_(struct process_child *, const char *,
		    const char *, int);
static void	expect_child_failure_(const char *, int);
static void	report_joined_(void);
static int	stand_in_(void);

static struct log_libc		saved_log;
static struct process_libc	saved_libc;
static char			*saved_path;
static char			*self;
static int			calls_left;
static int			next_fd;

static void
create_file_(const char *path, mode_t mode)
{
	int	fd;

	(void)unlink(path);
	fd = open(path, O_CREAT | O_WRONLY, 0600);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(chmod(path, mode), 0);
}

static void
expect_path_(const char *name, const char *expected)
{
	char	*path = process_path(name);

	if (NULL == expected) {
		ck_assert_ptr_eq(path, NULL);
		return;
	}
	ck_assert_str_eq(path, expected);
	xfree(path);
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

/* A system may refuse to answer for a process in another session. */
static int
has_own_session_(pid_t pid)
{
	pid_t	session = getsid(pid);

	return (pid == session || (-1 == session && EPERM == errno));
}

static int
start_(struct process *p, const char *script, int output[2])
{
	char	 sh[] = "sh", option[] = "-c";
	char	 name[] = "name", arg[] = "arg";
	char	*argv[6];
	int	 saved[2], fd, ret, error;

	argv[0] = sh;
	argv[1] = option;
	argv[2] = xstrdup(script);
	argv[3] = name;
	argv[4] = arg;
	argv[5] = NULL;
	ck_assert_int_eq(pipe(output), 0);
	ck_assert_int_eq(fcntl(output[0], F_SETFD, FD_CLOEXEC), 0);
	(void)fflush(NULL);
	for (fd = STDIN_FILENO; fd <= STDOUT_FILENO; fd++) {
		saved[fd] = fcntl(fd, F_DUPFD, 3);
		ck_assert_int_ge(saved[fd], 0);
		(void)fcntl(saved[fd], F_SETFD, FD_CLOEXEC);
	}
	for (fd = STDIN_FILENO; fd <= STDOUT_FILENO; fd++)
		(void)dup2(output[1], fd);
	(void)close(output[1]);

	ret = process_start(p, self, "/bin/sh", argv);
	error = errno;

	for (fd = STDIN_FILENO; fd <= STDOUT_FILENO; fd++) {
		(void)dup2(saved[fd], fd);
		(void)close(saved[fd]);
	}
	xfree(argv[2]);
	errno = error;

	return (ret);
}

static void
expect_output_(int fd, const char *expected)
{
	struct pollfd	pfd;
	char		output[BUFSIZ];
	size_t		len = 0;
	ssize_t 	n;

	pfd.fd = fd;
	pfd.events = POLLIN;
	do {
		ck_assert_int_eq(poll(&pfd, 1, TIMEOUT_MS), 1);
		n = read(fd, output + len, sizeof(output) - len - 1);
		ck_assert_int_ge(n, 0);
		len += (size_t)n;
	} while (0 < n);
	output[len] = '\0';
	ck_assert_str_eq(output, expected);
	ck_assert_int_eq(close(fd), 0);
}

static void
end_(struct process *p)
{
	process_unwatch(p);
	ck_assert_int_eq(kill(-p->pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(p->pid, NULL, 0), p->pid);
}

static void
expect_killed_(struct process *p)
{
	int	status;

	ck_assert_int_eq(waitpid(p->pid, &status, 0), p->pid);
	ck_assert(WIFSIGNALED(status));
	ck_assert_int_eq(WTERMSIG(status), SIGKILL);
	ck_assert_int_eq(waitpid(p->watcher, &status, 0), p->watcher);
	ck_assert_int_eq(status, 0);
}

START_TEST(test_process_path)
{
	(void)mkdir(DIR_A, 0700);
	(void)mkdir(DIR_B, 0700);
	(void)mkdir(DIR_A "/tool", 0700);
	create_file_(DIR_A "/plain", 0600);
	create_file_(DIR_B "/tool", 0700);
	create_file_(DIR_B "/plain", 0700);
	create_file_(DIR_B "/" LONG_NAME, 0700);
	create_file_(BUILDDIR "/check_process-here", 0700);

	ck_assert_int_eq(setenv("PATH", DIR_A ":" DIR_B, 1), 0);
	expect_path_(DIR_B "/tool", DIR_B "/tool");
	expect_path_("tool", DIR_B "/tool");
	expect_path_("plain", DIR_B "/plain");
	expect_path_(LONG_NAME, DIR_B "/" LONG_NAME);
	expect_path_("missing", NULL);
	expect_path_("check_process-here", NULL);
	expect_path_(DIR_A "/tool", NULL);
	expect_path_(DIR_A "/plain", NULL);
	expect_path_(DIR_A "/missing", NULL);
	expect_path_("", NULL);
	expect_path_(NULL, NULL);

	ck_assert_int_eq(setenv("PATH", DIR_B ":" DIR_A, 1), 0);
	expect_path_("tool", DIR_B "/tool");
	ck_assert_int_eq(setenv("PATH", DIR_A "::" DIR_B, 1), 0);
	expect_path_("check_process-here", "./check_process-here");
	ck_assert_int_eq(setenv("PATH", "", 1), 0);
	expect_path_("check_process-here", "./check_process-here");
	expect_path_("tool", NULL);
	ck_assert_int_eq(unsetenv("PATH"), 0);
	expect_path_("check_process-here", NULL);
	expect_path_(DIR_B "/tool", DIR_B "/tool");

	ck_assert_int_eq(unlink(BUILDDIR "/check_process-here"), 0);
	ck_assert_int_eq(unlink(DIR_B "/" LONG_NAME), 0);
	ck_assert_int_eq(unlink(DIR_B "/plain"), 0);
	ck_assert_int_eq(unlink(DIR_B "/tool"), 0);
	ck_assert_int_eq(unlink(DIR_A "/plain"), 0);
	ck_assert_int_eq(rmdir(DIR_A "/tool"), 0);
	ck_assert_int_eq(rmdir(DIR_B), 0);
	ck_assert_int_eq(rmdir(DIR_A), 0);
}
END_TEST

START_TEST(test_process_start)
{
	struct process	p;
	int		output[2], num_fds;

	num_fds = open_fds_();
	ck_assert_int_eq(setenv("CHECK_PROCESS", "environment", 1), 0);
	ck_assert_int_eq(start_(&p,
	    "echo $0 $1 $CHECK_PROCESS; exec sleep 60 <&- >&-", output),
	    0);
	expect_output_(output[0], "name arg environment\n");

	ck_assert(has_own_session_(p.pid));
	ck_assert(has_own_session_(p.watcher));
	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	end_(&p);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

static int
pipe_numbered_(int fds[2])
{
	int	i, fd;

	if (0 > pipe(fds))
		return (-1);
	for (i = 0; i < 2; i++) {
		fd = fcntl(fds[i], F_DUPFD, next_fd);
		ck_assert_int_eq(fd, next_fd++);
		ck_assert_int_eq(close(fds[i]), 0);
		fds[i] = fd;
	}

	return (0);
}

START_TEST(test_process_start_descriptors)
{
	struct process	p;
	char		script[BUFSIZ];
	int		output[2];

	next_fd = FIRST_FD;
	process_libc.pipe = pipe_numbered_;
	(void)snprintf(script, sizeof(script), "for fd in %d %d %d %d %d %d;"
	    " do (: </dev/fd/$fd) 2>/dev/null && echo $fd; done", FIRST_FD,
	    FIRST_FD + 1, FIRST_FD + 2, FIRST_FD + 3, FIRST_FD + 4,
	    FIRST_FD + 5);
	ck_assert_int_eq(start_(&p, script, output), 0);
	ck_assert_int_eq(next_fd, FIRST_FD + 6);
	expect_output_(output[0], "");
	process_unwatch(&p);
	ck_assert_int_eq(waitpid(p.pid, NULL, 0), p.pid);
}
END_TEST

START_TEST(test_process_start_signals)
{
	struct process	p;
	sigset_t	mask;
	int		output[2], status;

	ck_assert_int_eq(start_(&p, "kill -HUP $$; kill -USR1 $$;"
	    " kill -USR2 $$; echo alive; kill -TERM $$; echo alive", output),
	    0);
	expect_output_(output[0], "alive\n");
	ck_assert_int_eq(waitpid(p.pid, &status, 0), p.pid);
	ck_assert(WIFSIGNALED(status));
	ck_assert_int_eq(WTERMSIG(status), SIGTERM);
	process_unwatch(&p);

	ck_assert_int_eq(sigprocmask(SIG_SETMASK, NULL, &mask), 0);
	ck_assert_int_eq(sigismember(&mask, SIGTERM), 0);
	ck_assert_int_eq(sigismember(&mask, SIGHUP), 0);
}
END_TEST

static void
interrupt_(int sig)
{
	(void)sig;
}

START_TEST(test_process_start_interrupted)
{
	struct sigaction	act, saved;
	struct itimerval	often, never;
	struct process		p;
	int			output[2], i, ret;

	memset(&act, 0, sizeof(act));
	act.sa_handler = interrupt_;
	ck_assert_int_eq(sigaction(SIGALRM, &act, &saved), 0);
	memset(&never, 0, sizeof(never));
	often = never;
	often.it_value.tv_usec = often.it_interval.tv_usec = 50;
	for (i = 0; i < 20; i++) {
		ck_assert_int_eq(setitimer(ITIMER_REAL, &often, NULL), 0);
		ret = start_(&p, "exec sleep 60", output);
		if (0 == ret)
			process_unwatch(&p);
		ck_assert_int_eq(setitimer(ITIMER_REAL, &never, NULL), 0);
		ck_assert_int_eq(ret, 0);
		ck_assert_int_eq(waitpid(p.watcher, NULL, WNOHANG), -1);
		ck_assert_int_eq(errno, ECHILD);
		ck_assert_int_eq(kill(-p.pid, SIGKILL), 0);
		ck_assert_int_eq(waitpid(p.pid, NULL, 0), p.pid);
		ck_assert_int_eq(close(output[0]), 0);
	}
	ck_assert_int_eq(sigaction(SIGALRM, &saved, NULL), 0);
}
END_TEST

START_TEST(test_process_unwatch)
{
	struct process	p;
	int		output[2], num_fds;

	num_fds = open_fds_();
	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	process_unwatch(&p);
	ck_assert_int_eq(close(output[0]), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(p.watcher, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(kill(-p.pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(p.pid, NULL, 0), p.pid);
}
END_TEST

/*
 * Every process involved inherits the write end of `alive`, so reading it
 * comes to an end only when all of them have ended.
 */
static pid_t
start_control_(struct process *p, int alive[2])
{
	int	ready[2], output[2];
	pid_t	control;

	ck_assert_int_eq(pipe(alive), 0);
	ck_assert_int_eq(pipe(ready), 0);
	(void)fflush(NULL);
	control = fork();
	if (0 == control) {
		if (0 != start_(p, "sleep 60 & sleep 60", output) ||
		    (ssize_t)sizeof(*p) != write(ready[1], p, sizeof(*p)))
			_exit(1);
		for (;;)
			(void)pause();
	}
	ck_assert_int_gt(control, 0);
	ck_assert_int_eq(close(alive[1]), 0);
	ck_assert_int_eq(close(ready[1]), 0);
	ck_assert_int_eq(read(ready[0], p, sizeof(*p)), (int)sizeof(*p));
	ck_assert_int_eq(close(ready[0]), 0);

	return (control);
}

START_TEST(test_process_watcher)
{
	struct process	p;
	int		alive[2];
	pid_t		control;

	control = start_control_(&p, alive);
	ck_assert_int_eq(kill(control, SIGKILL), 0);
	ck_assert_int_eq(waitpid(control, NULL, 0), control);
	expect_output_(alive[0], "");
}
END_TEST

START_TEST(test_process_watcher_signals)
{
	static const int	ignored[] = {
		SIGHUP, SIGINT, SIGTERM, SIGUSR1, SIGUSR2
	};
	struct process		p;
	size_t			i;
	int			output[2], status;

	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++)
		ck_assert_int_eq(kill(p.watcher, ignored[i]), 0);
	ck_assert_int_eq(kill(p.watcher, SIGSTOP), 0);
	ck_assert_int_eq(waitpid(p.watcher, &status, WUNTRACED), p.watcher);
	ck_assert(WIFSTOPPED(status));
	ck_assert_int_eq(kill(p.watcher, SIGCONT), 0);
	(void)poll(NULL, 0, 100);
	ck_assert_int_eq(waitpid(p.watcher, NULL, WNOHANG), 0);
	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(close(p.lifeline), 0);
	expect_killed_(&p);
	expect_output_(output[0], "");
}
END_TEST

/* An ended program that nobody collects stays in its group. */
START_TEST(test_process_watcher_waits_for_the_end)
{
	struct process	p;
	int		output[2], status;

	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	(void)poll(NULL, 0, 100);
	ck_assert_int_eq(waitpid(p.watcher, NULL, WNOHANG), 0);
	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(close(p.lifeline), 0);
	ck_assert_int_eq(waitpid(p.watcher, &status, 0), p.watcher);
	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), 1);
	ck_assert_int_eq(waitpid(p.pid, &status, 0), p.pid);
	ck_assert(WIFSIGNALED(status));
	ck_assert_int_eq(WTERMSIG(status), SIGKILL);
	expect_output_(output[0], "");
}
END_TEST

START_TEST(test_process_watcher_descriptors)
{
	struct process	p;
	int		output[2], inherited[2];

	ck_assert_int_eq(pipe(inherited), 0);
	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	ck_assert_int_eq(kill(-p.pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(p.pid, NULL, 0), p.pid);
	ck_assert_int_eq(close(inherited[1]), 0);
	expect_output_(inherited[0], "");
	ck_assert_int_eq(waitpid(p.watcher, NULL, WNOHANG), 0);
	ck_assert_int_eq(close(output[0]), 0);
	process_unwatch(&p);
}
END_TEST

static void
report_joined_(void)
{
	ssize_t	written;

	written = write(STDOUT_FILENO, "joined\n", 7);
	(void)written;
}

/*
 * The suite's own program stands in for one that is creating a process while
 * its group is killed: the new process enters the group only afterwards.
 */
static int
stand_in_(void)
{
	const pid_t	group = getpgrp(), parent = getpid();

	(void)alarm(STAND_IN_TIMEOUT_S);
	if (0 == fork()) {
		(void)alarm(STAND_IN_TIMEOUT_S);
		if (0 != setpgid(0, 0) ||
		    6 != write(STDOUT_FILENO, "ready\n", 6))
			return (1);
		while (parent == getppid())
			(void)poll(NULL, 0, 1);
		if (0 == setpgid(0, group))
			report_joined_();
	}
	for (;;)
		(void)pause();
}

START_TEST(test_process_watcher_late_member)
{
	struct process	p;
	char		script[BUFSIZ], line[sizeof("joined\n") - 1];
	int		output[2];

	(void)snprintf(script, sizeof(script), "exec '%s' late", self);
	ck_assert_int_eq(start_(&p, script, output), 0);
	ck_assert_int_eq(read(output[0], line, sizeof("ready\n") - 1),
	    (int)sizeof("ready\n") - 1);
	ck_assert_int_eq(close(p.lifeline), 0);
	/* It may be killed before it can say that it has joined. */
	ck_assert_int_ge(read(output[0], line, sizeof(line)), 0);
	expect_killed_(&p);
	expect_output_(output[0], "");
}
END_TEST

static int
pipe_fail_(int fds[2])
{
	if (0 < calls_left--)
		return (pipe(fds));
	errno = EMFILE;
	return (-1);
}

static int
open_fail_(const char *path, int flags, ...)
{
	(void)path;
	(void)flags;
	errno = EACCES;

	return (-1);
}

static pid_t
fork_fail_(void)
{
	if (0 < calls_left--)
		return (fork());
	errno = EAGAIN;
	return (-1);
}

static pid_t
fork_die_before_(void)
{
	if (0 == calls_left--)
		(void)raise(SIGKILL);
	return (fork());
}

static pid_t
fork_die_after_(void)
{
	pid_t	pid = fork();

	if (0 != pid && 0 == calls_left--)
		(void)raise(SIGKILL);
	return (pid);
}

START_TEST(test_process_start_control_dies)
{
	static pid_t	(*const when[])(void) = {
		fork_die_before_, fork_die_after_
	};
	struct process	p;
	int		alive[2], output[2], status, i, call;
	pid_t		control;

	for (i = 0; i < 2; i++) {
		for (call = 0; call < 2; call++) {
			ck_assert_int_eq(pipe(alive), 0);
			(void)fflush(NULL);
			control = fork();
			if (0 == control) {
				process_libc.fork = when[i];
				calls_left = call;
				(void)start_(&p, "exec sleep 60", output);
				_exit(0);
			}
			ck_assert_int_eq(close(alive[1]), 0);
			ck_assert_int_eq(waitpid(control, &status, 0),
			    control);
			ck_assert(WIFSIGNALED(status));
			ck_assert_int_eq(WTERMSIG(status), SIGKILL);
			expect_output_(alive[0], "");
		}
	}
}
END_TEST

static void
expect_failure_(const char *watcher, const char *path, int error)
{
	struct process	p;
	sigset_t	mask;
	char		sh[] = "sh", option[] = "-c", script[] = "sleep 60";
	char		*argv[4];
	int		num_fds, ret;

	argv[0] = sh;
	argv[1] = option;
	argv[2] = script;
	argv[3] = NULL;
	num_fds = open_fds_();
	ret = process_start(&p, watcher, path, argv);
	ck_assert_int_eq(errno, error);
	ck_assert_int_eq(ret, -1);
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	ck_assert_int_eq(sigprocmask(SIG_SETMASK, NULL, &mask), 0);
	ck_assert_int_eq(sigismember(&mask, SIGTERM), 0);
}

static pid_t
fork_watcher_dies_(void)
{
	static pid_t	watcher;

	if (0 == calls_left--) {
		ck_assert_int_eq(kill(watcher, SIGKILL), 0);
		ck_assert_int_eq(waitpid(watcher, NULL, 0), watcher);
	}
	watcher = fork();

	return (watcher);
}

START_TEST(test_process_start_watcher_dies)
{
	ck_assert(SIG_ERR != signal(SIGPIPE, SIG_IGN));
	process_libc.fork = fork_watcher_dies_;
	calls_left = 1;
	expect_failure_(self, "/bin/sh", EPIPE);
	ck_assert(SIG_ERR != signal(SIGPIPE, SIG_DFL));
}
END_TEST

static void
create_no_watcher_(const char *script)
{
	int	fd;

	create_file_(NO_WATCHER, 0700);
	fd = open(NO_WATCHER, O_WRONLY);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(write(fd, script, strlen(script)),
	    (int)strlen(script));
	ck_assert_int_eq(close(fd), 0);
}

START_TEST(test_process_start_no_watcher)
{
	create_no_watcher_("#!/bin/sh\nexit 0\n");
	expect_failure_(NO_WATCHER, "/bin/sh", ENOEXEC);
	create_no_watcher_("#!/bin/sh\nexec sleep 60 >&-\n");
	expect_failure_(NO_WATCHER, "/bin/sh", ENOEXEC);
	ck_assert_int_eq(chmod(NO_WATCHER, 0600), 0);
	expect_failure_(NO_WATCHER, "/bin/sh", EACCES);
	ck_assert_int_eq(unlink(NO_WATCHER), 0);
	expect_failure_(NO_WATCHER, "/bin/sh", ENOENT);
}
END_TEST

START_TEST(test_process_log_start)
{
	char		 title[] = "ezstream: test", option[] = "-t";
	char		 value[] = "it's one", none[] = "";
	char		*const argv[] = { title, option, value, none, NULL };
	char		*const alone[] = { title, NULL };
	struct process	 p;

	memset(&p, 0, sizeof(p));
	p.watcher = 34;
	log_set_verbosity(2);
	process_log_start("test", 12, "/a b/ezstream", argv);
	process_log_watcher(&p, "/a b/ezstream");
	ck_assert_ptr_eq(hooks_logged(), NULL);

	log_set_verbosity(3);
	process_log_start("test", 12, "/a b/ezstream", argv);
	ck_assert_str_eq(hooks_logged(), "started test process 12:"
	    " '/a b/ezstream' '-t' 'it'\\''s one' ''");
	ck_assert_int_eq(hooks_logged_priority(), LOG_DEBUG);
	process_log_start("test", 12, "/a b/ezstream", alone);
	ck_assert_str_eq(hooks_logged(),
	    "started test process 12: '/a b/ezstream'");
	process_log_watcher(&p, "/a b/ezstream");
	ck_assert_str_eq(hooks_logged(),
	    "started watcher process 34: '/a b/ezstream' '-L'");
	ck_assert_int_eq(hooks_logged_priority(), LOG_DEBUG);
}
END_TEST

START_TEST(test_process_is_watcher)
{
	char	 name[] = "ezstream", option[] = "-L", other[] = "-c";
	char	*argv[4];

	argv[0] = name;
	argv[1] = option;
	argv[2] = NULL;
	ck_assert(process_is_watcher(2, argv));
	argv[1] = NULL;
	ck_assert(!process_is_watcher(1, argv));
	argv[1] = other;
	ck_assert(!process_is_watcher(2, argv));
	argv[1] = option;
	argv[2] = other;
	argv[3] = NULL;
	ck_assert(!process_is_watcher(3, argv));
}
END_TEST

static void
expect_watch_refused_(int input)
{
	int	saved, ret;

	saved = fcntl(STDIN_FILENO, F_DUPFD, 3);
	ck_assert_int_ge(saved, 0);
	if (0 > input)
		(void)close(STDIN_FILENO);
	else
		(void)dup2(input, STDIN_FILENO);
	ret = process_watch();
	(void)dup2(saved, STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(ret, 1);
	ck_assert_str_eq(hooks_logged(),
	    "-L: only ezstream itself uses this option");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}

static pid_t
start_member_(void)
{
	pid_t	pid;

	(void)fflush(NULL);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		(void)alarm(STAND_IN_TIMEOUT_S);
		for (;;)
			(void)pause();
	}
	ck_assert_int_eq(setpgid(pid, pid), 0);

	return (pid);
}

/*
 * Watches in a process of its own, with every signal blocked as control does
 * it. Whatever that process logs goes to the returned descriptor.
 */
static int
start_watch_(struct process *p)
{
	sigset_t	all;
	int		input[2], output[2], ready = -1;

	ck_assert_int_eq(pipe(input), 0);
	ck_assert_int_eq(pipe(output), 0);
	(void)fflush(NULL);
	p->watcher = fork();
	ck_assert_int_ge(p->watcher, 0);
	if (0 == p->watcher) {
		(void)setsid();
		(void)sigfillset(&all);
		(void)sigprocmask(SIG_SETMASK, &all, NULL);
		(void)dup2(input[0], STDIN_FILENO);
		(void)dup2(output[1], STDOUT_FILENO);
		(void)close(input[1]);
		(void)close(output[1]);
		exit(process_watch());
	}
	ck_assert_int_eq(close(input[0]), 0);
	ck_assert_int_eq(close(output[1]), 0);
	ck_assert_int_eq(read(output[0], &ready, sizeof(ready)),
	    (int)sizeof(ready));
	ck_assert_int_eq(ready, 0);
	p->lifeline = input[1];

	return (output[0]);
}

START_TEST(test_process_watch_nothing_to_end)
{
	struct process	p;
	int		output, status;

	output = start_watch_(&p);
	ck_assert_int_eq(close(p.lifeline), 0);
	ck_assert_int_eq(waitpid(p.watcher, &status, 0), p.watcher);
	ck_assert_int_eq(status, 0);
	expect_output_(output, "");
}
END_TEST

static int
kill_nobody_leaves_(pid_t pid, int sig)
{
	(void)pid;
	(void)sig;

	return (0);
}

static int
kill_not_permitted_(pid_t pid, int sig)
{
	(void)pid;
	(void)sig;
	errno = EPERM;

	return (-1);
}

static void
report_log_(int priority, const char *format, va_list ap)
{
	char	message[128], line[256];
	int	len;

	(void)vsnprintf(message, sizeof(message), format, ap);
	len = snprintf(line, sizeof(line), "%s: %s\n",
	    LOG_ERR == priority ? "error" : "other", message);
	if (len != write(STDOUT_FILENO, line, (size_t)len))
		_exit(1);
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

static long
children_cpu_ms_(void)
{
	struct rusage	used;

	ck_assert_int_eq(getrusage(RUSAGE_CHILDREN, &used), 0);

	return ((long)(used.ru_utime.tv_sec + used.ru_stime.tv_sec) * 1000 +
	    (long)(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1000);
}

static void
expect_given_up_(int (*fake)(pid_t, int))
{
	const pid_t	member = start_member_();
	struct process	p;
	int		output, status;

	process_libc.kill = fake;
	output = start_watch_(&p);
	ck_assert_int_eq(write(p.lifeline, &member, sizeof(member)),
	    (int)sizeof(member));
	ck_assert_int_eq(close(p.lifeline), 0);
	ck_assert_int_eq(waitpid(p.watcher, &status, 0), p.watcher);
	if (block_log_ == log_libc.vsyslog) {
		ck_assert(WIFSIGNALED(status));
		ck_assert_int_eq(WTERMSIG(status), SIGALRM);
		expect_output_(output, "");
	} else {
		ck_assert(WIFEXITED(status));
		ck_assert_int_eq(WEXITSTATUS(status), 1);
		expect_output_(output,
		    "error: some processes may still be running\n");
	}
	ck_assert_int_eq(kill(member, SIGKILL), 0);
	ck_assert_int_eq(waitpid(member, NULL, 0), member);
}

START_TEST(test_process_watch_gives_up)
{
	const long	before = children_cpu_ms_();

	log_libc.vsyslog = report_log_;
	expect_given_up_(kill_nobody_leaves_);
	expect_given_up_(kill_not_permitted_);
	ck_assert_int_lt(children_cpu_ms_() - before, 500);
}
END_TEST

START_TEST(test_process_watch_log_blocked)
{
	log_libc.vsyslog = block_log_;
	ck_assert(SIG_ERR != signal(SIGALRM, SIG_IGN));
	expect_given_up_(kill_nobody_leaves_);
	ck_assert(SIG_ERR != signal(SIGALRM, SIG_DFL));
}
END_TEST

START_TEST(test_process_group_exists)
{
	const pid_t	member = start_member_();

	ck_assert(process_group_exists(member));
	process_libc.kill = kill_not_permitted_;
	ck_assert(process_group_exists(member));
	process_libc = saved_libc;
	ck_assert_int_eq(kill(member, SIGKILL), 0);
	ck_assert_int_eq(waitpid(member, NULL, 0), member);
	ck_assert(!process_group_exists(member));
}
END_TEST

static void
expect_replaced_(int sig)
{
	struct process	p;
	int		output[2], num_fds, ret;
	pid_t		first;

	num_fds = open_fds_();
	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	first = p.watcher;
	ck_assert_int_eq(process_rewatch(&p, self), 0);
	ck_assert_int_eq(p.watcher, first);

	ck_assert_int_eq(kill(first, sig), 0);
	while (0 == (ret = process_rewatch(&p, self)))
		(void)poll(NULL, 0, 1);
	ck_assert_int_eq(ret, 1);
	ck_assert_int_ne(p.watcher, first);
	ck_assert_int_eq(waitpid(first, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	ck_assert_int_eq(kill(p.watcher, SIGTERM), 0);
	(void)poll(NULL, 0, 100);
	ck_assert_int_eq(process_rewatch(&p, self), 0);

	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(close(p.lifeline), 0);
	expect_killed_(&p);
	expect_output_(output[0], "");
	ck_assert_int_eq(open_fds_(), num_fds);
}

START_TEST(test_process_rewatch)
{
	expect_replaced_(SIGKILL);
	expect_replaced_(SIGSTOP);
}
END_TEST

/* Without a watcher, process_unwatch() has nothing to do. */
START_TEST(test_process_rewatch_fails)
{
	struct process	p;
	sigset_t	mask;
	int		output[2], num_fds, ret;

	ck_assert_int_eq(start_(&p, "exec sleep 60", output), 0);
	num_fds = open_fds_();
	ck_assert_int_eq(kill(p.watcher, SIGSTOP), 0);
	process_libc.pipe = pipe_fail_;
	calls_left = 0;
	while (0 == (ret = process_rewatch(&p, self)))
		(void)poll(NULL, 0, 1);
	ck_assert_int_eq(errno, EMFILE);
	ck_assert_int_eq(ret, -1);
	ck_assert_int_eq(p.watcher, 0);
	ck_assert_int_eq(open_fds_(), num_fds - 1);
	process_unwatch(&p);
	ck_assert_int_eq(open_fds_(), num_fds - 1);
	ck_assert_int_eq(sigprocmask(SIG_SETMASK, NULL, &mask), 0);
	ck_assert_int_eq(sigismember(&mask, SIGTERM), 0);

	ck_assert_int_eq(waitpid(p.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(kill(p.pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(p.pid, NULL, 0), p.pid);
	ck_assert_int_eq(close(output[0]), 0);
}
END_TEST

START_TEST(test_process_watch_refused)
{
	int	fd;

	fd = open("/dev/null", O_RDONLY);
	ck_assert_int_ge(fd, 0);
	expect_watch_refused_(fd);
	ck_assert_int_eq(close(fd), 0);
	hooks_restore();
	hooks_capture_log();
	expect_watch_refused_(-1);
}
END_TEST

START_TEST(test_process_start_fails)
{
	int	i;

	create_file_(BUILDDIR "/check_process-plain", 0600);
	expect_failure_(self, BUILDDIR "/check_process-plain", EACCES);
	ck_assert_int_eq(unlink(BUILDDIR "/check_process-plain"), 0);
	expect_failure_(self, BUILDDIR "/check_process-missing", ENOENT);

	process_libc.pipe = pipe_fail_;
	for (i = 0; i < 3; i++) {
		calls_left = i;
		expect_failure_(self, "/bin/sh", EMFILE);
	}
	process_libc = saved_libc;
	process_libc.fork = fork_fail_;
	for (i = 0; i < 2; i++) {
		calls_left = i;
		expect_failure_(self, "/bin/sh", EAGAIN);
	}
}
END_TEST

START_TEST(test_process_start_shell)
{
	const char	script[] = "read line; echo $line; echo noise $line >&2;"
			    " kill -PIPE $$; kill -USR1 $$; echo alive";
	int		in[2], err[2], saved[2], num_fds, fds[2], status[2];
	pid_t		pid[2];
	ssize_t 	n;
	void		(*previous)(int);

	previous = signal(SIGPIPE, SIG_IGN);
	num_fds = open_fds_();
	ck_assert_int_eq(pipe(in), 0);
	ck_assert_int_eq(pipe(err), 0);
	ck_assert_int_eq(write(in[1], "one\n", 4), 4);
	(void)fflush(NULL);
	saved[0] = dup(STDIN_FILENO);
	saved[1] = dup(STDERR_FILENO);
	(void)dup2(in[0], STDIN_FILENO);
	(void)dup2(err[1], STDERR_FILENO);
	fds[0] = process_start_shell(script, STDIN_FILENO, 0, environ,
	    &pid[0]);
	(void)waitpid(pid[0], &status[0], 0);
	n = write(in[1], "two\n", 4);
	fds[1] = process_start_shell(script, STDIN_FILENO, 1, environ,
	    &pid[1]);
	(void)waitpid(pid[1], &status[1], 0);
	(void)dup2(saved[0], STDIN_FILENO);
	(void)dup2(saved[1], STDERR_FILENO);
	ck_assert_int_eq(close(saved[0]), 0);
	ck_assert_int_eq(close(saved[1]), 0);
	ck_assert_int_eq(close(err[1]), 0);

	ck_assert_int_eq(n, 4);
	ck_assert_int_ge(fds[0], 0);
	ck_assert_int_ge(fds[1], 0);
	ck_assert_int_eq(fcntl(fds[0], F_GETFD), FD_CLOEXEC);
	expect_output_(fds[0], "one\n");
	expect_output_(fds[1], "two\n");
	expect_output_(err[0], "noise one\n");
	ck_assert_int_ne(status[0], 0);
	ck_assert_int_ne(status[1], 0);
	ck_assert_int_eq(close(in[0]), 0);
	ck_assert_int_eq(close(in[1]), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
	(void)signal(SIGPIPE, previous);
}
END_TEST

START_TEST(test_process_start_shell_input)
{
	int	in[2], num_fds, fd;
	pid_t	pid;

	num_fds = open_fds_();
	ck_assert_int_eq(pipe(in), 0);
	(void)fcntl(in[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(in[1], F_SETFD, FD_CLOEXEC);
	ck_assert_int_eq(write(in[1], "input\n", 6), 6);
	(void)fflush(NULL);
	fd = process_start_shell("cat; echo end", in[0], 0, environ, &pid);
	ck_assert_int_eq(close(in[1]), 0);
	expect_output_(fd, "input\nend\n");
	ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
	ck_assert_int_eq(close(in[0]), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

/* The worker ignores these, but a program has to deal with them itself. */
START_TEST(test_process_start_shell_signals)
{
	static const struct {
		int		 sig;
		const char	*script;
	}		tests[] = {
		{ SIGHUP, "echo x; kill -HUP $$; echo alive" },
		{ SIGUSR1, "echo x; kill -USR1 $$; echo alive" },
		{ SIGUSR2, "echo x; kill -USR2 $$; echo alive" }
	};
	void		(*previous)(int);
	size_t		i;
	pid_t		pid;
	int		fd;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		previous = signal(tests[i].sig, SIG_IGN);
		(void)fflush(NULL);
		fd = process_start_shell(tests[i].script, STDIN_FILENO, 0,
		    environ, &pid);
		(void)signal(tests[i].sig, previous);
		ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
		expect_output_(fd, "x\n");
	}
}
END_TEST

START_TEST(test_process_environment)
{
	const char	  script[] = "echo \"$EZ_ONE|$EZ_ONE_MORE|$EZ_TWO\"";
	char		**environment;
	pid_t		  pid;
	int		  fd;

	ck_assert_int_eq(setenv("EZ_ONE_MORE", "more", 1), 0);
	ck_assert_int_eq(setenv("EZ_TWO", "two", 1), 0);
	(void)fflush(NULL);
	environment = process_environment_create("EZ_ONE", "it's = $HOME");
	fd = process_start_shell(script, STDIN_FILENO, 0, environment, &pid);
	process_environment_destroy(environment);
	ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
	expect_output_(fd, "it's = $HOME|more|two\n");

	ck_assert_int_eq(setenv("EZ_ONE", "outer", 1), 0);
	environment = process_environment_create("EZ_ONE", "");
	fd = process_start_shell(script, STDIN_FILENO, 0, environment, &pid);
	process_environment_destroy(environment);
	ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
	expect_output_(fd, "|more|two\n");
	ck_assert_str_eq(getenv("EZ_ONE"), "outer");
}
END_TEST

START_TEST(test_process_start_shell_fails)
{
	int	num_fds;
	pid_t	pid = 7;

	num_fds = open_fds_();
	calls_left = 0;
	process_libc.pipe = pipe_fail_;
	ck_assert_int_eq(process_start_shell("exit", STDIN_FILENO, 0,
	    environ, &pid),
	    -1);
	ck_assert_int_eq(errno, EMFILE);
	process_libc = saved_libc;
	calls_left = 0;
	process_libc.fork = fork_fail_;
	ck_assert_int_eq(process_start_shell("exit", STDIN_FILENO, 0,
	    environ, &pid),
	    -1);
	ck_assert_int_eq(errno, EAGAIN);
	ck_assert_int_eq(pid, 7);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

static int
start_child_(struct process_child *c, const char *script, int in)
{
	char	 sh[] = "sh", option[] = "-c";
	char	 name[] = "name", arg[] = "arg";
	char	*argv[6];
	int	 ret, error;

	argv[0] = sh;
	argv[1] = option;
	argv[2] = xstrdup(script);
	argv[3] = name;
	argv[4] = arg;
	argv[5] = NULL;
	(void)fflush(NULL);
	ret = process_start_child(c, "/bin/sh", argv, in);
	error = errno;
	xfree(argv[2]);
	errno = error;

	return (ret);
}

START_TEST(test_process_start_child)
{
	struct process_child	c;
	int			num_fds, status;

	num_fds = open_fds_();
	ck_assert_int_eq(setenv("CHECK_PROCESS", "environment", 1), 0);
	ck_assert_int_eq(start_child_(&c, "read line <&3;"
	    " echo $0 $1 $CHECK_PROCESS $line >&3", STDIN_FILENO), 0);
	ck_assert_int_eq(waitpid(c.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(getpgid(c.pid), getpgrp());
	ck_assert_int_eq(getsid(c.pid), getsid(0));

	ck_assert_int_eq(write(c.channel, "line\n", 5), 5);
	expect_output_(c.channel, "name arg environment line\n");
	ck_assert_int_eq(waitpid(c.pid, &status, 0), c.pid);
	ck_assert_int_eq(status, 0);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

/* A second child that held the first one's channel would keep it open. */
START_TEST(test_process_start_child_channel_ends)
{
	struct process_child	first, second;
	int			status;

	ck_assert_int_eq(start_child_(&first, "read line <&3 || exit 7",
	    PROCESS_NO_INPUT), 0);
	ck_assert_int_eq(start_child_(&second, "exec sleep 60",
	    PROCESS_NO_INPUT), 0);

	ck_assert_int_eq(close(first.channel), 0);
	ck_assert_int_eq(waitpid(first.pid, &status, 0), first.pid);
	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), 7);

	ck_assert_int_eq(waitpid(second.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(kill(second.pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(second.pid, NULL, 0), second.pid);
	ck_assert_int_eq(close(second.channel), 0);
}
END_TEST

/* Check may be using this number, so nothing is asserted meanwhile. */
static int
socketpair_as_channel_(int domain, int type, int protocol, int fds[2])
{
	int	pair[2];

	if (0 > socketpair(domain, type, protocol, pair))
		return (-1);
	fds[0] = fcntl(pair[0], F_DUPFD, FIRST_FD);
	(void)close(pair[0]);
	fds[1] = dup2(pair[1], PROCESS_PARENT_CHANNEL);
	if (PROCESS_PARENT_CHANNEL != pair[1])
		(void)close(pair[1]);

	return (0);
}

static int
pipe_swapped_(int fds[2])
{
	int	pair[2];

	if (0 > pipe(pair))
		return (-1);
	fds[0] = fcntl(pair[0], F_DUPFD, FIRST_FD);
	(void)close(pair[0]);
	fds[1] = fcntl(pair[1], F_DUPFD, 0);
	(void)close(pair[1]);

	return (0);
}

/* Any other input than the test's own gets the number of the channel, too. */
static int
start_with_free_channel_(struct process_child *c, const char *path,
    const char *script, int in)
{
	char	sh[] = "sh", option[] = "-c";
	char	*argv[4];
	int	saved, flags, ret, error;

	argv[0] = sh;
	argv[1] = option;
	argv[2] = xstrdup(script);
	argv[3] = NULL;
	flags = fcntl(PROCESS_PARENT_CHANNEL, F_GETFD);
	saved = fcntl(PROCESS_PARENT_CHANNEL, F_DUPFD, FIRST_FD);
	if (0 <= saved)
		(void)fcntl(saved, F_SETFD, FD_CLOEXEC);
	(void)close(PROCESS_PARENT_CHANNEL);
	if (STDIN_FILENO != in)
		in = dup2(in, PROCESS_PARENT_CHANNEL);
	ret = process_start_child(c, path, argv, in);
	error = errno;
	(void)close(PROCESS_PARENT_CHANNEL);
	if (0 <= saved) {
		(void)dup2(saved, PROCESS_PARENT_CHANNEL);
		(void)fcntl(PROCESS_PARENT_CHANNEL, F_SETFD, flags);
		(void)close(saved);
	}
	xfree(argv[2]);
	errno = error;

	return (ret);
}

START_TEST(test_process_start_child_input)
{
	struct process_child	c;
	int			fds[2], num_fds;

	num_fds = open_fds_();
	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(write(fds[1], "input\n", 6), 6);
	ck_assert_int_eq(start_with_free_channel_(&c, "/bin/sh",
	    "read line; echo $line >&3", fds[0]), 0);
	expect_output_(c.channel, "input\n");
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);
	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(close(fds[1]), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

START_TEST(test_process_start_child_input_once)
{
	struct process_child	c;
	char			script[BUFSIZ];
	int			fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(write(fds[1], "input\n", 6), 6);
	ck_assert_int_eq(close(fds[1]), 0);
	ck_assert_int_eq(fcntl(fds[0], F_DUPFD, FIRST_FD), FIRST_FD);
	ck_assert_int_eq(close(fds[0]), 0);
	(void)snprintf(script, sizeof(script), "cat >&3;"
	    " (: </dev/fd/%d) 2>/dev/null && echo %d >&3; :", FIRST_FD,
	    FIRST_FD);
	ck_assert_int_eq(start_child_(&c, script, FIRST_FD), 0);
	expect_output_(c.channel, "input\n");
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);
	ck_assert_int_eq(close(FIRST_FD), 0);
}
END_TEST

START_TEST(test_process_start_child_no_input)
{
	struct process_child	c;
	int			fds[2], saved, ret;

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(write(fds[1], "input\n", 6), 6);
	ck_assert_int_eq(close(fds[1]), 0);
	saved = dup(STDIN_FILENO);
	ck_assert_int_eq(dup2(fds[0], STDIN_FILENO), STDIN_FILENO);
	ret = start_child_(&c, "cat >&3 && echo end >&3", PROCESS_NO_INPUT);
	ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(ret, 0);
	expect_output_(c.channel, "end\n");
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);
}
END_TEST

/* dup2() does nothing if both numbers are the same. */
START_TEST(test_process_start_child_channel_number)
{
	struct process_child	c;

	process_libc.socketpair = socketpair_as_channel_;
	ck_assert_int_eq(start_with_free_channel_(&c, "/bin/sh",
	    "echo here >&3", STDIN_FILENO), 0);
	expect_output_(c.channel, "here\n");
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);
}
END_TEST

START_TEST(test_process_start_child_report_number)
{
	struct process_child	c;
	int			ret, error;

	process_libc.pipe = pipe_swapped_;
	ret = start_with_free_channel_(&c, BUILDDIR "/check_process-missing",
	    "", STDIN_FILENO);
	error = errno;
	ck_assert_int_eq(ret, -1);
	ck_assert_int_eq(error, ENOENT);
}
END_TEST

START_TEST(test_process_start_child_closes_channel)
{
	struct process_child	c;

	ck_assert_int_eq(start_child_(&c, "exec sleep 60 3>&-",
	    PROCESS_NO_INPUT), 0);
	expect_output_(c.channel, "");
	ck_assert_int_eq(waitpid(c.pid, NULL, WNOHANG), 0);
	ck_assert_int_eq(kill(c.pid, SIGKILL), 0);
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);
}
END_TEST

START_TEST(test_process_start_child_signals)
{
	struct process_child	c;
	sigset_t		mask;

	ck_assert_int_eq(start_child_(&c, "kill -HUP $$; kill -USR1 $$;"
	    " kill -USR2 $$; echo alive >&3; kill -TERM $$; echo alive >&3",
	    PROCESS_NO_INPUT), 0);
	expect_output_(c.channel, "alive\n");
	ck_assert_int_eq(waitpid(c.pid, NULL, 0), c.pid);

	ck_assert_int_eq(sigprocmask(SIG_SETMASK, NULL, &mask), 0);
	ck_assert_int_eq(sigismember(&mask, SIGTERM), 0);
}
END_TEST

static int
socketpair_fail_(int domain, int type, int protocol, int fds[2])
{
	(void)domain;
	(void)type;
	(void)protocol;
	(void)fds;
	errno = ENOBUFS;

	return (-1);
}

static void
expect_child_failure_(const char *path, int error)
{
	struct process_child	c;
	sigset_t		mask;
	char			sh[] = "sh", *argv[2];
	int			num_fds, ret;

	argv[0] = sh;
	argv[1] = NULL;
	num_fds = open_fds_();
	ret = process_start_child(&c, path, argv, PROCESS_NO_INPUT);
	ck_assert_int_eq(errno, error);
	ck_assert_int_eq(ret, -1);
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	ck_assert_int_eq(sigprocmask(SIG_SETMASK, NULL, &mask), 0);
	ck_assert_int_eq(sigismember(&mask, SIGTERM), 0);
}

START_TEST(test_process_start_child_fails)
{
	int	(*util_open)(const char *, int, ...);

	expect_child_failure_(BUILDDIR "/check_process-missing", ENOENT);

	process_libc.socketpair = socketpair_fail_;
	expect_child_failure_("/bin/sh", ENOBUFS);
	process_libc = saved_libc;

	calls_left = 0;
	process_libc.pipe = pipe_fail_;
	expect_child_failure_("/bin/sh", EMFILE);
	process_libc = saved_libc;

	calls_left = 0;
	process_libc.fork = fork_fail_;
	expect_child_failure_("/bin/sh", EAGAIN);
	process_libc = saved_libc;

	util_open = util_libc.open;
	util_libc.open = open_fail_;
	expect_child_failure_("/bin/sh", EACCES);
	util_libc.open = util_open;
}
END_TEST

START_TEST(test_process_start_child_interrupted)
{
	struct sigaction	act, saved;
	struct itimerval	often, never;
	int			i;

	memset(&act, 0, sizeof(act));
	act.sa_handler = interrupt_;
	ck_assert_int_eq(sigaction(SIGALRM, &act, &saved), 0);
	memset(&never, 0, sizeof(never));
	often = never;
	often.it_value.tv_usec = often.it_interval.tv_usec = 50;
	for (i = 0; i < 20; i++) {
		ck_assert_int_eq(setitimer(ITIMER_REAL, &often, NULL), 0);
		expect_child_failure_(BUILDDIR "/check_process-missing",
		    ENOENT);
		ck_assert_int_eq(setitimer(ITIMER_REAL, &never, NULL), 0);
	}
	ck_assert_int_eq(sigaction(SIGALRM, &saved, NULL), 0);
}
END_TEST

Suite *
process_suite(void)
{
	Suite	*s;
	TCase	*tc_process;

	s = suite_create("Process");

	tc_process = tcase_create("Process");
	tcase_add_checked_fixture(tc_process, setup_checked, teardown_checked);
	tcase_set_timeout(tc_process, TEST_TIMEOUT_S);
	tcase_add_test(tc_process, test_process_path);
	tcase_add_test(tc_process, test_process_start);
	tcase_add_test(tc_process, test_process_start_descriptors);
	tcase_add_test(tc_process, test_process_start_signals);
	tcase_add_test(tc_process, test_process_start_interrupted);
	tcase_add_test(tc_process, test_process_unwatch);
	tcase_add_test(tc_process, test_process_watcher);
	tcase_add_test(tc_process, test_process_watcher_signals);
	tcase_add_test(tc_process, test_process_watcher_waits_for_the_end);
	tcase_add_test(tc_process, test_process_watcher_descriptors);
	tcase_add_test(tc_process, test_process_watcher_late_member);
	tcase_add_test(tc_process, test_process_start_fails);
	tcase_add_test(tc_process, test_process_start_control_dies);
	tcase_add_test(tc_process, test_process_start_watcher_dies);
	tcase_add_test(tc_process, test_process_start_no_watcher);
	tcase_add_test(tc_process, test_process_log_start);
	tcase_add_test(tc_process, test_process_is_watcher);
	tcase_add_test(tc_process, test_process_watch_nothing_to_end);
	tcase_add_test(tc_process, test_process_watch_refused);
	tcase_add_test(tc_process, test_process_watch_gives_up);
	tcase_add_test(tc_process, test_process_watch_log_blocked);
	tcase_add_test(tc_process, test_process_group_exists);
	tcase_add_test(tc_process, test_process_rewatch);
	tcase_add_test(tc_process, test_process_rewatch_fails);
	tcase_add_test(tc_process, test_process_start_shell);
	tcase_add_test(tc_process, test_process_start_shell_input);
	tcase_add_test(tc_process, test_process_start_shell_signals);
	tcase_add_test(tc_process, test_process_start_shell_fails);
	tcase_add_test(tc_process, test_process_environment);
	tcase_add_test(tc_process, test_process_start_child);
	tcase_add_test(tc_process, test_process_start_child_channel_ends);
	tcase_add_test(tc_process, test_process_start_child_input);
	tcase_add_test(tc_process, test_process_start_child_input_once);
	tcase_add_test(tc_process, test_process_start_child_no_input);
	tcase_add_test(tc_process, test_process_start_child_channel_number);
	tcase_add_test(tc_process, test_process_start_child_report_number);
	tcase_add_test(tc_process, test_process_start_child_closes_channel);
	tcase_add_test(tc_process, test_process_start_child_signals);
	tcase_add_test(tc_process, test_process_start_child_fails);
	tcase_add_test(tc_process, test_process_start_child_interrupted);
	suite_add_tcase(s, tc_process);

	return (s);
}

void
setup_checked(void)
{
	if (0 < log_init("check_process"))
		ck_abort_msg("setup_checked failed");
	saved_log = log_libc;
	hooks_capture_log();
	saved_libc = process_libc;
	saved_path = xstrdup(getenv("PATH"));
}

void
teardown_checked(void)
{
	process_libc = saved_libc;
	(void)setenv("PATH", saved_path, 1);
	xfree(saved_path);
	hooks_restore();
	log_libc = saved_log;
	log_set_verbosity(0);
	log_exit();
}

int
main(int argc, char *argv[])
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	if (process_is_watcher(argc, argv)) {
		log_libc.vsyslog = ignore_log_;
		return (0 == strcmp(argv[0], "ezstream: watcher") ?
		    process_watch() : 1);
	}
	if (1 < argc)
		return (stand_in_());

	self = argv[0];
	s = process_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
