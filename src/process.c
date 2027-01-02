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
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "process.h"
#include "process_private.h"
#include "util.h"
#include "xalloc.h"

#define PROCESS_GIVE_UP_S	2
#define PROCESS_POLL_NS 	5000000L
#define PROCESS_LOG_S		1
#define PROCESS_SHELL		"/bin/sh"

extern char	**environ;

#ifndef EZ_TEST_HOOKS
static const
#endif
struct process_libc	 process_libc = {
	pipe,
	socketpair,
	fork,
	kill
};

static char	 process_watcher_name[] = "ezstream: watcher";
static char	 process_watcher_option[] = "-L";
static char	*const process_watcher_argv[] = {
	process_watcher_name, process_watcher_option, NULL
};
static char	 process_shell_name[] = "sh";
static char	 process_shell_option[] = "-c";

static int	process_executable_(const char *);
static void	process_hold_signals_(sigset_t *);
static int	process_pipe_(int [2]);
static void	process_end_(pid_t);
static void	process_limit_time_(unsigned int);
static int	process_kill_group_(pid_t);
static void	process_fail_(int);
static void	process_exec_watcher_(const char *, const int [2], int);
static void	process_exec_program_(const char *, char *const [], int, int,
		    const sigset_t *);
static void	process_exec_child_(const char *, char *const [], int, int,
		    int, const sigset_t *);
static void	process_exec_shell_(char *const [], int, int, int,
		    char *const []);
static int	process_started_(pid_t, const int [2], int);
static int	process_start_watcher_(struct process *, const char *,
		    const int [2]);
static int	process_add_watcher_(struct process *, const char *);
static int	process_start_program_(struct process *, const char *,
		    char *const [], const sigset_t *);
static int	process_start_child_(struct process_child *, const char *,
		    char *const [], int, const sigset_t *);
static char *	process_command_(const char *, char *const []);

static int
process_executable_(const char *path)
{
	struct stat	st;

	return (0 == stat(path, &st) &&
	    S_ISREG(st.st_mode) &&
	    0 == access(path, X_OK));
}

static void
process_hold_signals_(sigset_t *previous)
{
	sigset_t	all;

	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, previous);
}

static int
process_pipe_(int fds[2])
{
	if (0 > process_libc.pipe(fds))
		return (-1);
	(void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);

	return (0);
}

int
process_channel(int fds[2])
{
	if (0 > process_libc.socketpair(AF_UNIX, SOCK_STREAM, 0, fds))
		return (-1);
	(void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);

	return (0);
}

static void
process_end_(pid_t pid)
{
	sigset_t	previous;

	process_hold_signals_(&previous);
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, NULL, 0);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
}

static void
process_limit_time_(unsigned int seconds)
{
	sigset_t	set;

	(void)signal(SIGALRM, SIG_DFL);
	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGALRM);
	(void)sigprocmask(SIG_UNBLOCK, &set, NULL);
	(void)alarm(seconds);
}

/*
 * On some systems, a process that is just being created misses a signal to its
 * group. It joins the group before its parent can leave it, so an empty group
 * means that nobody was missed. Ended processes stay in their group until
 * they are collected, and nobody has to collect orphans, hence the limit.
 */
static int
process_kill_group_(pid_t group)
{
	const struct timespec	pause = { 0, PROCESS_POLL_NS };
	const time_t		end = time(NULL) + PROCESS_GIVE_UP_S;

	do {
		(void)process_libc.kill(-group, SIGKILL);
		if (!process_group_exists(group))
			return (0);
		(void)nanosleep(&pause, NULL);
	} while (time(NULL) < end);

	return (-1);
}

/*
 * process_fail_() and the process_exec functions run in forked children,
 * where only async-signal-safe functions are sure to work on every platform.
 */
static void
process_fail_(int report)
{
	const int	error = errno;
	ssize_t 	written;

	written = write(report, &error, sizeof(error));
	(void)written;
	_exit(1);
}

static void
process_exec_watcher_(const char *path, const int lifeline[2], int report)
{
	int	fd;

	(void)setsid();
	(void)dup2(lifeline[0], STDIN_FILENO);
	(void)dup2(report, STDOUT_FILENO);
	for (fd = STDERR_FILENO + 1; fd < lifeline[0]; fd++)
		(void)close(fd);
	(void)execve(path, process_watcher_argv, environ);
	process_fail_(STDOUT_FILENO);
}

static void
process_exec_program_(const char *path, char *const argv[], int lifeline,
    int report, const sigset_t *mask)
{
	const pid_t	pid = getpid();

	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGUSR1, SIG_IGN);
	(void)signal(SIGUSR2, SIG_IGN);
	(void)setsid();
	(void)sigprocmask(SIG_SETMASK, mask, NULL);
	if ((ssize_t)sizeof(pid) == write(lifeline, &pid, sizeof(pid)))
		(void)execve(path, argv, environ);
	process_fail_(report);
}

