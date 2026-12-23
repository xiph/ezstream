#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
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

#include "cfg.h"
#include "cfg_msg.h"
#include "child.h"
#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "playlist.h"
#include "process.h"
#include "process_private.h"
#include "streamer.h"
#include "streamer_private.h"
#include "worker.h"
#include "xalloc.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define STREAM_LIMIT_S	50
#define NUM_FDS 	64
#define LOG		BUILDDIR "/check_streamer-messages"
#define ROLE_ENV	"CHECK_STREAMER_ROLE"
#define STREAM_ENV	"CHECK_STREAMER_STREAM"
#define READY_ENV	"CHECK_STREAMER_READY"
#define TRACK		BUILDDIR "/check_streamer-track.txt"
#define MARKER		BUILDDIR "/check_streamer-marker"
#define NOISE		BUILDDIR "/check_streamer-noise"
#define METADATA	BUILDDIR "/check_streamer-meta.sh"
#define PLAYLIST	BUILDDIR "/check_streamer-list.sh"
#define PIDS		BUILDDIR "/check_streamer-pids"
#define LINGERS 	"cat; exec >&-; echo $$ >>" PIDS "; exec sleep 60"
#define LET_GO		"intake: 4: program still running after its track:" \
			    " cat '" TRACK "' | " LINGERS "\n"
#define RUNNING 	"intake: 6: running command: cat '" TRACK "' | "
#define INVALID 	"worker: 3: intake process sent an invalid message\n"

Suite * streamer_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	signals_(void);
static int	stream_stand_in_(const char *, struct imsgbuf *);
static void	report_settings_(void);
static mdata_t	metadata_(const char *, size_t);
static int	track_(const char *, size_t);
static int	report_answer_(char *, int);
static int	ask_metadata_(enum mdata_request);
static int	ask_playlist_(void);
static void	expect_line_(enum streamer_msg, const char *, int, int, char);
static int	queries_(void);
static int	queries_meanwhile_(void);
static void	wait_for_message_(void);
static int	clock_fake_(clockid_t, struct timespec *);
static int	poll_fake_(struct pollfd *, nfds_t, int);
static int	poll_nothing_(struct pollfd *, nfds_t, int);
static pid_t	lingering_(int);
static void	end_lingering_(int);
static int	let_go_(void);
static int	patience_(void);
static void	request_(const char *);
static int	stand_in_(int, char *[]);
static int	open_fds_(void);
static int	run_(const char *);
static void	expect_logged_(const char *);
static void	expect_end_(const char *, int, const char *);
static void	start_alone_(struct child *, const char *, const char *);
static void	configure_(const char *);
static pid_t	fork_once_(void);
static int	socketpair_twice_(int, int, int, int [2]);
static void	stream_does_(const char *);
static void	write_program_(const char *, const char *, mode_t);
static void	configure_queries_(const char *);
static void	answer_(const char *, int, const char *);

static const int	signals[] = { SIGHUP, SIGUSR1, SIGUSR2 };
static struct sigaction	saved_actions[3], saved_sigpipe;
static const char	*role = "worker";
static char		*self;
static char		**worker_args;
static int		control[2];
static struct process_libc	saved_process;
static int		num_forks;
static int		num_channels;
static int		num_clocks;
static char		timeouts[64];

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

/* The worker must not end of them, and has nothing to pass on. */
static int
signals_(void)
{
	size_t	i;

	for (i = 0; i < 3; i++) {
		(void)kill(getppid(), signals[i]);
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
	    FD_CLOEXEC != fcntl(worker_signals_fd(), F_GETFD) ? "no signals" :
	    "signals");
}

static mdata_t
metadata_(const char *filename, size_t title_len)
{
	const char	*strings[6] = { NULL };
	char		*data, *title;
	size_t		 len;
	mdata_t 	 md;

	title = xcalloc(title_len + 1, 1);
	memset(title, 't', title_len);
	strings[0] = filename;
	strings[4] = title;
	data = hooks_pack(&len, -1, strings);
	md = mdata_unpack(data, len);
	free(data);
	xfree(title);

	return (md);
}

static int
track_(const char *filename, size_t title_len)
{
	mdata_t 	 md = metadata_(filename, title_len);
	FILE		*file;
	char		 text[256];
	size_t		 len;
	int		 output, closed;

	/* The worker must not take either signal for the end of a program. */
	(void)kill(getppid(), SIGCHLD);
	output = streamer_reencode(md);
	mdata_destroy(&md);
	if (0 > output)
		return (-1);
	closed = FD_CLOEXEC == fcntl(output, F_GETFD);
	file = fdopen(output, "r");
	if (NULL == file)
		return (-1);
	len = fread(text, 1, sizeof(text) - 1, file);
	text[len] = '\0';
	(void)kill(getppid(), SIGCHLD);
	(void)fclose(file);
	streamer_reencode_end();
	log_error("%s, %s, %s", text, closed ? "closed" : "open",
	    0 == access(MARKER, F_OK) ? "ended" : "running");
	(void)unlink(MARKER);

	return (0);
}

