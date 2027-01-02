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
#define CONTROL_TICK_MS		50

enum control_end {
	CONTROL_ENDED,
	CONTROL_KILLED,
	CONTROL_LEFT
};

static const int		 control_signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT, SIGCHLD
};
static volatile sig_atomic_t	 control_received[CONTROL_NUM_SIGNALS];
static volatile sig_atomic_t	 control_status;
static volatile sig_atomic_t	 control_ticks;
static pid_t			 control_worker;
static int			 control_quit;
static int			 control_watch_error;

static void	control_handler_(int);
static void	control_deadline_handler_(int);
static void	control_cut_off_handler_(int);
static void	control_start_timer_(void (*)(int), int, int);
static void	control_stop_timer_(void);
static int	control_asked_(void);
static int	control_received_any_(void);
static int	control_ended_as_asked_(int);
static void	control_before_log_(void);
static void	control_after_log_(void);
static void	control_pass_on_(int, int);
static void	control_handle_signals_(int);
static int	control_worker_ended_(int *);
static void	control_log_start_(const struct process *, const char *,
		    char *const []);
static int	control_watcher_lost_(struct process *, const char *);
static int	control_wait_(struct process *, const char *, int);
static long	control_elapsed_ms_(const struct timespec *);
static enum control_end	control_end_group_(pid_t);
static int	control_exit_status_(int);
static void	control_log_end_(int, enum control_end);

static void
control_handler_(int sig)
{
	size_t	i;

	for (i = 0; i < CONTROL_NUM_SIGNALS; i++) {
		if (sig == control_signals[i])
			control_received[i] = 1;
	}
}

static int
control_asked_(void)
{
	size_t	i;

	for (i = 0; i < CONTROL_NUM_SIGNALS; i++) {
		if (control_received[i] && (SIGTERM == control_signals[i] ||
		    SIGINT == control_signals[i]))
			return (1);
	}

	return (0);
}

static int
control_received_any_(void)
{
	size_t	i;

	for (i = 0; i < CONTROL_NUM_SIGNALS; i++) {
		if (control_received[i])
			return (1);
	}

	return (0);
}

static void
control_deadline_handler_(int sig)
{
	(void)sig;
	_exit(control_status);
}

/* TERM and INT may reach the worker first, e.g. from killall(1). */
static int
control_ended_as_asked_(int status)
{
	return (WIFSIGNALED(status) &&
	    (SIGTERM == WTERMSIG(status) || SIGINT == WTERMSIG(status)));
}

/*
 * A log write that blocks while ezstream is streaming must not keep it from
 * ending. Here, only async-signal-safe functions are allowed. The watcher
 * kills what is left as soon as control has ended.
 */
static void
control_cut_off_handler_(int sig)
{
	const int	saved_errno = errno;
	sigset_t	none;
	int		status = 0;

	(void)sig;
	if (0 < control_ticks) {
		control_ticks++;
		return;
	}
	if (!control_asked_() &&
	    control_worker != waitpid(control_worker, &status, WNOHANG)) {
		errno = saved_errno;
		return;
	}

	control_ticks = 1;
	(void)sigemptyset(&none);
	(void)kill(-control_worker, SIGTERM);
	do {
		(void)sigsuspend(&none);
		while (0 < waitpid(-control_worker, NULL, WNOHANG))
			;
	} while (process_group_exists(control_worker) &&
	    CONTROL_KILL_MS / CONTROL_TICK_MS >= control_ticks);
	util_unlink_pid_file();
	_exit(control_asked_() ? 0 : control_exit_status_(status));
}

static void
control_start_timer_(void (*handler)(int), int ms, int interval_ms)
{
	struct sigaction	act;
	struct itimerval	timer;

	memset(&act, 0, sizeof(act));
	act.sa_flags = SA_RESTART;
	act.sa_handler = handler;
	(void)sigaction(SIGALRM, &act, NULL);
	memset(&timer, 0, sizeof(timer));
	timer.it_value.tv_usec = ms * 1000;
	timer.it_interval.tv_usec = interval_ms * 1000;
	(void)setitimer(ITIMER_REAL, &timer, NULL);
}

/* Ignoring a signal discards one that is pending. */
static void
control_stop_timer_(void)
{
	struct itimerval	timer;

	memset(&timer, 0, sizeof(timer));
	(void)setitimer(ITIMER_REAL, &timer, NULL);
	(void)signal(SIGALRM, SIG_IGN);
	(void)signal(SIGALRM, SIG_DFL);
}

static void
control_before_log_(void)
{
	sigset_t	none;

	control_ticks = 0;
	control_start_timer_(control_cut_off_handler_, CONTROL_TICK_MS,
	    CONTROL_TICK_MS);
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
}

static void
control_after_log_(void)
{
	sigset_t	all;

	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, NULL);
	control_stop_timer_();
}

static void
control_pass_on_(int fd, int sig)
{
	if (0 > worker_send_signal(fd, sig) && EAGAIN == errno) {
		control_before_log_();
		log_warning("signal %d lost: the worker process does not respond",
		    sig);
		control_after_log_();
	}
}

static void
control_handle_signals_(int fd)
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
			control_pass_on_(fd, control_signals[i]);
			break;
		}
	}
}