static void
process_exec_child_(const char *path, char *const argv[], int in,
    int channel, int report, const sigset_t *mask)
{
	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGUSR1, SIG_IGN);
	(void)signal(SIGUSR2, SIG_IGN);
	if (PROCESS_NO_INPUT == in && 0 > (in = util_open_null()))
		process_fail_(report);
	if (STDIN_FILENO != in) {
		(void)dup2(in, STDIN_FILENO);
		(void)close(in);
	}
	(void)dup2(channel, PROCESS_PARENT_CHANNEL);
	(void)fcntl(PROCESS_PARENT_CHANNEL, F_SETFD, 0);
	(void)sigprocmask(SIG_SETMASK, mask, NULL);
	(void)execve(path, argv, environ);
	process_fail_(report);
}

static void
process_exec_shell_(char *const argv[], int in, int quiet, int output,
    char *const environment[])
{
	int	fd;

	(void)signal(SIGHUP, SIG_DFL);
	(void)signal(SIGUSR1, SIG_DFL);
	(void)signal(SIGUSR2, SIG_DFL);
	(void)dup2(in, STDIN_FILENO);
	(void)dup2(output, STDOUT_FILENO);
	if (quiet) {
		fd = open("/dev/null", O_RDWR);
		(void)dup2(fd, STDERR_FILENO);
		(void)close(fd);
	}
	(void)execve(PROCESS_SHELL, argv, environment);
	_exit(127);
}

static int
process_started_(pid_t pid, const int report[2], int unreported)
{
	int	error = errno;

	(void)close(report[1]);
	if (0 <= pid) {
		if (0 >= read(report[0], &error, sizeof(error)))
			error = unreported;
		if (0 != error)
			process_end_(pid);
	}
	(void)close(report[0]);

	return (error);
}

static int
process_start_watcher_(struct process *p, const char *path,
    const int lifeline[2])
{
	int	report[2];

	if (0 > process_pipe_(report))
		return (errno);
	p->watcher = process_libc.fork();
	if (0 == p->watcher)
		process_exec_watcher_(path, lifeline, report[1]);

	return (process_started_(p->watcher, report, ENOEXEC));
}

/* Expects every signal to be held. The watcher keeps it that way. */
static int
process_add_watcher_(struct process *p, const char *path)
{
	int	lifeline[2], error;

	if (0 > process_pipe_(lifeline))
		error = errno;
	else {
		error = process_start_watcher_(p, path, lifeline);
		(void)close(lifeline[0]);
		p->lifeline = lifeline[1];
		if (0 != error)
			(void)close(p->lifeline);
	}
	if (0 != error)
		p->watcher = 0;

	return (error);
}

static int
process_start_program_(struct process *p, const char *path,
    char *const argv[], const sigset_t *mask)
{
	int	report[2];

	if (0 > process_pipe_(report))
		return (errno);
	p->pid = process_libc.fork();
	if (0 == p->pid)
		process_exec_program_(path, argv, p->lifeline, report[1],
		    mask);

	return (process_started_(p->pid, report, 0));
}

/*
 * The channel comes first and takes the lowest free number, so the report pipe
 * never has the number that the child's end of the channel gets.
 */
static int
process_start_child_(struct process_child *c, const char *path,
    char *const argv[], int in, const sigset_t *mask)
{
	int	channel[2], report[2], error;

	if (0 > process_channel(channel))
		return (errno);
	if (0 > process_pipe_(report))
		error = errno;
	else {
		c->pid = process_libc.fork();
		if (0 == c->pid)
			process_exec_child_(path, argv, in, channel[1],
			    report[1], mask);
		error = process_started_(c->pid, report, 0);
	}
	c->channel = channel[0];
	(void)close(channel[1]);
	if (0 != error)
		(void)close(c->channel);

	return (error);
}

char *
process_path(const char *name)
{
	const char	*dir;
	char		*path;
	size_t		 len, size;

	if (NULL == name)
		return (NULL);
	if (NULL != strchr(name, '/'))
		return (process_executable_(name) ? xstrdup(name) : NULL);

	for (dir = getenv("PATH"); NULL != dir;
	    dir = ('\0' == dir[len] ? NULL : &dir[len + 1])) {
		len = strcspn(dir, ":");
		size = len + strlen("./") + strlen(name) + 1;
		path = xmalloc(size);
		(void)snprintf(path, size, "%.*s%s%s", (int)len, dir,
		    0 < len ? "/" : "./", name);
		if (process_executable_(path))
			return (path);
		xfree(path);
	}

	return (NULL);
}