/* Shows the end of the line that the program has written as '|'. */
static int
report_answer_(char *line, int status)
{
	size_t	i;

	if (NULL == line)
		return (-2);
	for (i = 0; '\0' != line[i]; i++) {
		if ('\n' == line[i])
			line[i] = '|';
	}
	if (64 > i)
		log_error("%s, %d", line, WEXITSTATUS(status));
	else
		log_error("%lu characters, %c", (unsigned long)i, line[i - 1]);
	xfree(line);

	return (WEXITSTATUS(status));
}

static int
ask_metadata_(enum mdata_request request)
{
	int	status = -1;
	char	*line = streamer_metadata("meta", request, &status);

	return (report_answer_(line, status));
}

static int
ask_playlist_(void)
{
	int	status = -1;
	char	*line = streamer_playlist("pick", &status);

	return (report_answer_(line, status));
}

static int
queries_(void)
{
	(void)ask_metadata_(MDATA_ARTIST);
	(void)ask_metadata_(MDATA_ALBUM);
	(void)ask_metadata_(MDATA_TITLE);
	(void)ask_metadata_(MDATA_SONGINFO);
	(void)ask_playlist_();

	return (0);
}

static void
wait_for_message_(void)
{
	struct pollfd	fds;

	fds.fd = PROCESS_PARENT_CHANNEL;
	fds.events = POLLIN;
	(void)poll(&fds, 1, -1);
}

/* A track may end before a query, during one, or after it. */
static int
queries_meanwhile_(void)
{
	mdata_t 	 md = metadata_(TRACK, 0);
	int		 track, i;

	for (i = 0; i < 3; i++) {
		track = streamer_reencode(md);
		if (0 > track)
			return (7);
		if (0 == i)
			wait_for_message_();
		(void)ask_metadata_(MDATA_ARTIST);
		if (1 == i)
			(void)ask_playlist_();
		(void)close(track);
		streamer_reencode_end();
	}
	mdata_destroy(&md);

	return (0);
}

/* 0, 0, 1.5 and 2.5 seconds after the start. */
static int
clock_fake_(clockid_t id, struct timespec *now)
{
	static const long	ms[] = { 0, 0, 1500, 2500 };

	if (CLOCK_MONOTONIC != id)
		return (-1);
	now->tv_sec = 100 + ms[num_clocks] / 1000;
	now->tv_nsec = ms[num_clocks++] % 1000 * 1000000L;

	return (0);
}

static int
poll_fake_(struct pollfd *fds, nfds_t num, int timeout)
{
	const size_t	len = strlen(timeouts);

	(void)snprintf(&timeouts[len], sizeof(timeouts) - len, " %d", timeout);
	if (PROCESS_PARENT_CHANNEL != fds->fd || POLLIN != fds->events ||
	    1 != num || 0 == timeout)
		return (0);
	errno = EINTR;

	return (-1);
}

static int
poll_nothing_(struct pollfd *fds, nfds_t num, int timeout)
{
	(void)fds;
	(void)num;
	(void)timeout;

	return (0);
}

/* The process ID of a program that LINGERS, counted from 0. */
static pid_t
lingering_(int number)
{
	FILE	*file;
	long	 pid;
	int	 i;

	for (;;) {
		pid = 0;
		file = fopen(PIDS, "r");
		for (i = 0; NULL != file && i <= number; i++) {
			if (1 != fscanf(file, "%ld\n", &pid))
				pid = 0;
		}
		if (NULL != file)
			(void)fclose(file);
		if (0 < pid)
			return ((pid_t)pid);
	}
}

/* Returns once the worker has collected it. */
static void
end_lingering_(int number)
{
	const pid_t	pid = lingering_(number);

	(void)kill(pid, SIGKILL);
	while (0 == kill(pid, 0))
		;
}

/* The first three don't end in time, and later not in order. */
static int
let_go_(void)
{
	mdata_t 	 md = metadata_(TRACK, 0);
	int		 output;

	streamer_libc.poll = poll_nothing_;
	(void)track_(TRACK, 0);
	(void)track_(TRACK, 0);
	(void)track_(TRACK, 0);
	output = streamer_reencode(md);
	mdata_destroy(&md);
	if (0 > output)
		return (7);
	end_lingering_(1);
	end_lingering_(2);
	end_lingering_(0);
	streamer_libc.poll = poll;
	(void)kill(lingering_(3), SIGKILL);
	(void)close(output);
	streamer_reencode_end();
	/* The last number may be that of another one, which nobody waits for. */
	end_lingering_(3);

	return (0);
}

static int
patience_(void)
{
	streamer_libc.clock_gettime = clock_fake_;
	streamer_libc.poll = poll_fake_;
	(void)track_(TRACK, 0);
	log_error("timeouts%s", timeouts);
	end_lingering_(0);

	return (0);
}