static int
control_worker_ended_(int *status)
{
	int	now;

	if (control_worker != waitpid(control_worker, &now,
	    WNOHANG | WUNTRACED))
		return (0);
	if (!WIFSTOPPED(now)) {
		*status = now;
		return (1);
	}
	control_before_log_();
	log_warning("worker process %ld stopped by signal %d; new programs, HUP, USR1 and USR2 wait until it continues",
	    (long)control_worker, WSTOPSIG(now));
	control_after_log_();

	return (0);
}

static void
control_log_start_(const struct process *worker, const char *path,
    char *const args[])
{
	control_before_log_();
	process_log_watcher(worker, path);
	process_log_start("worker", worker->pid, path, args);
	control_after_log_();
}

static int
control_watcher_lost_(struct process *worker, const char *path)
{
	const pid_t	watcher = worker->watcher;
	int		ret;

	ret = process_rewatch(worker, path);
	if (0 > ret) {
		control_watch_error = errno;
		return (1);
	}
	if (0 < ret) {
		control_before_log_();
		log_warning("watcher process %ld ended or stopped; started a new one",
		    (long)watcher);
		process_log_watcher(worker, path);
		control_after_log_();
	}

	return (0);
}

static int
control_wait_(struct process *worker, const char *path, int fd)
{
	sigset_t	none;
	int		status = 0;

	(void)sigemptyset(&none);
	for (;;) {
		control_handle_signals_(fd);
		if (control_quit ||
		    control_worker_ended_(&status) ||
		    control_watcher_lost_(worker, path))
			break;
		if (!control_received_any_())
			(void)sigsuspend(&none);
	}
	if (control_ended_as_asked_(status))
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

static enum control_end
control_end_group_(pid_t group)
{
	static const struct timespec	interval = {
		0, CONTROL_POLL_MS * 1000000L
	};
	struct timespec 		start;
	enum control_end		end = CONTROL_ENDED;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	(void)kill(-group, SIGTERM);
	do {
		(void)nanosleep(&interval, NULL);
		while (0 < waitpid(-group, NULL, WNOHANG))
			;
		if (CONTROL_KILL_MS <= control_elapsed_ms_(&start) &&
		    0 == kill(-group, SIGKILL))
			end = CONTROL_KILLED;
		if (!process_group_exists(group))
			return (end);
	} while (CONTROL_GIVE_UP_MS > control_elapsed_ms_(&start));

	return (CONTROL_LEFT);
}

static int
control_exit_status_(int status)
{
	if (control_quit || control_ended_as_asked_(status))
		return (0);
	if (0 != control_watch_error)
		return (1);

	return (WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}

static void
control_log_end_(int status, enum control_end end)
{
	if (control_quit)
		log_notice("INT or TERM signal received");
	else if (0 != control_watch_error)
		log_syserr(ERROR, control_watch_error,
		    "cannot start a new watcher process");
	else if (WIFSIGNALED(status))
		log_error("worker process ended by signal %d",
		    WTERMSIG(status));

	if (CONTROL_KILLED == end)
		log_warning("some processes did not end on SIGTERM and were killed");
	if (CONTROL_LEFT == end)
		log_error("some processes may still be running");
	if (control_quit)
		log_info("exiting");
}

void
control_init(void)
{
	struct sigaction	act;
	size_t			i;

	control_quit = 0;
	control_watch_error = 0;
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
	enum control_end  end;
	sigset_t	  all, previous;
	char		 *path, **args;
	int		  signals[2], null, ret, status;

	path = process_path(argv[0]);
	if (NULL == path) {
		log_error("%s: program file not found; use the full path to start ezstream",
		    argv[0]);
		(void)close(cfg_fd);
		return (1);
	}
	null = util_open_null();
	if (0 > null) {
		log_syserr(ERROR, errno, "/dev/null");
		xfree(path);
		(void)close(cfg_fd);
		return (1);
	}
	if (0 > worker_pipe(signals)) {
		log_syserr(ERROR, errno, "pipe");
		(void)close(null);
		xfree(path);
		(void)close(cfg_fd);
		return (1);
	}

	args = worker_argv_create(argv, path, cfg_fd, signals[0]);
	ret = process_start(&worker, path, path, args);
	if (0 > ret)
		log_syserr(ERROR, errno, path);
	(void)dup2(null, STDIN_FILENO);
	(void)close(null);
	(void)close(cfg_fd);
	(void)close(signals[0]);
	if (0 > ret) {
		worker_argv_destroy(args);
		xfree(path);
		(void)close(signals[1]);
		return (1);
	}
	control_worker = worker.pid;

	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, &previous);
	control_log_start_(&worker, path, args);
	worker_argv_destroy(args);
	status = control_wait_(&worker, path, signals[1]);
	control_status = control_exit_status_(status);
	control_start_timer_(control_deadline_handler_, CONTROL_DEADLINE_MS, 0);
	end = control_end_group_(worker.pid);
	if (CONTROL_LEFT == end)
		control_status = 1;
	util_remove_pid_file();
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	process_unwatch(&worker);
	xfree(path);
	(void)close(signals[1]);

	control_log_end_(status, end);
	control_stop_timer_();

	return (control_status);
}
