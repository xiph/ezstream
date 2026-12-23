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

#include <sys/types.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "control.h"
#include "log.h"
#include "process.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define CONTROL_NUM_SIGNALS	\
	(sizeof(control_signals) / sizeof(control_signals[0]))

/* Milliseconds after TERM, INT or the worker's end; all within a second. */
#define CONTROL_KILL_MS		700
#define CONTROL_GIVE_UP_MS	850
#define CONTROL_DEADLINE_MS	950
#define CONTROL_POLL_MS		5

static const int		 control_signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGCHLD
};
static volatile sig_atomic_t	 control_received[CONTROL_NUM_SIGNALS];
static volatile sig_atomic_t	 control_status;
static int			 control_quit;

static void	control_handler_(int);
static void	control_deadline_handler_(int);
static void	control_set_deadline_(int);
static void	control_pass_on_(pid_t, int);
static int	control_wait_(pid_t, int);
static long	control_elapsed_ms_(const struct timespec *);
static void	control_end_group_(pid_t);
static int	control_exit_status_(int);
static void	control_log_end_(int);

static void
control_handler_(int sig)
{
	size_t	i;

	for (i = 0; i < CONTROL_NUM_SIGNALS; i++) {
		if (sig == control_signals[i])
			control_received[i] = 1;
	}
}

static void
control_deadline_handler_(int sig)
{
	(void)sig;
	_exit(control_status);
}

static void
control_set_deadline_(int ms)
{
	struct sigaction	act;
	struct itimerval	timer;

	memset(&act, 0, sizeof(act));
	act.sa_handler = control_deadline_handler_;
	(void)sigaction(SIGALRM, &act, NULL);
	memset(&timer, 0, sizeof(timer));
	timer.it_value.tv_usec = ms * 1000;
	(void)setitimer(ITIMER_REAL, &timer, NULL);
}

static void
control_pass_on_(pid_t worker, int fd)
{
	size_t	i;

	for (i = 0; i < CONTROL_NUM_SIGNALS; i++) {
		if (!control_received[i])
			continue;
		control_received[i] = 0;
		switch (control_signals[i]) {
		case SIGCHLD:
			break;
		case SIGTERM:
		case SIGINT:
			control_quit = 1;
			break;
		default:
			worker_send_signal(fd, control_signals[i]);
			(void)kill(worker, control_signals[i]);
			break;
		}
	}
}

static int
control_wait_(pid_t worker, int fd)
{
	sigset_t	none;
	int		status = 0;

	(void)sigemptyset(&none);
	for (;;) {
		control_pass_on_(worker, fd);
		if (control_quit ||
		    worker == waitpid(worker, &status, WNOHANG))
			break;
		(void)sigsuspend(&none);
	}
	if (WIFSIGNALED(status) &&
	    (SIGTERM == WTERMSIG(status) || SIGINT == WTERMSIG(status)))
		control_quit = 1;

	return (status);
}

static long
control_elapsed_ms_(const struct timespec *start)
{
	struct timespec	now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return ((long)(now.tv_sec - start->tv_sec) * 1000 +
	    (now.tv_nsec - start->tv_nsec) / 1000000);
}

static void
control_end_group_(pid_t group)
{
	static const struct timespec	interval = {
		0, CONTROL_POLL_MS * 1000000L
	};
	struct timespec 		start;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	(void)kill(-group, SIGTERM);
	do {
		(void)nanosleep(&interval, NULL);
		while (0 < waitpid(-group, NULL, WNOHANG))
			;
		if (CONTROL_KILL_MS <= control_elapsed_ms_(&start))
			(void)kill(-group, SIGKILL);
	} while (0 == kill(-group, 0) &&
	    CONTROL_GIVE_UP_MS > control_elapsed_ms_(&start));
}

static int
control_exit_status_(int status)
{
	if (control_quit)
		return (0);

	return (WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}

static void
control_log_end_(int status)
{
	if (control_quit) {
		log_notice("INT or TERM signal received");
		log_info("exiting");
	} else if (WIFSIGNALED(status))
		log_error("worker process ended by signal %d",
		    WTERMSIG(status));
}

void
control_init(void)
{
	struct sigaction	act;
	size_t			i;

	control_quit = 0;
	memset(&act, 0, sizeof(act));
	act.sa_flags = SA_RESTART;
	act.sa_handler = control_handler_;
	for (i = 0; i < CONTROL_NUM_SIGNALS; i++)
		(void)sigaction(control_signals[i], &act, NULL);
	act.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &act, NULL);
}

int
control_run(char *argv[], int cfg_fd)
{
	struct process	  worker;
	sigset_t	  all, previous;
	char		 *path, **args;
	int		  signals[2], ret, status;

	path = process_path(argv[0]);
	if (NULL == path) {
		log_error("%s: program file not found; use the full path to start ezstream",
		    argv[0]);
		(void)close(cfg_fd);
		return (1);
	}
	if (0 > worker_pipe(signals)) {
		log_syserr(ERROR, errno, "pipe");
		xfree(path);
		(void)close(cfg_fd);
		return (1);
	}

	args = worker_argv_create(argv, cfg_fd, signals[0]);
	ret = process_start(&worker, path, path, args);
	if (0 > ret)
		log_syserr(ERROR, errno, path);
	worker_argv_destroy(args);
	xfree(path);
	(void)close(cfg_fd);
	(void)close(signals[0]);
	if (0 > ret) {
		(void)close(signals[1]);
		return (1);
	}

	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, &previous);
	status = control_wait_(worker.pid, signals[1]);
	control_status = control_exit_status_(status);
	control_set_deadline_(CONTROL_DEADLINE_MS);
	control_end_group_(worker.pid);
	util_remove_pid_file();
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	process_unwatch(&worker);
	(void)close(signals[1]);

	control_log_end_(status);
	control_set_deadline_(0);

	return (control_status);
}