/* What the intake process should never ask for. */
static void
request_(const char *what)
{
	const char	*strings[6] = { NULL };
	char		*valid;
	size_t		 len;
	struct imsgbuf	 channel;
	uint32_t	 type = STREAMER_REENCODE, id = 0;
	int		 i, num = NULL != strstr(what, "twice") ? 2 : 1;
	char		 noise[64];
	ssize_t 	 n;

	if (0 == strcmp(what, "noise")) {
		memset(noise, 'x', sizeof(noise));
		n = write(PROCESS_PARENT_CHANNEL, noise, sizeof(noise));
		(void)n;
		return;
	}

	if (0 != strcmp(what, "nameless"))
		strings[0] = TRACK;
	valid = hooks_pack(&len, -1, strings);

	(void)imsgbuf_init(&channel, PROCESS_PARENT_CHANNEL);
	if (0 == strncmp(what, "metadata", 8))
		type = STREAMER_METADATA;
	if (0 == strcmp(what, "metadata unknown"))
		id = MDATA_SONGINFO + 1;
	if (0 == strcmp(what, "playlist"))
		type = STREAMER_PLAYLIST;
	for (i = 0; i < num; i++) {
		if (0 == strcmp(what, "type"))
			(void)imsg_compose(&channel, STREAMER_ENDED, 0, 0, -1,
			    valid, len);
		else if (0 == strcmp(what, "empty"))
			(void)imsg_compose(&channel, STREAMER_REENCODE, 0, 0,
			    -1, NULL, 0);
		else
			(void)imsg_compose(&channel, type, id, 0,
			    -1, valid, len -
			    (0 == strcmp(what, "damaged") ? 2 : 0));
	}
	free(valid);
	(void)imsgbuf_flush(&channel);
}

/* Waits for the end of the intake process, unless it has something to do. */
static int
stream_stand_in_(const char *what, struct imsgbuf *peer)
{
	struct imsg	msg;
	int		descriptor = 0;

	if (0 == strncmp(what, "raise ", 6))
		(void)raise(atoi(&what[6]));
	if (0 == strncmp(what, "exit ", 5))
		return (atoi(&what[5]));
	if (0 == strcmp(what, "noise") || 0 == strncmp(what, "request ", 8))
		request_(0 == strcmp(what, "noise") ? what : &what[8]);
	while (1 == imsgbuf_read(peer)) {
		while (1 == imsgbuf_get(peer, &msg)) {
			descriptor = 0 <= imsg_get_fd(&msg);
			imsg_free(&msg);
		}
	}
	if (0 == strcmp(what, "settings")) {
		report_settings_();
		log_error("%s descriptor", descriptor ? "a" : "no");
		return (3);
	}
	if (0 == strcmp(what, "outlives a program")) {
		while (0 != access(MARKER, F_OK))
			(void)poll(NULL, 0, 1);
		(void)poll(NULL, 0, 50);
	}

	return (0);
}

