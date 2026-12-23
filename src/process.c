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

static int	process_executable_(const char *);
static void	process_hold_signals_(sigset_t *);
static int	process_pipe_(int [2]);
static void	process_close_(const int [2]);
static void	process_reap_(pid_t);
static void	process_kill_group_(pid_t);
static void	process_exec_(const char *, char *const [], int,
		    const sigset_t *);
static void	process_watch_(const int [2], pid_t);
static int	process_launch_(struct process *, const char *,
		    char *const [], const sigset_t *);
static int	process_guard_(struct process *, const int [2]);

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
process_close_(const int fds[2])
{
	(void)close(fds[0]);
	(void)close(fds[1]);
}

static void
process_reap_(pid_t pid)
{
	sigset_t	previous;

	process_hold_signals_(&previous);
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
		(void)waitpid(-group, NULL, WNOHANG);
}

/*
 * This and process_watch_() run in forked children, where only
 * async-signal-safe functions are sure to work on every platform.
 */
static void
process_exec_(const char *path, char *const argv[], int report,
    const sigset_t *mask)
{
	int	error;
	ssize_t	written;

	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGUSR1, SIG_IGN);
	(void)signal(SIGUSR2, SIG_IGN);
	(void)setsid();
	(void)sigprocmask(SIG_SETMASK, mask, NULL);
	(void)execve(path, argv, environ);
	error = errno;
	written = write(report, &error, sizeof(error));
	(void)written;
	_exit(1);
}

static void
process_watch_(const int lifeline[2], pid_t pid)
{
	char	c;
	int	fd;

	(void)setsid();
	(void)close(lifeline[1]);
	for (fd = 0; fd < lifeline[0]; fd++)
		(void)close(fd);
	while (0 < read(lifeline[0], &c, sizeof(c)))
		;
	process_kill_group_(pid);
	_exit(0);
}

static int
process_launch_(struct process *p, const char *path, char *const argv[],
    const sigset_t *mask)
{
	int	report[2], error = 0;

	if (0 > process_pipe_(report))
		return (errno);
	p->pid = process_libc.fork();
	if (0 == p->pid)
		process_exec_(path, argv, report[1], mask);
	if (0 > p->pid) {
		error = errno;
		process_close_(report);
		return (error);
	}

	(void)close(report[1]);
	if (0 < read(report[0], &error, sizeof(error)))
		process_reap_(p->pid);
	(void)close(report[0]);

	return (error);
}

static int
process_guard_(struct process *p, const int lifeline[2])
{
	int	error;

	p->watcher = process_libc.fork();
	if (0 == p->watcher)
		process_watch_(lifeline, p->pid);
	if (0 > p->watcher) {
		error = errno;
		process_kill_group_(p->pid);
		process_reap_(p->pid);
		return (error);
	}

	return (0);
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
process_start(struct process *p, const char *path, char *const argv[])
{
	sigset_t	previous;
	int		lifeline[2], error;

	if (0 > process_pipe_(lifeline))
		return (-1);

	process_hold_signals_(&previous);
	error = process_launch_(p, path, argv, &previous);
	if (0 == error)
		error = process_guard_(p, lifeline);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);

	if (0 != error) {
		process_close_(lifeline);
		errno = error;
		return (-1);
	}
	(void)close(lifeline[0]);
	p->lifeline = lifeline[1];

	return (0);
}

void
process_unwatch(struct process *p)
{
	(void)kill(p->watcher, SIGKILL);
	process_reap_(p->watcher);
	(void)close(p->lifeline);
}
