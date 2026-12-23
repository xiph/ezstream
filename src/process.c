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
#include "xalloc.h"

extern char	**environ;

#ifndef EZ_TEST_HOOKS
static const
#endif
struct process_libc	 process_libc = {
	pipe,
	fork
};

static char	 process_watcher_name[] = "ezstream: watcher";
static char	 process_watcher_option[] = "-L";

static int	process_executable_(const char *);
static void	process_hold_signals_(sigset_t *);
static int	process_pipe_(int [2]);
static void	process_end_(pid_t);
static void	process_kill_group_(pid_t);
static void	process_fail_(int);
static void	process_exec_watcher_(const char *, const int [2], int);
static void	process_exec_program_(const char *, char *const [], int, int,
		    const sigset_t *);
static int	process_started_(pid_t, const int [2], int);
static int	process_start_watcher_(struct process *, const char *,
		    const int [2]);
static int	process_start_program_(struct process *, const char *,
		    char *const [], const sigset_t *);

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

static void
process_end_(pid_t pid)
{
	sigset_t	previous;

	process_hold_signals_(&previous);
	(void)kill(pid, SIGKILL);
	(void)waitpid(pid, NULL, 0);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
}

/*
 * On some systems, a process that is just being created misses a signal to its
 * group.  It joins the group before its parent can leave it, so an empty group
 * means that nobody was missed.  Ended processes stay in their group until
 * they are collected, and nobody has to collect orphans, hence the limit.
 */
static void
process_kill_group_(pid_t group)
{
	const time_t	end = time(NULL) + 2;

	while (0 == kill(-group, SIGKILL) && time(NULL) < end)
		;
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
	char	*const argv[] = {
		process_watcher_name, process_watcher_option, NULL
	};
	int	 fd;

	(void)setsid();
	(void)dup2(lifeline[0], STDIN_FILENO);
	(void)dup2(report, STDOUT_FILENO);
	for (fd = STDERR_FILENO + 1; fd < lifeline[0]; fd++)
		(void)close(fd);
	(void)execve(path, argv, environ);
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
	int		lifeline[2], error;

	if (0 > process_pipe_(lifeline))
		return (-1);
	p->lifeline = lifeline[1];

	process_hold_signals_(&previous);
	error = process_start_watcher_(p, self, lifeline);
	(void)close(lifeline[0]);
	if (0 != error)
		(void)close(p->lifeline);
	else {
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

void
process_unwatch(struct process *p)
{
	process_end_(p->watcher);
	(void)close(p->lifeline);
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
	if (0 != pid)
		process_kill_group_(pid);

	return (0);
}