/* The suite's own program is the intake process, or the stream process. */
static int
stand_in_(int argc, char *argv[])
{
	const enum streamer_role requested = streamer_requested(argc, argv);
	const char		*what = getenv(ROLE_ENV);
	char			 old[] = "0.0";
	static struct imsgbuf	 peer;
	mdata_t 		 md;
	ssize_t 		 n;
	int			 ret;

	role = STREAMER_STREAM == requested ? "stream" : "intake";
	log_libc.vsyslog = report_log_;
	(void)alarm(STREAM_LIMIT_S);
	if (STREAMER_NONE == requested)
		return (100);
	if (STREAMER_STREAM == requested)
		what = getenv(STREAM_ENV);

	if (0 == strcmp(what, "raise early"))
		(void)raise(SIGKILL);
	if (0 == strcmp(what, "old"))
		argv[2] = old;
	ret = streamer_init(argv, &peer);
	if (0 != ret)
		return (-1 == ret ? 5 : 6);
	if (STREAMER_STREAM == requested)
		return (stream_stand_in_(what, &peer));
	if (0 == strcmp(what, "settings")) {
		report_settings_();
		child_send(&peer, 1, 0, dup(STDIN_FILENO), NULL, 0);
		return (0);
	}
	if (0 == strcmp(what, "signals"))
		return (signals_());
	if (0 == strncmp(what, "exit ", 5))
		return (atoi(&what[5]));
	if (0 == strcmp(what, "wait"))
		return (stream_stand_in_("", &peer));
	log_set_verbosity(cfg_get_program_verbosity());
	if (0 == strcmp(what, "tracks"))
		return (0 == track_(TRACK, 0) && 0 == track_(TRACK, 0) ? 0 :
		    7);
	if (0 == strcmp(what, "refused"))
		return (-1 == track_("a.unknown", 0) && -1 == track_("b", 0) &&
		    0 == track_(TRACK, 0) ? 0 : 1);
	if (0 == strcmp(what, "failed"))
		return (-1 == track_(TRACK, 0) ? 0 : 1);
	if (0 == strcmp(what, "long"))
		return (-1 == track_(TRACK, STREAMER_MSG_MAX) &&
		    0 == track_(TRACK, STREAMER_MSG_MAX - strlen(TRACK) - 8 -
		    sizeof(int)) ?
		    0 : 1);
	if (0 == strcmp(what, "let go"))
		return (let_go_());
	if (0 == strcmp(what, "patience"))
		return (patience_());
	if (0 == strcmp(what, "query"))
		return (ask_metadata_(MDATA_ARTIST));
	if (0 == strcmp(what, "pick"))
		return (ask_playlist_());
	if (0 == strcmp(what, "queries"))
		return (queries_());
	if (0 == strcmp(what, "queries meanwhile"))
		return (queries_meanwhile_());
	if (0 == strcmp(what, "queries refused"))
		return (-2 == ask_metadata_(MDATA_ARTIST) &&
		    -2 == ask_playlist_() ? 0 : 7);
	if (0 == strncmp(what, "request ", 8))
		request_(&what[8]);
	if (0 == strncmp(what, "raise ", 6))
		(void)raise(atoi(&what[6]));
	if (0 == strcmp(what, "ready")) {
		n = write(atoi(getenv(READY_ENV)), "r", 1);
		(void)n;
	}
	if (0 == strcmp(what, "noise"))
		request_(what);
	if (0 == strcmp(what, "leaves a program")) {
		md = metadata_(TRACK, 0);
		ret = streamer_reencode(md);
		mdata_destroy(&md);
		return (0 > ret ? 7 : 0);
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

static void
stream_does_(const char *what)
{
	ck_assert_int_eq(setenv(STREAM_ENV, what, 1), 0);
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
	ck_assert_int_eq(sigaction(SIGCHLD, NULL, &act), 0);
	ck_assert(SIG_DFL == act.sa_handler);

	return (ret);
}

static void
expect_logged_(const char *expected)
{
	char	 text[4096];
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

START_TEST(test_streamer_requested)
{
	char	 name[] = "ezstream", intake[] = "-I", stream[] = "-S";
	char	 other[] = "-c", text[] = "text";
	char	*argv[6];

	argv[0] = name;
	argv[1] = intake;
	argv[2] = argv[3] = argv[4] = text;
	argv[5] = NULL;
	ck_assert_int_eq((int)streamer_requested(4, argv), STREAMER_INTAKE);
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(5, argv), STREAMER_NONE);
	argv[1] = stream;
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_STREAM);
	ck_assert_int_eq((int)streamer_requested(4, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(1, argv), STREAMER_NONE);
	argv[1] = other;
	ck_assert_int_eq((int)streamer_requested(4, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_NONE);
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

	stream_does_("settings");
	expect_end_("settings", 3, "intake: 3: host, 2, input, signals\n"
	    "stream: 3: host, 2, , no signals\nstream: 3: a descriptor\n");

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
	expect_end_("signals", 0, "");
}
END_TEST

START_TEST(test_streamer_dies)
{
	const char	expected[] =
			    "worker: 3: intake process ended by signal 9\n";
	const char	streams[] =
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

	stream_does_("raise 9");
	expect_end_("wait", 1, streams);
	stream_does_("raise early");
	expect_end_("wait", 1, streams);
}
END_TEST

/* The first status that isn't 0 counts, and nobody waits for the other. */
START_TEST(test_streamer_status)
{
	expect_end_("exit 0", 0, "");
	expect_end_("exit 4", 4, "");
	stream_does_("exit 5");
	expect_end_("wait", 5, "");
	expect_end_("", 5, "");
	stream_does_("exit 0");
	expect_end_("wait", 0, "");
}
END_TEST

/* A program ends when the intake process, which started it, has gone. */
START_TEST(test_streamer_outlives_program)
{
	configure_("cat; exec >&-; sleep 0.1; echo >" MARKER);
	(void)unlink(MARKER);
	stream_does_("outlives a program");
	ck_assert_int_eq(setenv(ROLE_ENV, "leaves a program", 1), 0);
	(void)unlink(LOG);
	(void)fflush(NULL);
	ck_assert_int_eq(streamer_run(self), 0);
	ck_assert_int_gt(waitpid(-1, NULL, 0), 0);
	expect_logged_(RUNNING "cat; exec >&-; sleep 0.1; echo >" MARKER
	    "\n");
	ck_assert_int_eq(unlink(MARKER), 0);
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
	expect_end_("noise", 1, INVALID);
	stream_does_("noise");
	expect_end_("wait", 1,
	    "worker: 3: stream process sent an invalid message\n");
	configure_("cat");
	stream_does_("request valid");
	expect_end_("wait", 1,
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

static pid_t
fork_once_(void)
{
	if (0 == num_forks--)
		errno = EAGAIN;
	else if (0 <= num_forks)
		return (fork());

	return (-1);
}

/* Fails after one channel for each process. */
static int
socketpair_twice_(int domain, int type, int protocol, int pair[2])
{
	if (0 < num_channels--)
		return (socketpair(domain, type, protocol, pair));
	errno = EMFILE;

	return (-1);
}

START_TEST(test_streamer_start_fails)
{
	char	expected[256];

	(void)unlink(LOG);
	ck_assert_int_eq(streamer_run(BUILDDIR "/check_streamer-missing"), 1);
	ck_assert_int_eq(fcntl(worker_signals_fd(), F_GETFD), FD_CLOEXEC);
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the intake process: %s\n",
	    strerror(ENOENT));
	expect_logged_(expected);

	process_libc.fork = fork_once_;
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the stream process: %s\n",
	    strerror(EAGAIN));
	expect_end_("", 1, expected);
	process_libc.fork = saved_process.fork;

	process_libc.socketpair = socketpair_twice_;
	num_channels = 2;
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: socketpair: %s\n", strerror(EMFILE));
	expect_end_("", 1, expected);
}
END_TEST

/* As the worker starts the intake process, but the test is its worker. */
static void
start_alone_(struct child *c, const char *what, const char *fd)
{
	ck_assert_int_eq(fcntl(control[0], F_SETFD, 0), 0);
	ck_assert_int_eq(setenv(ROLE_ENV, what, 1), 0);
	(void)unlink(LOG);
	(void)fflush(NULL);
	ck_assert_int_eq(child_start(c, self, "intake", "-I", fd,
	    STDIN_FILENO), 0);
	imsgbuf_allow_fdpass(&c->channel);
}

START_TEST(test_streamer_init_fails)
{
	const char	unread[] = "intake: 3: cannot read the settings\n";
	struct child	c;

	expect_end_("old", 5, "intake: 3: this is ezstream " PACKAGE_VERSION
	    ", but ezstream 0.0 started it; start ezstream again\n");

	start_alone_(&c, "", "0");
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_("intake: 3: -I: only ezstream itself uses this"
	    " option\n");

	start_alone_(&c, "", worker_args[5]);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);

	start_alone_(&c, "", worker_args[5]);
	ck_assert_int_eq(imsg_compose(&c.channel, UINT16_MAX, 0, 0, -1, NULL,
	    0), 1);
	ck_assert_int_eq(imsgbuf_flush(&c.channel), 0);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);

	/* Nobody to talk to. */
	start_alone_(&c, "", worker_args[5]);
	cfg_msg_compose(&c.channel);
	ck_assert_int_eq(imsgbuf_flush(&c.channel), 0);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);

	start_alone_(&c, "", worker_args[5]);
	cfg_msg_compose(&c.channel);
	child_send(&c.channel, STREAMER_PEER, 0, -1, NULL, 0);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);

	start_alone_(&c, "", worker_args[5]);
	cfg_msg_compose(&c.channel);
	child_send(&c.channel, STREAMER_STARTED, 0, dup(STDIN_FILENO), NULL,
	    0);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);
}
END_TEST