int
process_start(struct process *p, const char *self, const char *path,
    char *const argv[])
{
	sigset_t	previous;
	int		error;

	process_hold_signals_(&previous);
	error = process_add_watcher_(p, self);
	if (0 == error) {
		error = process_start_program_(p, path, argv, &previous);
		if (0 != error)
			process_unwatch(p);
	}
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);

	if (0 == error)
		return (0);
	errno = error;

	return (-1);
}

int
process_start_child(struct process_child *c, const char *path,
    char *const argv[], int in)
{
	sigset_t	previous;
	int		error;

	process_hold_signals_(&previous);
	error = process_start_child_(c, path, argv, in, &previous);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);

	if (0 == error)
		return (0);
	errno = error;

	return (-1);
}

char **
process_environment_create(const char *name, const char *value)
{
	const size_t	  len = strlen(name) + 1;
	const size_t	  size = len + strlen(value) + 1;
	char		**environment;
	size_t		  i, num = 0;

	while (NULL != environ[num])
		num++;
	environment = xcalloc(num + 2, sizeof(*environment));
	environment[0] = xmalloc(size);
	(void)snprintf(environment[0], size, "%s=%s", name, value);
	num = 1;
	for (i = 0; NULL != environ[i]; i++) {
		if (0 != strncmp(environ[i], environment[0], len))
			environment[num++] = environ[i];
	}

	return (environment);
}

void
process_environment_destroy(char *environment[])
{
	xfree(environment[0]);
	xfree(environment);
}

/*
 * Does what popen(3) does, but with any standard input, and returns the
 * descriptor of the output.
 */
int
process_start_shell(const char *command, int in, int quiet,
    char *const environment[], pid_t *pid)
{
	char	*argv[4];
	int	 output[2], error;
	pid_t	 shell;

	if (0 > process_pipe_(output))
		return (-1);
	argv[0] = process_shell_name;
	argv[1] = process_shell_option;
	argv[2] = xstrdup(command);
	argv[3] = NULL;
	shell = process_libc.fork();
	if (0 == shell)
		process_exec_shell_(argv, in, quiet, output[1], environment);
	error = errno;
	xfree(argv[2]);
	(void)close(output[1]);
	if (0 > shell) {
		(void)close(output[0]);
		errno = error;
		return (-1);
	}
	*pid = shell;

	return (output[0]);
}

int
process_rewatch(struct process *p, const char *self)
{
	sigset_t	previous;
	int		status, error;
	ssize_t 	written;

	if (p->watcher != waitpid(p->watcher, &status, WNOHANG | WUNTRACED))
		return (0);
	if (WIFSTOPPED(status))
		process_end_(p->watcher);
	(void)close(p->lifeline);

	process_hold_signals_(&previous);
	error = process_add_watcher_(p, self);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	if (0 != error) {
		errno = error;
		return (-1);
	}
	written = write(p->lifeline, &p->pid, sizeof(p->pid));
	(void)written;

	return (1);
}

void
process_unwatch(struct process *p)
{
	if (0 == p->watcher)
		return;
	process_end_(p->watcher);
	(void)close(p->lifeline);
}

static char *
process_command_(const char *path, char *const argv[])
{
	char	*command = util_shellquote(path), *quoted;
	size_t	 len = strlen(command), size, i;

	for (i = 1; NULL != argv[i]; i++) {
		quoted = util_shellquote(argv[i]);
		size = strlen(quoted) + 2;
		command = xreallocarray(command, len + size, sizeof(char));
		(void)snprintf(&command[len], size, " %s", quoted);
		len += size - 1;
		xfree(quoted);
	}

	return (command);
}

void
process_log_start(const char *role, pid_t pid, const char *path,
    char *const argv[])
{
	char	*command = process_command_(path, argv);

	log_debug("started %s process %ld: %s", role, (long)pid, command);
	xfree(command);
}

void
process_log_watcher(const struct process *p, const char *self)
{
	process_log_start("watcher", p->watcher, self, process_watcher_argv);
}

/* Members that may not be signalled exist, too. */
int
process_group_exists(pid_t group)
{
	return (0 == process_libc.kill(-group, 0) || ESRCH != errno);
}

int
process_is_watcher(int argc, char *argv[])
{
	return (2 == argc && 0 == strcmp(argv[1], process_watcher_option));
}

int
process_watch(void)
{
	const int	ready = 0;
	struct stat	st;
	pid_t		pid = 0;
	ssize_t 	written;

	if (0 > fstat(STDIN_FILENO, &st) || !S_ISFIFO(st.st_mode)) {
		log_error("%s: only ezstream itself uses this option",
		    process_watcher_option);
		return (1);
	}

	written = write(STDOUT_FILENO, &ready, sizeof(ready));
	(void)written;
	while (0 < read(STDIN_FILENO, &pid, sizeof(pid)))
		;
	if (1 < pid && 0 > process_kill_group_(pid)) {
		process_limit_time_(PROCESS_LOG_S);
		log_error("some processes may still be running");
		return (1);
	}

	return (0);
}