static void
configure_(const char *encoder)
{
	cfg_decoder_t	d = cfg_decoder_list_get(cfg_get_decoders(), "D");
	cfg_encoder_t	e = cfg_encoder_list_get(cfg_get_encoders(), "E");
	cfg_stream_t	s = cfg_stream_list_get(cfg_get_streams(),
			    CFG_DEFAULT);
	FILE		*file = fopen(TRACK, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fputs("content", file), 0);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert_int_eq(cfg_decoder_set_program(d, cfg_get_decoders(),
	    "cat @T@", NULL), 0);
	ck_assert_int_eq(cfg_decoder_add_match(d, cfg_get_decoders(), ".txt",
	    NULL), 0);
	ck_assert_int_eq(cfg_encoder_set_program(e, cfg_get_encoders(),
	    encoder, NULL), 0);
	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(), "E",
	    NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
}

START_TEST(test_streamer_reencode)
{
	configure_("cat");
	expect_end_("tracks", 0,
	    RUNNING "cat\nintake: 3: content, closed, running\n"
	    RUNNING "cat\nintake: 3: content, closed, running\n");

	configure_("cat; exec >&-; sleep 0.2; echo >" MARKER);
	expect_end_("tracks", 0,
	    RUNNING "cat; exec >&-; sleep 0.2; echo >" MARKER
	    "\nintake: 3: content, closed, ended\n"
	    RUNNING "cat; exec >&-; sleep 0.2; echo >" MARKER
	    "\nintake: 3: content, closed, ended\n");
}
END_TEST

/* The worker sleeps while it has nothing to do. */
START_TEST(test_streamer_sleeps)
{
	clock_t start;

	configure_("cat; exec >&-; sleep 0.5");
	start = clock();
	ck_assert_int_eq(run_("tracks"), 0);
	ck_assert_int_lt((int)((clock() - start) * 1000 / CLOCKS_PER_SEC),
	    250);
}
END_TEST

START_TEST(test_streamer_reencode_let_go)
{
	configure_(LINGERS);
	(void)unlink(PIDS);
	expect_end_("let go", 0,
	    RUNNING LINGERS "\n" LET_GO "intake: 3: content, closed,"
	    " running\n"
	    RUNNING LINGERS "\n" LET_GO "intake: 3: content, closed,"
	    " running\n"
	    RUNNING LINGERS "\n" LET_GO "intake: 3: content, closed,"
	    " running\n"
	    RUNNING LINGERS "\n");
}
END_TEST

START_TEST(test_streamer_reencode_patience)
{
	configure_(LINGERS);
	(void)unlink(PIDS);
	expect_end_("patience", 0,
	    RUNNING LINGERS "\n" LET_GO "intake: 3: content, closed,"
	    " running\n"
	    "intake: 3: timeouts 2000 500 0\n");
}
END_TEST

/* Programs end when nobody reads their output any more, as after a skip. */
START_TEST(test_streamer_reencode_skipped)
{
	configure_("cat; cat /dev/zero");
	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	expect_end_("tracks", 0,
	    RUNNING "cat; cat /dev/zero\nintake: 3: content, closed,"
	    " running\n"
	    RUNNING "cat; cat /dev/zero\nintake: 3: content, closed,"
	    " running\n");
}
END_TEST

START_TEST(test_streamer_reencode_refused)
{
	configure_("cat");
	expect_end_("refused", 0,
	    "worker: 3: cannot decode: a.unknown: unsupported file extension"
	    " .unknown\n"
	    "worker: 3: b: cannot determine file type\n"
	    RUNNING "cat\nintake: 3: content, closed, running\n");
}
END_TEST

static void
write_program_(const char *path, const char *script, mode_t mode)
{
	FILE	*file;

	(void)unlink(path);
	file = fopen(path, "w");
	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fprintf(file, "#!/bin/sh\n%s\n", script), 0);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert_int_eq(chmod(path, mode), 0);
}

static void
configure_queries_(const char *script)
{
	cfg_intake_t	i = cfg_intake_list_get(cfg_get_intakes(),
			    CFG_DEFAULT);

	configure_("cat");
	write_program_(METADATA, script, 0700);
	write_program_(PLAYLIST, "echo next", 0700);
	ck_assert_int_eq(cfg_set_metadata_program(METADATA, NULL), 0);
	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "program",
	    NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(i, cfg_get_intakes(),
	    PLAYLIST, NULL), 0);
}

START_TEST(test_streamer_queries)
{
	cfg_stream_t	 s;
	cfg_intake_t	 i;
	char		 expected[PATH_MAX + 128];
	char		*real;

	configure_queries_("echo \"<$1>\"");
	ck_assert_int_eq(cfg_set_program_verbosity(3, NULL), 0);
	real = realpath(METADATA, NULL);
	(void)snprintf(expected, sizeof(expected),
	    "intake: 7: running command: '%s' artist\n"
	    "intake: 3: <artist>|, 0\n", real);
	free(real);
	expect_end_("query", 0, expected);
	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
	expect_end_("queries", 0,
	    "intake: 3: <artist>|, 0\nintake: 3: <album>|, 0\n"
	    "intake: 3: <title>|, 0\nintake: 3: <>|, 0\n"
	    "intake: 3: next|, 0\n");

	configure_queries_("echo text; exit 3");
	s = cfg_stream_list_find(cfg_get_streams(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_stream_set_intake(s, cfg_get_streams(), "I",
	    NULL), 0);
	i = cfg_intake_list_get(cfg_get_intakes(), "I");
	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "program",
	    NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(i, cfg_get_intakes(),
	    METADATA, NULL), 0);
	expect_end_("queries", 0,
	    "intake: 3: text|, 3\nintake: 3: text|, 3\n"
	    "intake: 3: text|, 3\nintake: 3: text|, 3\n"
	    "intake: 3: text|, 3\n");
}
END_TEST

/* Of a program that nobody listens to any more once the line is long enough. */
static void
expect_line_(enum streamer_msg type, const char *start, int num_digits,
    int num_read, char last)
{
	char	script[128], expected[128];

	(void)snprintf(script, sizeof(script),
	    "(%sprintf '%%0%dd\\n' 0) 2>/dev/null; exit 0", start, num_digits);
	configure_queries_("exit 0");
	write_program_(STREAMER_METADATA == type ? METADATA : PLAYLIST,
	    script, 0700);
	(void)snprintf(expected, sizeof(expected),
	    "intake: 3: %d characters, %c\n", num_read, last);
	expect_end_(STREAMER_METADATA == type ? "query" : "pick", 0, expected);
}

/* The program need not have ended when its first line is there. */
START_TEST(test_streamer_query_lines)
{
	configure_queries_("printf 'a '; sleep 0.1; printf 'b\\nc\\n'");
	expect_end_("query", 0, "intake: 3: a b|, 0\n");
	configure_queries_("echo text; cat /dev/zero 2>/dev/null; exit 0");
	expect_end_("query", 0, "intake: 3: text|, 0\n");
	configure_queries_("printf text");
	expect_end_("query", 0, "intake: 3: text, 0\n");
	configure_queries_("exit 0");
	expect_end_("query", 0, "intake: 3: , 0\n");

	expect_line_(STREAMER_METADATA, "", MDATA_LINE_SIZE - 2,
	    MDATA_LINE_SIZE - 1, '|');
	expect_line_(STREAMER_METADATA, "", MDATA_LINE_SIZE - 1,
	    MDATA_LINE_SIZE - 1, '0');
	expect_line_(STREAMER_METADATA, "printf 'a '; sleep 0.1; ",
	    2 * MDATA_LINE_SIZE, MDATA_LINE_SIZE - 1, '0');
	expect_line_(STREAMER_PLAYLIST, "", PLAYLIST_LINE_SIZE - 1,
	    PLAYLIST_LINE_SIZE - 1, '0');
}
END_TEST

START_TEST(test_streamer_queries_meanwhile)
{
	configure_queries_("echo text; exec >&-; sleep 0.2");
	expect_end_("queries meanwhile", 0,
	    RUNNING "cat\nintake: 3: text|, 0\n"
	    RUNNING "cat\nintake: 3: text|, 0\nintake: 3: next|, 0\n"
	    RUNNING "cat\nintake: 3: text|, 0\n");
}
END_TEST

START_TEST(test_streamer_queries_refused)
{
	char	expected[PATH_MAX * 2 + 128];
	char	*real[2];

	configure_queries_("echo text");
	write_program_(METADATA, "echo text", 0777);
	write_program_(PLAYLIST, "echo text", 0600);
	real[0] = realpath(METADATA, NULL);
	real[1] = realpath(PLAYLIST, NULL);
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: %s: world writeable\n"
	    "worker: 3: %s: not an executable program\n", real[0], real[1]);
	free(real[0]);
	free(real[1]);
	expect_end_("queries refused", 0, expected);
}
END_TEST

START_TEST(test_streamer_reencode_fails)
{
	char	expected[512];

	configure_("cat");
	process_libc.fork = fork_once_;
	num_forks = 2;
	(void)snprintf(expected, sizeof(expected), RUNNING "cat\n"
	    "intake: 3: execution error: cat '" TRACK "' | cat: %s\n",
	    strerror(EAGAIN));
	expect_end_("failed", 0, expected);
}
END_TEST

START_TEST(test_streamer_reencode_long_metadata)
{
	configure_("cat");
	expect_end_("long", 0, "intake: 3: cannot reencode: " TRACK
	    ": metadata longer than 1048576 bytes\n"
	    RUNNING "cat\nintake: 3: content, closed, running\n");
}
END_TEST

START_TEST(test_streamer_reencode_quiet)
{
	struct stat	st;
	int		quiet, file, saved, ret[2];
	off_t		size[2];

	configure_("cat; echo noise >&2");
	for (quiet = 0; quiet < 2; quiet++) {
		ck_assert_int_eq(cfg_set_program_quiet_stderr(quiet, NULL), 0);
		file = open(NOISE, O_CREAT | O_TRUNC | O_WRONLY, 0600);
		ck_assert_int_ge(file, 0);
		saved = dup(STDERR_FILENO);
		(void)dup2(file, STDERR_FILENO);
		ret[quiet] = run_("tracks");
		(void)dup2(saved, STDERR_FILENO);
		ck_assert_int_eq(close(saved), 0);
		ck_assert_int_eq(fstat(file, &st), 0);
		size[quiet] = st.st_size;
		ck_assert_int_eq(close(file), 0);
	}
	ck_assert_int_eq(ret[0], 0);
	ck_assert_int_eq(ret[1], 0);
	ck_assert_int_eq((int)size[0], 2 * 6);
	ck_assert_int_eq((int)size[1], 0);
}
END_TEST

START_TEST(test_streamer_requests_invalid)
{
	cfg_stream_t	s;
	cfg_intake_t	i;

	configure_queries_("sleep 60");
	expect_end_("request metadata unknown", 1, INVALID);
	i = cfg_intake_list_find(cfg_get_intakes(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "file",
	    NULL), 0);
	expect_end_("request playlist", 1, INVALID);
	ck_assert_int_eq(cfg_init(), 0);
	expect_end_("request metadata", 1, INVALID);
	expect_end_("request playlist", 1, INVALID);
	(void)cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);
	expect_end_("request playlist", 1, INVALID);
	i = cfg_intake_list_get(cfg_get_intakes(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "program",
	    NULL), 0);
	expect_end_("request playlist", 1, INVALID);

	configure_("sleep 60");
	expect_end_("request type", 1, INVALID);
	expect_end_("request empty", 1, INVALID);
	expect_end_("request damaged", 1, INVALID);
	expect_end_("request nameless", 1, INVALID);

	s = cfg_stream_list_find(cfg_get_streams(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(),
	    "missing", NULL), 0);
	expect_end_("request valid", 1, INVALID);
	ck_assert_int_eq(cfg_init(), 0);
	expect_end_("request valid", 1, INVALID);
	(void)cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);
	expect_end_("request valid", 1, INVALID);
}
END_TEST

/* Control ends a program that is still running then. */
START_TEST(test_streamer_requests_too_soon)
{
	int	status;
	pid_t	pid;

	configure_queries_("sleep 60");
	(void)unlink(LOG);
	(void)fflush(NULL);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		(void)setpgid(0, 0);
		(void)setenv(ROLE_ENV, "request metadata twice", 1);
		_exit(streamer_run(self));
	}
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert_int_eq(kill(-pid, SIGKILL), 0);
	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), 1);
	expect_logged_(INVALID);
}
END_TEST

/* The worker is gone, or answers without the output that it promises. */
static void
answer_(const char *command, int output, const char *logged)
{
	struct child	c;
	struct imsg	msg;

	start_alone_(&c, "tracks", worker_args[5]);
	cfg_msg_compose(&c.channel);
	child_send(&c.channel, STREAMER_PEER, 0, dup(STDIN_FILENO), NULL, 0);
	ck_assert_int_eq(imsgbuf_read(&c.channel), 1);
	ck_assert_int_eq(imsgbuf_get(&c.channel, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), STREAMER_REENCODE);
	imsg_free(&msg);
	if (NULL != command)
		child_send(&c.channel, STREAMER_STARTED, 0, output, command,
		    strlen(command) + 1);
	if (0 > output && NULL != command)
		ck_assert_int_eq(imsgbuf_read(&c.channel), 0);
	ck_assert_int_eq(child_end(&c), 1);
	expect_logged_(logged);
}

START_TEST(test_streamer_reencode_without_worker)
{
	const char	expected[] =
			    "intake: 3: no valid answer from the worker"
			    " process\n";
	int		output;

	configure_("cat");
	answer_(NULL, -1, expected);
	answer_("command", -1, expected);
	output = open(TRACK, O_RDONLY);
	ck_assert_int_ge(output, 0);
	answer_("command", output, expected);
}
END_TEST

/* A descriptor that is only open for writing. */
START_TEST(test_streamer_query_unreadable)
{
	const int	ended = 0;
	char		expected[256];
	struct child	c;
	struct imsg	msg;
	int		output;

	configure_("cat");
	output = open(TRACK, O_WRONLY);
	ck_assert_int_ge(output, 0);
	start_alone_(&c, "queries refused", worker_args[5]);
	cfg_msg_compose(&c.channel);
	child_send(&c.channel, STREAMER_PEER, 0, dup(STDIN_FILENO), NULL, 0);
	ck_assert_int_eq(imsgbuf_read(&c.channel), 1);
	ck_assert_int_eq(imsgbuf_get(&c.channel, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), STREAMER_METADATA);
	imsg_free(&msg);
	child_send(&c.channel, STREAMER_STARTED, 0, output, "command", 8);
	child_send(&c.channel, STREAMER_ENDED, 1, -1, &ended, sizeof(ended));
	ck_assert_int_eq(imsgbuf_read(&c.channel), 1);
	ck_assert_int_eq(imsgbuf_get(&c.channel, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), STREAMER_PLAYLIST);
	imsg_free(&msg);
	child_send(&c.channel, STREAMER_REFUSED, 0, -1, NULL, 0);
	ck_assert_int_eq(child_end(&c), 0);
	(void)snprintf(expected, sizeof(expected),
	    "intake: 3: meta: output read error: %s\n", strerror(EBADF));
	expect_logged_(expected);
}
END_TEST

START_TEST(test_streamer_run_fails)
{
	struct rlimit	few, saved;
	char		expected[256];

	(void)unlink(LOG);
	ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &saved), 0);
	few = saved;
	few.rlim_cur = (rlim_t)hooks_next_fd() + 1;
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &few), 0);
	ck_assert_int_eq(streamer_run(self), 1);
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &saved), 0);
	(void)snprintf(expected, sizeof(expected), "worker: 3: pipe: %s\n",
	    strerror(EMFILE));
	expect_logged_(expected);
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
	tcase_add_test(tc_streamer, test_streamer_requested);
	tcase_add_test(tc_streamer, test_streamer_settings);
	tcase_add_test(tc_streamer, test_streamer_signals);
	tcase_add_test(tc_streamer, test_streamer_dies);
	tcase_add_test(tc_streamer, test_streamer_status);
	tcase_add_test(tc_streamer, test_streamer_outlives_program);
	tcase_add_test(tc_streamer, test_streamer_asked);
	tcase_add_test(tc_streamer, test_streamer_invalid);
	tcase_add_test(tc_streamer, test_streamer_reencode);
	tcase_add_test(tc_streamer, test_streamer_sleeps);
	tcase_add_test(tc_streamer, test_streamer_reencode_let_go);
	tcase_add_test(tc_streamer, test_streamer_reencode_patience);
	tcase_add_test(tc_streamer, test_streamer_reencode_skipped);
	tcase_add_test(tc_streamer, test_streamer_reencode_refused);
	tcase_add_test(tc_streamer, test_streamer_reencode_fails);
	tcase_add_test(tc_streamer, test_streamer_reencode_long_metadata);
	tcase_add_test(tc_streamer, test_streamer_reencode_quiet);
	tcase_add_test(tc_streamer, test_streamer_queries);
	tcase_add_test(tc_streamer, test_streamer_query_lines);
	tcase_add_test(tc_streamer, test_streamer_query_unreadable);
	tcase_add_test(tc_streamer, test_streamer_queries_meanwhile);
	tcase_add_test(tc_streamer, test_streamer_queries_refused);
	tcase_add_test(tc_streamer, test_streamer_requests_invalid);
	tcase_add_test(tc_streamer, test_streamer_requests_too_soon);
	tcase_add_test(tc_streamer, test_streamer_reencode_without_worker);
	tcase_add_test(tc_streamer, test_streamer_control_gone);
	tcase_add_test(tc_streamer, test_streamer_run_fails);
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
	    0 > cfg_set_program_quiet_stderr(0, NULL) ||
	    0 > worker_pipe(control))
		ck_abort_msg("setup_checked failed");
	worker_args = args = worker_argv_create(argv, self, control[0],
	    control[0]);
	if (1 != worker_init(&argc, &args, &path, &cfg_fd))
		ck_abort_msg("setup_checked failed");
	hooks_trust_environment();
	hooks_capture_log();
	log_libc.vsyslog = report_log_;
	/* As control does for all of ezstream's processes. */
	memset(&act, 0, sizeof(act));
	act.sa_handler = SIG_IGN;
	for (i = 0; i < 3; i++)
		(void)sigaction(signals[i], &act, &saved_actions[i]);
	(void)sigaction(SIGPIPE, &act, &saved_sigpipe);
	saved_process = process_libc;
	num_forks = 1;
	stream_does_("");
}

void
teardown_checked(void)
{
	size_t	i;

	for (i = 0; i < 3; i++)
		(void)sigaction(signals[i], &saved_actions[i], NULL);
	(void)sigaction(SIGPIPE, &saved_sigpipe, NULL);
	process_libc = saved_process;
	(void)unlink(TRACK);
	(void)unlink(NOISE);
	(void)unlink(METADATA);
	(void)unlink(PLAYLIST);
	(void)unlink(PIDS);
	(void)unlink(MARKER);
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
