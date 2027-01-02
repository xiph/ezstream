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
#include <stdint.h>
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
#include "program.h"
#include "progress.h"
#include "progress_private.h"
#include "streamer.h"
#include "streamer_private.h"
#include "tags.h"
#include "util.h"
#include "util_private.h"
#include "worker.h"
#include "worker_private.h"
#include "xalloc.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define STREAM_LIMIT_S	50
#define NUM_FDS 	256
#define NUM_PROCESSES	4
#define NUM_PROGRAMS	((int)STREAMER_ENCODER + 2)
#define NUM_FIFOS	4
#define OTHER_INTAKE	3
#define NAME_(part)	BUILDDIR "/check_streamer-" #part "-"
#define NAME(part)	NAME_(part)
#define PREFIX		NAME(PART)
#define LOG		PREFIX "messages"
#define ROLE_ENV	"CHECK_STREAMER_ROLE"
#define STREAM_ENV	"CHECK_STREAMER_STREAM"
#define SECOND_ENV	"CHECK_STREAMER_SECOND"
#define OTHER_ENV	"CHECK_STREAMER_OTHER"
#define READY_ENV	"CHECK_STREAMER_READY"
#define ORDERS_ENV	"CHECK_STREAMER_ORDERS"
#define ORDER_SIZE	16
#define DECODER_FIFO	PREFIX "decoder-%d.txt"
#define ENCODER_FIFO	PREFIX "encoder-%d.txt"
#define SECOND_FIFO	PREFIX "second-%d.txt"
#define QUERY_FIFO	PREFIX "query-"
#define TRACK		PREFIX "track.txt"
#define MARKER		PREFIX "marker"
#define NOISE		PREFIX "noise"
#define METADATA	PREFIX "meta.sh"
#define PLAYLIST	PREFIX "list.sh"
#define PIDS		PREFIX "pids"
#define SERVERS_SIZE	128
#define LINGERS 	"cat; exec >&-; echo $$ >>" PIDS "; exec sleep 60"
#define DECODING	"intake: 6: running command: cat '" TRACK "'\n"
#define RUNNING 	DECODING "intake: 6: running command: "
#define NOTE_INTAKE	"cat >/dev/null; printf %s $EZSTREAM_INTAKE"
#define INTAKE(fault)	"worker: 3: intake: " CFG_DEFAULT ": process " \
			    fault "\n"
#define STREAM(name, fault) \
			"worker: 3: stream: " name ": process " fault "\n"
#define SIGNAL		"ended by signal 9"
#define NO_MESSAGE	"sent an invalid message"
#define INPUT		"; last input: file y, file x"
#define INVALID 	INTAKE(NO_MESSAGE)
#define NOT_DONE(name)	"worker: 4: stream: " name ": not done after 8" \
			    " seconds; ending without it\n"
#define OUTLASTED	NOT_DONE("default") "other intake: 3: outlasted it\n"

Suite * streamer_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	signals_(void);
static int	is_other_(void);
static int	outlast_(void);
static void	read_log_(char *, size_t);
static int	stream_stand_in_(const char *);
static void	add_server_(cfg_server_t, void *);
static const char *
		servers_(void);
static void	report_peers_(void);
static void	report_settings_(void);
static mdata_t	metadata_(const char *, size_t);
static void	report_track_(void);
static int	track_(const char *, size_t);
static int	encoder_alone_(void);
static int	encoder_without_input_(void);
static int	encoders_(void);
static int	decodes_(void);
static int	closes_input_(void);
static void	turn_(void);
static int	is_running_(void);
static int	start_encoder_(mdata_t, int);
static int	start_track_(const char *, size_t);
static void	read_track_(char *, size_t);
static int	report_answer_(void);
static int	ask_metadata_(enum mdata_request);
static int	ask_playlist_(void);
static void	ask_tags_(const char *);
static int	tags_(const char *);
static void	let_query_go_(void);
static void	wait_for_end_(pid_t);
static int	tags_let_go_(void);
static int	tags_stand_in_(char *[]);
static int	queries_(void);
static int	queries_meanwhile_(void);
static void	wait_for_message_(void);
static pid_t	lingering_(int);
static void	end_lingering_(int);
static int	let_go_(void);
static void	request_(const char *);
static void	report_programs_(int);
static void	model_name_fifo_(char *, size_t, int, int);
static int	obey_(enum streamer_role);
static int	stand_in_(int, char *[]);
static int	open_fds_(void);
static int	run_(const char *);
static void	read_log_(char *, size_t);
static void	expect_logged_(const char *);
static void	expect_end_(const char *, int, const char *);
static void	start_alone_(struct child *, const char *, const char *);
static void	start_with_peers_(struct child *, int);
static void	configure_servers_(void);
static void	configure_(const char *);
static void	configure_stream_(const char *, const char *, const char *);
static ssize_t	write_full_once_(int, const void *, size_t);
static int	clock_simulated_(clockid_t, struct timespec *);
static int	poll_simulated_(struct pollfd *, nfds_t, int);
static pid_t	fork_once_(void);
static int	pipe_some_(int [2]);
static int	socketpair_some_(int, int, int, int [2]);
static int	open_some_(const char *, int, ...);
static long	sysconf_(int);
static void	expect_files_(int, const char *);
static int	start_worker_(const char *, const char **);
static void	stream_does_(const char *);
static cfg_intake_t
		configure_two_(const char *, const char *);
static void	write_program_(const char *, const char *, mode_t);
static void	configure_queries_(const char *);

static const int	signals[] = { SIGHUP, SIGUSR1, SIGUSR2 };
static struct sigaction	saved_actions[3], saved_sigpipe;
static const char	*stream_names[] = {
	CFG_DEFAULT, "second", "third"
};
static const char	*many_names[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9"
};
static size_t		num_streams;
static size_t		num_programmes;
static const char	*role = "worker";
static const char	*config;
static char		*self;
static char		**worker_args;
static int		control[2];
static struct process_libc	saved_process;
static struct streamer_libc	saved_streamer;
static struct worker_libc	saved_worker;
static struct progress_libc	saved_progress;
static struct util_libc	saved_util;
static int		num_forks;
static int		num_to_end;
static long		simulated_s;
static pid_t		worker_pid;
static int		num_channels;
static int		num_pipes;
static int		num_full;
static int		num_passwords;
static int		num_opens;
static int		num_poll_errors;
static int		poll_error;
static int		open_error;
static long		files_allowed;
static struct imsgbuf	worker;
static struct streamer_peer	*peers;
static int		num_peers;
static struct programs	programs;
static struct program	*decoder, *encoder, *query;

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

static int
is_other_(void)
{
	return (0 != strcmp(peers[0].stream, stream_names[0]));
}

static int
next_signal_(void)
{
	struct pollfd	fds;

	fds.fd = worker_signals_fd();
	fds.events = POLLIN;
	(void)poll(&fds, 1, -1);

	return (worker_next_signal());
}

static int
signals_(void)
{
	size_t	i;

	for (i = 0; i < 3; i++) {
		(void)kill(getppid(), signals[i]);
		if (signals[i] != next_signal_())
			return (1);
	}

	log_error("all signals");

	return (0 == worker_next_signal() ? 0 : 2);
}

static void
add_server_(cfg_server_t s, void *text)
{
	const char	*password = cfg_server_get_password(s);

	(void)strlcat(text, ", ", SERVERS_SIZE);
	(void)strlcat(text, cfg_server_get_name(s), SERVERS_SIZE);
	(void)strlcat(text, ":", SERVERS_SIZE);
	(void)strlcat(text, NULL != password ? password : "", SERVERS_SIZE);
}

static const char *
servers_(void)
{
	static char	text[SERVERS_SIZE];

	text[0] = '\0';
	cfg_server_list_foreach(cfg_get_servers(), add_server_, text);

	return (text);
}

static void
report_settings_(void)
{
	char	input[16] = "none";
	ssize_t n;

	if (!hooks_is_null(STDIN_FILENO)) {
		n = read(STDIN_FILENO, input, sizeof(input) - 1);
		input[0 < n ? n : 0] = '\0';
	}
	log_error("%u, %s, %s%s%s%s", cfg_get_program_verbosity(), input,
	    FD_CLOEXEC != fcntl(worker_signals_fd(), F_GETFD) ? "no signals" :
	    "signals", servers_(), NULL != config ? ", " : "",
	    NULL != config ? config : "");
}

static void
report_peers_(void)
{
	int	i;

	for (i = 0; i < num_peers; i++) {
		log_error("%s%s", peers[i].stream, servers_());
		child_send(&peers[i].channel, 1, 0, -1, peers[i].stream,
		    strlen(peers[i].stream) + 1);
		(void)imsgbuf_read(&peers[i].channel);
	}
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

static void
turn_(void)
{
	struct pollfd	fds[2];

	(void)imsgbuf_flush(&worker);
	fds[0].fd = worker.fd;
	fds[1].fd = query->output;
	fds[0].events = fds[1].events = POLLIN;
	(void)poll(fds, 2, -1);
	if (0 != fds[0].revents && 1 != program_receive(&programs))
		_exit(70);
	if (0 != fds[1].revents)
		program_read(query);
}

static int
is_running_(void)
{
	return (PROGRAM_RUNNING == decoder->state ||
	    PROGRAM_RUNNING == encoder->state);
}

static int
start_encoder_(mdata_t md, int input)
{
	(void)program_ask_encoder(&programs, 0, md, input);
	while (PROGRAM_ASKED == encoder->state)
		turn_();

	return (0 > encoder->output ? -1 : 0);
}

static int
start_track_(const char *filename, size_t title_len)
{
	mdata_t 	md = metadata_(filename, title_len);
	const int	is_asked = program_ask_decoder(&programs, md, -1);
	int		ret = -1;

	while (0 == is_asked && PROGRAM_ASKED == decoder->state)
		turn_();
	if (0 <= decoder->output) {
		ret = start_encoder_(md, decoder->output);
		decoder->output = -1;
	}
	mdata_destroy(&md);

	return (ret);
}

static void
read_track_(char *text, size_t size)
{
	FILE	*file = fdopen(encoder->output, "r");
	size_t	 len;

	if (NULL == file)
		abort();
	len = fread(text, 1, size - 1, file);
	text[len] = '\0';
	(void)fclose(file);
	encoder->output = -1;
}

static void
report_track_(void)
{
	char	text[256];

	read_track_(text, sizeof(text));
	(void)kill(getppid(), SIGCHLD);
	while (is_running_())
		turn_();
	log_error("%s, %s", text,
	    0 == access(MARKER, F_OK) ? "ended" : "running");
	(void)unlink(MARKER);
}

static int
track_(const char *filename, size_t title_len)
{
	/* The worker must not take either signal for the end of a program. */
	(void)kill(getppid(), SIGCHLD);
	if (0 > start_track_(filename, title_len)) {
		while (is_running_())
			turn_();
		return (-1);
	}
	report_track_();

	return (0);
}

static int
encoder_alone_(void)
{
	mdata_t 	md = metadata_(TRACK, 0);
	const int	ret = start_encoder_(md, -1);

	mdata_destroy(&md);
	report_track_();

	return (ret);
}

static int
encoder_without_input_(void)
{
	mdata_t 	md = metadata_(TRACK, 0);
	const int	ret = start_encoder_(md, -1);

	mdata_destroy(&md);

	return (0 > ret && PROGRAM_NONE == encoder->state ? 0 : 11);
}

static int
encoders_(void)
{
	mdata_t md = metadata_(TRACK, 0);
	char	text[64];
	ssize_t n;
	int	i;

	for (i = 0; i < num_peers; i++) {
		(void)program_ask_encoder(&programs, (size_t)i, md,
		    util_open_null());
		while (PROGRAM_ASKED == encoder[i].state)
			turn_();
	}
	mdata_destroy(&md);
	for (i = 0; i < num_peers; i++) {
		while (PROGRAM_RUNNING == encoder[i].state)
			turn_();
		n = read(encoder[i].output, text, sizeof(text) - 1);
		text[0 < n ? n : 0] = '\0';
		log_error("%s, %d", text, WEXITSTATUS(encoder[i].status));
	}

	return (0);
}

static int
live_(int has_input)
{
	mdata_t md = metadata_(NULL, 0);
	int	input[2] = { -1, -1 };

	if (has_input && (0 != pipe(input) ||
	    7 != write(input[1], "content", 7) || 0 != close(input[1])))
		abort();
	(void)program_ask_decoder(&programs, md, input[0]);
	while (PROGRAM_ASKED == decoder->state)
		turn_();
	if (0 <= decoder->output) {
		(void)start_encoder_(md, decoder->output);
		decoder->output = -1;
		report_track_();
	}
	mdata_destroy(&md);

	return (has_input == (NULL != decoder->command) ? 0 : 12);
}

static int
decodes_(void)
{
	mdata_t md = metadata_(TRACK, 0);

	(void)program_ask_decoder(&programs, md, -1);
	mdata_destroy(&md);
	while (PROGRAM_ENDED != decoder->state)
		turn_();

	return (0);
}

static int
closes_input_(void)
{
	mdata_t md = metadata_(TRACK, 0);
	int	input[2], is_closed;
	char	c, buf[4096] = "";
	ssize_t	num;

	if (0 > pipe(input) || 0 > start_encoder_(md, input[0]))
		return (8);
	mdata_destroy(&md);
	if (1 != read(encoder->output, &c, 1))
		return (9);
	/* The worker closes its copy only after it has reported the start. */
	do
		num = write(input[1], buf, sizeof(buf));
	while (0 < num);
	is_closed = 0 > num && EPIPE == errno;
	(void)close(encoder->output);
	encoder->output = -1;
	while (is_running_())
		turn_();

	return (is_closed ? 0 : 10);
}

/* Shows the end of the line that the program has written as '|'. */
static int
report_answer_(void)
{
	char	text[64];

	while (!program_is_done(query))
		turn_();
	if (NULL == program_line(query))
		return (-2);
	(void)snprintf(text, sizeof(text), "%s", program_line(query));
	if ('\0' != text[0] && '\n' == text[strlen(text) - 1])
		text[strlen(text) - 1] = '|';
	log_error("%s, %d", text, WEXITSTATUS(query->status));

	return (WEXITSTATUS(query->status));
}

static int
ask_metadata_(enum mdata_request request)
{
	program_ask_metadata(&programs, request);

	return (report_answer_());
}

static int
ask_playlist_(void)
{
	program_ask_playlist(&programs);

	return (report_answer_());
}

static void
ask_tags_(const char *filename)
{
	program_ask_tags(&programs, filename);
	while (program_is_asking(&programs))
		turn_();
}

static int
tags_(const char *filename)
{
	char	cause[64];

	ask_tags_(filename);
	while (!program_is_done(query))
		turn_();
	if (0 > program_check_tags(query, cause, sizeof(cause)))
		log_error("%s: %s", filename, cause);
	else
		log_error("%s: %s", filename, mdata_get_title(query->tags));

	return (0);
}

static void
let_query_go_(void)
{
	program_let_query_go(&programs);
	(void)imsgbuf_flush(&worker);
}

static void
wait_for_end_(pid_t pid)
{
	while (0 == kill(pid, 0))
		;
}

static int
tags_let_go_(void)
{
	pid_t	program, shell;
	int	is_running;

	ask_tags_("lingers");
	(void)lingering_(0);
	ask_tags_("lingers");
	wait_for_end_(lingering_(0));
	(void)lingering_(1);
	let_query_go_();
	wait_for_end_(lingering_(1));

	program_ask_metadata(&programs, MDATA_ARTIST);
	while (PROGRAM_ASKED == query->state)
		turn_();
	program = lingering_(2);
	shell = lingering_(3);
	let_query_go_();
	(void)tags_(SRCDIR "/test15-title.ogg");
	is_running = 0 == kill(program, 0) && 0 == kill(shell, 0);
	end_lingering_(2);
	/* Some shells stay between the worker and the program. */
	if (getppid() != shell)
		wait_for_end_(shell);

	return (is_running ? 0 : 7);
}

static int
tags_stand_in_(char *argv[])
{
	FILE	*file;
	ssize_t  n;
	char	 c;

	role = "tags";
	if (0 == strncmp(argv[2], "raise ", 6))
		(void)raise(atoi(&argv[2][6]));
	if (0 == strncmp(argv[2], QUERY_FIFO, strlen(QUERY_FIFO))) {
		n = read(open(argv[2], O_RDONLY), &c, 1);
		return (1 == n ? 0 : 7);
	}
	if (0 != strcmp(argv[2], "lingers"))
		return (tags_run(argv));
	file = fopen(PIDS, "a");
	if (NULL == file)
		abort();
	(void)fprintf(file, "%ld\n", (long)getpid());
	(void)fclose(file);
	for (;;)
		(void)pause();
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

static int
queries_meanwhile_(void)
{
	char	text[64];
	int	i;

	for (i = 0; i < 3; i++) {
		if (0 > start_track_(TRACK, 0))
			return (7);
		if (0 == i)
			wait_for_message_();
		(void)ask_metadata_(MDATA_ARTIST);
		if (1 == i)
			(void)ask_playlist_();
		read_track_(text, sizeof(text));
		while (is_running_())
			turn_();
	}

	return (0);
}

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

static void
end_lingering_(int number)
{
	const pid_t	pid = lingering_(number);

	(void)kill(pid, SIGKILL);
	wait_for_end_(pid);
}

static int
let_go_(void)
{
	char	text[64];
	int	i;

	for (i = 0; i < 4; i++) {
		if (0 > start_track_(TRACK, 0))
			return (7);
		read_track_(text, sizeof(text));
	}
	end_lingering_(1);
	end_lingering_(2);
	end_lingering_(0);
	(void)kill(lingering_(3), SIGKILL);
	while (is_running_())
		turn_();
	/* The last number may be that of another one, which nobody waits for. */
	end_lingering_(3);

	return (0);
}

static void
request_(const char *what)
{
	const char	*strings[6] = { NULL };
	char		*valid;
	size_t		 len;
	struct imsgbuf	 channel;
	uint32_t	 type = STREAMER_DECODE, id = 0;
	char		 noise[64];
	ssize_t 	 n;

	if (0 == strcmp(what, "noise")) {
		memset(noise, 'x', sizeof(noise));
		n = write(PROCESS_PARENT_CHANNEL, noise, sizeof(noise));
		(void)n;
		return;
	}

	if (0 == strncmp(what, "encode ", 7)) {
		type = STREAMER_ENCODE;
		what = &what[7];
	}
	if (0 == strncmp(what, "tags ", 5)) {
		type = STREAMER_TAGS;
		what = &what[5];
	}
	if (0 != strcmp(what, "nameless"))
		strings[0] = TRACK;
	valid = hooks_pack(&len, -1, strings);

	(void)imsgbuf_init(&channel, PROCESS_PARENT_CHANNEL);
	if (0 == strncmp(what, "metadata", 8))
		type = STREAMER_METADATA;
	if (0 == strcmp(what, "metadata unknown"))
		id = MDATA_SONGINFO + 1;
	if (0 == strcmp(what, "last stream"))
		id = (uint32_t)num_peers - 1;
	if (0 == strcmp(what, "unknown stream"))
		id = (uint32_t)num_peers;
	if (0 == strcmp(what, "playlist"))
		type = STREAMER_PLAYLIST;
	if (0 == strcmp(what, "type"))
		(void)imsg_compose(&channel, STREAMER_ENDED, 0, 0, -1, valid,
		    len);
	else if (0 == strcmp(what, "waits"))
		(void)imsg_compose(&channel, STREAMER_WAITS, 0, 0, -1, "text",
		    4);
	else if (0 == strcmp(what, "unterminated"))
		(void)imsg_compose(&channel, type, 0, 0, -1, "text", 4);
	else if (0 == strcmp(what, "empty"))
		(void)imsg_compose(&channel, type, 0, 0, -1, NULL, 0);
	else
		(void)imsg_compose(&channel, type, id, 0, -1, valid, len -
		    (0 == strcmp(what, "damaged") ? 2 : 0));
	free(valid);
	(void)imsgbuf_flush(&channel);
}

static int
finishes_(const char *what)
{
	child_send(&worker, STREAMER_FINISHED, (uint32_t)atoi(what), -1, NULL,
	    0);
	if (NULL != strstr(what, "ends"))
		return (0);
	for (;;) {
		(void)poll(NULL, 0, 1);
		progress_report(&worker, 0, "file ", "x");
	}
}

static int
outlast_(void)
{
	char	text[256];

	do {
		(void)poll(NULL, 0, 1);
		read_log_(text, sizeof(text));
	} while (NULL == strstr(text, NOT_DONE("default")));
	(void)poll(NULL, 0, 50);
	log_error("outlasted it");

	return (0);
}

static int
stream_stand_in_(const char *what)
{
	struct imsgbuf	*const peer = &peers[0].channel;
	struct imsg	 msg;
	struct ibuf	 name;
	int		 descriptor = 0;

	if (0 == strncmp(what, "raise ", 6))
		(void)raise(atoi(&what[6]));
	if (0 == strncmp(what, "exit ", 5))
		return (atoi(&what[5]));
	if (0 == strcmp(what, "stuck")) {
		for (;;)
			(void)pause();
	}
	if (0 == strncmp(what, "finish ", 7))
		return (finishes_(&what[7]));
	if (0 == strcmp(what, "noise") || 0 == strncmp(what, "request ", 8))
		request_(0 == strcmp(what, "noise") ? what : &what[8]);
	while (1 == imsgbuf_read(peer)) {
		while (1 == imsgbuf_get(peer, &msg)) {
			descriptor = 0 <= imsg_get_fd(&msg);
			if (0 == strcmp(what, "peers") &&
			    0 == imsg_get_ibuf(&msg, &name)) {
				log_error("%s, %s, %d%s%s", peers[0].stream,
				    (char *)ibuf_data(&name), num_peers,
				    cfg_get_program_rtstatus_output() ?
				    ", status" : "", servers_());
				child_send(peer, 1, 0, -1, NULL, 0);
			}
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

static void
report_programs_(int fd)
{
	const char	letters[] = "-are";
	static int	num_signals;
	struct pollfd	fds;
	char		text[NUM_PROGRAMS + 1];
	size_t		i;
	ssize_t 	n;

	fds.fd = worker.fd;
	fds.events = POLLIN;
	while (0 < poll(&fds, 1, 0)) {
		if (1 != program_receive(&programs))
			_exit(70);
	}
	for (i = 0; i < programs.num; i++)
		text[i] = letters[programs.kinds[i].state];
	while (SIGUSR1 == worker_next_signal())
		num_signals++;
	text[programs.num] = (char)('0' + num_signals);
	n = write(fd, text, programs.num + 1);
	(void)n;
}

static int
obey_(enum streamer_role requested)
{
	char	order[ORDER_SIZE], path[64];
	int	fds[NUM_PROCESSES + 1], num[3] = { 0, 0, 0 }, who, reply, i;
	mdata_t md;
	ssize_t n;

	if (5 != sscanf(getenv(ORDERS_ENV), "%d %d %d %d %d", &fds[0],
	    &fds[1], &fds[2], &fds[3], &fds[4]))
		return (71);
	who = (int)requested;
	if (STREAMER_STREAM == requested && is_other_())
		who++;
	if (STREAMER_INTAKE == requested && is_other_()) {
		who = OTHER_INTAKE;
		for (i = 0; i < 3; i++)
			num[i] = NUM_FIFOS;
	}
	reply = fds[NUM_PROCESSES];
	while (sizeof(order) == read(fds[who], order, sizeof(order))) {
		if (0 == strncmp(order, "exit ", 5))
			return (atoi(&order[5]));
		if (0 == strcmp(order, "raise"))
			(void)raise(SIGKILL);
		else if (0 == strcmp(order, "noise"))
			request_(order);
		else if (0 == strcmp(order, "report")) {
			report_programs_(reply);
			continue;
		} else if (0 == strncmp(order, "waits ", 6)) {
			progress_report(&worker, 0, &order[6], "");
			progress_report_meanwhile(&worker, "server", "");
			progress_report(&worker, 0, &order[6], "");
		} else if (0 == strncmp(order, "finish ", 7))
			child_send(&worker, STREAMER_FINISHED,
			    (uint32_t)atoi(&order[7]), -1, NULL, 0);
		else if (0 == strcmp(order, "decoder")) {
			(void)snprintf(path, sizeof(path), DECODER_FIFO,
			    num[0]++);
			md = metadata_(path, 0);
			(void)program_ask_decoder(&programs, md, -1);
			mdata_destroy(&md);
		} else if (0 == strcmp(order, "encoder")) {
			(void)snprintf(path, sizeof(path), ENCODER_FIFO,
			    num[1]++);
			md = metadata_(path, 0);
			(void)program_ask_encoder(&programs, 0, md,
			    util_open_null());
			mdata_destroy(&md);
		} else if (0 == strcmp(order, "second")) {
			(void)snprintf(path, sizeof(path), SECOND_FIFO,
			    num[2]++);
			md = metadata_(path, 0);
			(void)program_ask_encoder(&programs, 1, md,
			    util_open_null());
			mdata_destroy(&md);
		} else if (0 == strncmp(order, "tags ", 5)) {
			model_name_fifo_(path, sizeof(path), STREAMER_QUERY,
			    atoi(&order[5]));
			program_ask_tags(&programs, path);
		} else if (0 == strcmp(order, "let go"))
			program_let_query_go(&programs);
		else
			program_ask_metadata(&programs,
			    (enum mdata_request)atoi(&order[6]));
		(void)imsgbuf_flush(&worker);
		n = write(reply, "", 1);
		(void)n;
	}

	return (72);
}

static int
stand_in_(int argc, char *argv[])
{
	static struct streamer_peer	 unset;
	const enum streamer_role requested = streamer_requested(argc, argv);
	const char		*what = getenv(ROLE_ENV);
	char			 old[] = "0.0";
	ssize_t 		 n;

	role = STREAMER_STREAM == requested ? "stream" : "intake";
	log_libc.vsyslog = report_log_;
	(void)alarm(STREAM_LIMIT_S);
	if (tags_is_requested(argc, argv))
		return (tags_stand_in_(argv));
	if (STREAMER_NONE == requested)
		return (100);
	if (STREAMER_STREAM == requested)
		what = getenv(STREAM_ENV);
	else
		config = argv[4];

	if (0 == strcmp(what, "raise early"))
		(void)raise(SIGKILL);
	if (0 == strcmp(what, "old"))
		argv[2] = old;
	peers = &unset;
	num_peers = streamer_init(argv, &worker, &peers);
	if (1 > num_peers) {
		peers = NULL;
		memset(&worker, 0, sizeof(worker));
		return (-1 == num_peers ? 5 : 6);
	}
	if (STREAMER_STREAM == requested &&
	    0 == strcmp(peers[0].stream, stream_names[1]))
		what = getenv(SECOND_ENV);
	if (STREAMER_INTAKE == requested && is_other_()) {
		what = getenv(OTHER_ENV);
		role = "other intake";
	}
	program_init(&programs, &worker, (size_t)num_peers);
	decoder = &programs.kinds[STREAMER_DECODER];
	encoder = &programs.kinds[STREAMER_ENCODER];
	query = &programs.kinds[STREAMER_QUERY];
	if (0 == strcmp(what, "obey"))
		return (obey_(requested));
	if (0 == strncmp(what, "reads ", 6)) {
		progress_report(&worker, 0, "file ", "x");
		progress_report(&worker, 0, "file ", "y");
		what = &what[6];
	}
	if (0 == strcmp(what, "peers")) {
		if (STREAMER_INTAKE == requested)
			report_peers_();
		else
			(void)stream_stand_in_(what);
		streamer_exit(&worker, peers, num_peers);
		peers = NULL;
		memset(&worker, 0, sizeof(worker));
		return (0);
	}
	if (STREAMER_STREAM == requested)
		return (stream_stand_in_(what));
	if (0 == strcmp(what, "settings")) {
		report_settings_();
		child_send(&peers[0].channel, 1, 0, dup(STDIN_FILENO), NULL,
		    0);
		return (0);
	}
	if (0 == strcmp(what, "signals"))
		return (signals_());
	if (0 == strcmp(what, "a signal")) {
		log_error("signal %d", next_signal_());
		return (0);
	}
	if (0 == strcmp(what, "outlast"))
		return (outlast_());
	if (0 == strncmp(what, "exit ", 5))
		return (atoi(&what[5]));
	if (0 == strcmp(what, "wait"))
		return (stream_stand_in_(""));
	if (0 == strncmp(what, "finish ", 7))
		return (finishes_(&what[7]));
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
		return (0 == track_(TRACK, STREAMER_MSG_MAX - strlen(TRACK) -
		    8 - sizeof(int)) ? 0 : 1);
	if (0 == strcmp(what, "let go"))
		return (let_go_());
	if (0 == strcmp(what, "encoder alone"))
		return (encoder_alone_());
	if (0 == strcmp(what, "encoder without input"))
		return (encoder_without_input_());
	if (0 == strcmp(what, "live"))
		return (live_(1));
	if (0 == strcmp(what, "live without input"))
		return (live_(0));
	if (0 == strcmp(what, "encoders"))
		return (encoders_());
	if (0 == strcmp(what, "decodes"))
		return (decodes_());
	if (0 == strcmp(what, "closes input"))
		return (closes_input_());
	if (0 == strcmp(what, "query"))
		return (ask_metadata_(MDATA_ARTIST));
	if (0 == strcmp(what, "pick"))
		return (ask_playlist_());
	if (0 == strcmp(what, "queries"))
		return (queries_());
	if (0 == strcmp(what, "queries meanwhile"))
		return (queries_meanwhile_());
	if (0 == strncmp(what, "tags ", 5))
		return (tags_(&what[5]));
	if (0 == strcmp(what, "let tags go"))
		return (tags_let_go_());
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
	if (0 == strcmp(what, "leaves a program"))
		return (0 > start_track_(TRACK, 0) ? 7 : 0);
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
start_worker_(const char *path, const char **names)
{
	struct programme	programmes[2];

	programmes[0].streams = names;
	programmes[0].num_streams = num_streams - (num_programmes - 1);
	programmes[1].streams = &names[programmes[0].num_streams];
	programmes[1].num_streams = num_programmes - 1;

	return (streamer_run(path, programmes, num_programmes));
}

static void
stream_does_(const char *what)
{
	ck_assert_int_eq(setenv(STREAM_ENV, what, 1), 0);
	ck_assert_int_eq(setenv(SECOND_ENV, what, 1), 0);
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
	ret = start_worker_(self, stream_names);
	ck_assert_int_eq(open_fds_(), num_fds - num_passwords);
	num_passwords = 0;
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
read_log_(char *text, size_t size)
{
	size_t	 len = 0;
	FILE	*file = fopen(LOG, "r");

	if (NULL != file) {
		len = fread(text, 1, size - 1, file);
		(void)fclose(file);
	}
	text[len] = '\0';
}

static void
expect_logged_(const char *expected)
{
	char	text[4096];

	read_log_(text, sizeof(text));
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
	ck_assert_int_eq((int)streamer_requested(5, argv), STREAMER_INTAKE);
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(4, argv), STREAMER_NONE);
	argv[1] = stream;
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_STREAM);
	ck_assert_int_eq((int)streamer_requested(4, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(1, argv), STREAMER_NONE);
	argv[1] = other;
	ck_assert_int_eq((int)streamer_requested(5, argv), STREAMER_NONE);
	ck_assert_int_eq((int)streamer_requested(3, argv), STREAMER_NONE);
}
END_TEST

static void
configure_servers_(void)
{
	size_t	i;

	for (i = 0; i < sizeof(stream_names) / sizeof(stream_names[0]); i++) {
		ck_assert_int_eq(cfg_server_set_password(cfg_server_list_get(
		    cfg_get_servers(), stream_names[i]), cfg_get_servers(),
		    stream_names[i], NULL), 0);
		ck_assert_int_eq(cfg_stream_set_server(cfg_stream_list_get(
		    cfg_get_streams(), stream_names[i]), cfg_get_streams(),
		    stream_names[i], NULL), 0);
	}
	ck_assert_int_eq(hooks_exchange_settings(), 1);
	num_passwords = (int)i;
}

START_TEST(test_streamer_settings)
{
	int	in[2], saved;

	configure_servers_();
	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
	saved = dup(STDIN_FILENO);
	ck_assert_int_eq(pipe(in), 0);
	ck_assert_int_eq(write(in[1], "input", 5), 5);
	ck_assert_int_eq(dup2(in[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(in[1]), 0);

	stream_does_("settings");
	expect_end_("settings", 3, "intake: 3: 2, input, signals, radio.xml\n"
	    "stream: 3: 2, none, no signals, default:default\n"
	    "stream: 3: a descriptor\n");

	ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(close(in[0]), 0);
}
END_TEST

START_TEST(test_streamer_peers)
{
	char	expected[256] = "";
	size_t	i, len = 0;

	configure_servers_();
	num_streams = (size_t)_i;
	for (i = 0; i < num_streams; i++)
		len += (size_t)snprintf(&expected[len], sizeof(expected) -
		    len, "intake: 3: %s\nstream: 3: %s, %s, 1, %s:%s\n",
		    stream_names[i], stream_names[i], stream_names[i],
		    stream_names[i], stream_names[i]);
	stream_does_("peers");
	expect_end_("peers", 0, expected);
}
END_TEST

START_TEST(test_streamer_one_status_line)
{
	ck_assert_int_eq(cfg_set_program_rtstatus_output(1, NULL), 0);
	num_streams = 3;
	stream_does_("peers");
	expect_end_("peers", 0, "intake: 3: default\n"
	    "stream: 3: default, default, 1, status\n"
	    "intake: 3: second\nstream: 3: second, second, 1\n"
	    "intake: 3: third\nstream: 3: third, third, 1\n");
}
END_TEST

static cfg_intake_t
configure_two_(const char *type, const char *other_type)
{
	const char	*const names[] = { CFG_DEFAULT, "other" };
	const char	*const types[] = { type, other_type };
	cfg_intake_t	 i = NULL;
	size_t		 n;

	num_streams = num_programmes = 2;
	for (n = 0; n < 2; n++) {
		i = cfg_intake_list_get(cfg_get_intakes(), names[n]);
		ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(),
		    types[n], NULL), 0);
		ck_assert_int_eq(cfg_intake_set_filename(i, cfg_get_intakes(),
		    PLAYLIST, NULL), 0);
		ck_assert_int_eq(cfg_stream_set_intake(cfg_stream_list_get(
		    cfg_get_streams(), stream_names[n]), cfg_get_streams(),
		    names[n], NULL), 0);
	}

	return (i);
}

static int
compare_lines_(const void *a, const void *b)
{
	return (strcmp(*(const char *const *)a, *(const char *const *)b));
}

static void
sort_lines_(char *text, size_t size)
{
	char	*copy = xstrdup(text), *line, *lines[16];
	size_t	 i, num = 0;

	for (line = strtok(copy, "\n"); NULL != line; line = strtok(NULL, "\n"))
		lines[num++] = line;
	qsort(lines, num, sizeof(*lines), compare_lines_);
	text[0] = '\0';
	for (i = 0; i < num; i++) {
		(void)strlcat(text, lines[i], size);
		(void)strlcat(text, "\n", size);
	}
	xfree(copy);
}

static void
expect_both_end_(const char *what, const char *other, int status,
    const char *logged)
{
	char	text[2048], expected[2048];

	ck_assert_int_eq(setenv(OTHER_ENV, other, 1), 0);
	ck_assert_int_eq(run_(what), status);
	read_log_(text, sizeof(text));
	(void)strlcpy(expected, logged, sizeof(expected));
	sort_lines_(text, sizeof(text));
	sort_lines_(expected, sizeof(expected));
	ck_assert_str_eq(text, expected);
}

START_TEST(test_streamer_two_peers)
{
	(void)configure_two_("playlist", "playlist");
	ck_assert_int_eq(cfg_set_program_rtstatus_output(1, NULL), 0);
	stream_does_("peers");
	expect_both_end_("peers", "peers", 0, "intake: 3: default\n"
	    "stream: 3: default, default, 1, status\n"
	    "other intake: 3: second\nstream: 3: second, second, 1\n");
}
END_TEST

START_TEST(test_streamer_two_stdin)
{
	const char	*const lines = "one\ntwo\n";
	char		 left[16] = "";
	int		 in[2], saved = dup(STDIN_FILENO);

	configure_queries_("read -r line; echo \"<$line>\"");
	(void)configure_two_("playlist", "playlist");
	ck_assert_int_eq(pipe(in), 0);
	ck_assert_int_eq(dup2(in[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(write(in[1], lines, strlen(lines)), strlen(lines));
	expect_both_end_("query", "query", 0,
	    "intake: 3: <>|, 0\nother intake: 3: <>|, 0\n");
	ck_assert_int_eq(hooks_is_null(STDIN_FILENO), 1);
	ck_assert_int_eq(read(in[0], left, sizeof(left) - 1), strlen(lines));
	ck_assert_str_eq(left, lines);

	ck_assert_int_eq(dup2(in[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(in[1]), 0);
	expect_both_end_("settings", "settings", 0,
	    "intake: 3: 2, , signals, radio.xml\n"
	    "other intake: 3: 2, , signals, radio.xml\n");

	ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(saved), 0);
	ck_assert_int_eq(close(in[0]), 0);
}
END_TEST

static pid_t
fork_counted_(void)
{
	num_forks++;

	return (fork());
}

static int
open_before_start_(const char *path, int flags, ...)
{
	if (getpid() == worker_pid && num_forks == (int)num_streams + 1) {
		errno = EMFILE;
		return (-1);
	}

	return (open(path, flags));
}

START_TEST(test_streamer_no_null)
{
	char	expected[128];

	(void)snprintf(expected, sizeof(expected), "worker: 3: /dev/null: %s\n",
	    strerror(EMFILE));
	worker_pid = getpid();
	num_forks = 0;
	process_libc.fork = fork_counted_;
	util_libc.open = open_before_start_;
	expect_end_("exit 0", 1, expected);
}
END_TEST

START_TEST(test_streamer_two_signals)
{
	char	expected[128];
	size_t	i;

	(void)configure_two_("playlist", "playlist");
	for (i = 0; i < 3; i++)
		ck_assert_int_eq(worker_send_signal(control[1], signals[i]),
		    0);
	expect_both_end_("signals", "signals", 0,
	    "intake: 3: all signals\nother intake: 3: all signals\n");

	ck_assert_int_eq(worker_send_signal(control[1], SIGUSR1), 0);
	ck_assert_int_eq(worker_send_signal(control[1], SIGUSR2), 0);
	(void)snprintf(expected, sizeof(expected), "worker: 4: signal %d lost:"
	    " the intake process does not respond\nintake: 3: signal %d\n"
	    "other intake: 3: signal %d\n", SIGUSR1, SIGUSR2, SIGUSR1);
	num_full = 1;
	worker_libc.write = write_full_once_;
	expect_both_end_("a signal", "a signal", 0, expected);
}
END_TEST

START_TEST(test_streamer_two_end)
{
	(void)configure_two_("playlist", "playlist");
	expect_both_end_("exit 0", "exit 0", 0, "");
	expect_both_end_("wait", "exit 4", 4, "");
	expect_both_end_("exit 5", "wait", 5, "");
	expect_both_end_("wait", "raise 9", 1,
	    "worker: 3: intake: other: process " SIGNAL "\n");

	streamer_libc.clock_gettime = clock_simulated_;
	streamer_libc.poll = poll_simulated_;
	ck_assert_int_eq(setenv(STREAM_ENV, "stuck", 1), 0);
	num_to_end = 1;
	expect_both_end_("finish 0 ends", "outlast", 0, OUTLASTED);
	expect_both_end_("finish 1 ends", "outlast", 1, OUTLASTED);
	num_to_end = 0;
	expect_both_end_("finish 0", "outlast", 0, OUTLASTED);
	expect_both_end_("finish 1", "outlast", 1, OUTLASTED);
}
END_TEST

START_TEST(test_streamer_signals)
{
	size_t	i;

	for (i = 0; i < 3; i++)
		ck_assert_int_eq(worker_send_signal(control[1], signals[i]),
		    0);
	expect_end_("signals", 0, "intake: 3: all signals\n");
}
END_TEST

static ssize_t
write_full_once_(int fd, const void *buf, size_t size)
{
	if (0 < num_full--) {
		errno = EAGAIN;
		return (-1);
	}

	return (write(fd, buf, size));
}

START_TEST(test_streamer_signal_lost)
{
	char	expected[128];

	ck_assert_int_eq(worker_send_signal(control[1], SIGUSR1), 0);
	ck_assert_int_eq(worker_send_signal(control[1], SIGUSR2), 0);
	(void)snprintf(expected, sizeof(expected), "worker: 4: signal %d lost:"
	    " the intake process does not respond\nintake: 3: signal %d\n",
	    SIGUSR1, SIGUSR2);
	num_full = 1;
	worker_libc.write = write_full_once_;
	expect_end_("a signal", 0, expected);
}
END_TEST

START_TEST(test_streamer_dies)
{
	const char	expected[] = INTAKE(SIGNAL);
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
	expect_end_("wait", 1, STREAM(CFG_DEFAULT, SIGNAL));
	stream_does_("raise early");
	expect_end_("wait", 1, STREAM(CFG_DEFAULT, SIGNAL));
}
END_TEST

START_TEST(test_streamer_dies_reading)
{
	expect_end_("reads raise 9", 1, INTAKE(SIGNAL INPUT));
	expect_end_("reads exit 4", 4, "");

	num_streams = 2;
	ck_assert_int_eq(setenv(SECOND_ENV, "reads raise 9", 1), 0);
	expect_end_("wait", 1, STREAM("second", SIGNAL INPUT));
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

static int
clock_simulated_(clockid_t id, struct timespec *ts)
{
	(void)id;
	ts->tv_sec = (time_t)simulated_s;
	ts->tv_nsec = 0;

	return (0);
}

static int
poll_simulated_(struct pollfd *fds, nfds_t num, int timeout)
{
	nfds_t	i;
	int	num_gone = 0;

	for (i = 0; i < num; i++)
		num_gone += 0 > fds[i].fd;
	if (num_gone < num_to_end)
		return (poll(fds, num, -1));
	simulated_s += timeout / 1000;

	return (poll(fds, num, 0 < timeout ? 1 : 0));
}

static void
expect_finish_(const char *what, int num, int status, const char *logged)
{
	num_to_end = num;
	expect_end_(what, status, logged);
}

static int
poll_fail_(struct pollfd *fds, nfds_t num, int timeout)
{
	if (0 == num_poll_errors)
		return (poll(fds, num, timeout));
	num_poll_errors--;
	errno = poll_error;

	return (-1);
}

START_TEST(test_streamer_poll_fails)
{
	char	expected[128];

	streamer_libc.poll = poll_fail_;
	stream_does_("wait");
	num_poll_errors = 1;
	poll_error = EINVAL;
	(void)snprintf(expected, sizeof(expected), "worker: 3: poll: %s\n",
	    strerror(EMFILE));
	expect_end_("wait", 1, expected);

	num_poll_errors = 1;
	poll_error = ENOMEM;
	(void)snprintf(expected, sizeof(expected), "worker: 3: poll: %s\n",
	    strerror(ENOMEM));
	expect_end_("wait", 1, expected);

	num_poll_errors = 3;
	poll_error = EAGAIN;
	expect_end_("exit 4", 4, "");
	ck_assert_int_eq(num_poll_errors, 0);
}
END_TEST

START_TEST(test_streamer_finished)
{
	streamer_libc.clock_gettime = clock_simulated_;
	streamer_libc.poll = poll_simulated_;
	expect_finish_("finish 0 ends", 2, 0, "");
	expect_finish_("finish 1 ends", 2, 1, "");
	stream_does_("stuck");
	expect_finish_("finish 0 ends", 1, 0, NOT_DONE("default"));
	expect_finish_("finish 0", 0, 0, NOT_DONE("default"));
	expect_finish_("finish 1", 0, 1, NOT_DONE("default"));

	num_streams = 3;
	ck_assert_int_eq(setenv(SECOND_ENV, "", 1), 0);
	expect_finish_("finish 0 ends", 2, 0,
	    NOT_DONE("default") NOT_DONE("third"));
	ck_assert_int_eq(setenv(STREAM_ENV, "", 1), 0);
	ck_assert_int_eq(setenv(SECOND_ENV, "stuck", 1), 0);
	expect_finish_("finish 0 ends", 3, 0, NOT_DONE("second"));
	ck_assert_int_eq(setenv(SECOND_ENV, "exit 5", 1), 0);
	expect_finish_("finish 0 ends", 4, 5, "");
	expect_finish_("finish 1 ends", 4, 5, "");

	num_streams = 1;
	stream_does_("exit 0");
	expect_finish_("wait", 2, 0, "");
	stream_does_("finish 1 ends");
	expect_finish_("wait", 2, 1, "");
}
END_TEST

/*
 * A program ends when the intake process, which started it, has gone. It
 * doesn't concern the next run.
 */
START_TEST(test_streamer_outlives_program)
{
	configure_("cat; exec >&-; sleep 0.1; echo >" MARKER);
	(void)unlink(MARKER);
	stream_does_("outlives a program");
	ck_assert_int_eq(setenv(ROLE_ENV, "leaves a program", 1), 0);
	(void)unlink(LOG);
	(void)fflush(NULL);
	ck_assert_int_eq(start_worker_(self, stream_names), 0);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
	expect_logged_(RUNNING "cat; exec >&-; sleep 0.1; echo >" MARKER
	    "\n");
	ck_assert_int_eq(unlink(MARKER), 0);

	stream_does_("");
	ck_assert_int_eq(setenv(ROLE_ENV, "tracks", 1), 0);
	ck_assert_int_eq(start_worker_(self, stream_names), 0);
	while (0 < waitpid(-1, NULL, 0))
		;
	ck_assert_int_eq(errno, ECHILD);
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
	expect_end_("wait", 1, STREAM(CFG_DEFAULT, NO_MESSAGE));
	configure_("cat");
	stream_does_("request valid");
	expect_end_("wait", 1, STREAM(CFG_DEFAULT, NO_MESSAGE));
	stream_does_("request waits");
	expect_end_("wait", 1, STREAM(CFG_DEFAULT, NO_MESSAGE));
	stream_does_("");
	expect_end_("request waits", 1, INVALID);

	num_streams = 2;
	ck_assert_int_eq(setenv(SECOND_ENV, "request valid", 1), 0);
	expect_end_("wait", 1, STREAM("second", NO_MESSAGE));
}
END_TEST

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

static int
pipe_some_(int fds[2])
{
	if (0 < num_pipes--)
		return (pipe(fds));
	errno = EMFILE;

	return (-1);
}

static int
socketpair_some_(int domain, int type, int protocol, int pair[2])
{
	if (0 < num_channels--)
		return (socketpair(domain, type, protocol, pair));
	errno = EMFILE;

	return (-1);
}

START_TEST(test_streamer_start_fails)
{
	char	expected[256];
	int	i;

	(void)unlink(LOG);
	ck_assert_int_eq(start_worker_(PREFIX "missing",
	    stream_names), 1);
	ck_assert_int_eq(fcntl(worker_signals_fd(), F_GETFD), FD_CLOEXEC);
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the intake process: %s\n",
	    strerror(ENOENT));
	expect_logged_(expected);

	num_pipes = 1;
	worker_libc.pipe = pipe_some_;
	(void)snprintf(expected, sizeof(expected), "worker: 3: pipe: %s\n",
	    strerror(EMFILE));
	expect_end_("exit 1", 1, expected);
	worker_libc.pipe = saved_worker.pipe;

	num_streams = 2;
	process_libc.fork = fork_once_;
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the stream process: %s\n",
	    strerror(EAGAIN));
	for (i = 1; i <= 2; i++) {
		num_forks = i;
		expect_end_("", 1, expected);
	}
	process_libc.fork = saved_process.fork;

	process_libc.socketpair = socketpair_some_;
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: socketpair: %s\n", strerror(EMFILE));
	for (i = 0; i < 2; i++) {
		num_channels = 3 + i;
		expect_end_("", 1, expected);
	}
}
END_TEST

START_TEST(test_streamer_two_start_fails)
{
	const char	*const names[] = { "intake", "stream" };
	char		 expected[128];
	int		 i;

	(void)configure_two_("playlist", "playlist");
	process_libc.fork = fork_once_;
	for (i = 0; i < 4; i++) {
		num_forks = i;
		(void)snprintf(expected, sizeof(expected),
		    "worker: 3: cannot start the %s process: %s\n", names[i % 2],
		    strerror(EAGAIN));
		expect_end_("exit 0", 1, expected);
	}
	process_libc.fork = saved_process.fork;

	num_pipes = 2;
	worker_libc.pipe = pipe_some_;
	(void)snprintf(expected, sizeof(expected), "worker: 3: pipe: %s\n",
	    strerror(EMFILE));
	expect_end_("", 1, expected);
	worker_libc.pipe = saved_worker.pipe;

	process_libc.socketpair = socketpair_some_;
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: socketpair: %s\n", strerror(EMFILE));
	for (i = 0; i < 2; i++) {
		num_channels = 4 + i;
		expect_end_("", 1, expected);
	}
}
END_TEST

static int
open_some_(const char *path, int flags, ...)
{
	if (0 < num_opens--)
		return (open(path, flags));
	errno = open_error;

	return (-1);
}

static long
sysconf_(int name)
{
	ck_assert_int_eq(name, _SC_OPEN_MAX);

	return (files_allowed);
}

static void
expect_files_(int opens, const char *expected)
{
	const int	num_fds = open_fds_();

	(void)unlink(LOG);
	num_opens = opens;
	num_forks = 0;
	ck_assert_int_eq(start_worker_(self, many_names), 1);
	ck_assert_int_eq(open_fds_(), num_fds);
	expect_logged_(expected);
}

START_TEST(test_streamer_too_few_files)
{
	static const struct {
		size_t	num, num_reencoded, num_configured, num_programmes;
		int	num_files;
	}		setups[] = {
		{ 1, 0, 1, 1, 7 },
		{ 1, 1, 1, 1, 7 },
		{ 5, 5, 5, 1, 11 },
		{ 7, 5, 7, 1, 13 },
		{ 7, 7, 7, 1, 14 },
		{ 7, 7, 9, 1, 13 },
		{ 8, 0, 8, 1, 14 },
		{ 8, 7, 8, 1, 15 },
		{ 8, 8, 8, 1, 16 },
		{ 2, 2, 2, 2, 10 },
		{ 9, 9, 9, 2, 17 }
	};
	const int	needed = setups[_i].num_files;
	char		expected[256];
	cfg_encoder_t	reader;
	size_t		i;

	reader = cfg_encoder_list_get(cfg_get_encoders(), "reader");
	ck_assert_int_eq(cfg_encoder_add_match(reader, cfg_get_encoders(),
	    ".ogg", NULL), 0);
	for (i = 0; i < setups[_i].num_configured; i++)
		configure_stream_(many_names[i],
		    i < setups[_i].num_reencoded ? "E" : "reader", "cat");
	num_streams = setups[_i].num;
	num_programmes = setups[_i].num_programmes;
	util_libc.open = open_some_;
	streamer_libc.sysconf = sysconf_;
	process_libc.fork = fork_once_;

	open_error = EMFILE;
	files_allowed = 100;
	for (i = 0; i < 2; i++) {
		(void)snprintf(expected, sizeof(expected),
		    "worker: 3: this configuration needs %d open files, but "
		    "only 100 are allowed\n", 100 + (0 == i ? needed : 1));
		expect_files_(0 == i ? 0 : needed - 1, expected);
	}
	files_allowed = -1;
	for (i = 0; i < 2; i++) {
		(void)snprintf(expected, sizeof(expected),
		    "worker: 3: cannot open %d files: %s\n", needed,
		    strerror(open_error));
		expect_files_(needed - 1, expected);
		open_error = ENFILE;
		files_allowed = 100;
	}
	(void)snprintf(expected, sizeof(expected),
	    "worker: 3: cannot start the intake process: %s\n",
	    strerror(EAGAIN));
	expect_files_(needed, expected);
	ck_assert_int_eq(num_opens, 0);
}
END_TEST

static void
start_alone_(struct child *c, const char *what, const char *fd)
{
	const char	*const args[] = { fd, "config", NULL };

	ck_assert_int_eq(fcntl(control[0], F_SETFD, 0), 0);
	ck_assert_int_eq(setenv(ROLE_ENV, what, 1), 0);
	(void)unlink(LOG);
	(void)fflush(NULL);
	ck_assert_int_eq(child_start(c, self, "intake", "-I", args,
	    STDIN_FILENO), 0);
	imsgbuf_allow_fdpass(&c->channel);
}

static void
start_with_peers_(struct child *c, int num)
{
	start_alone_(c, "", worker_args[5]);
	cfg_msg_compose(&c->channel);
	for (; 0 < num; num--)
		child_send(&c->channel, STREAMER_PEER, 2, dup(STDIN_FILENO),
		    "s", 2);
	ck_assert_int_eq(imsgbuf_flush(&c->channel), 0);
}

START_TEST(test_streamer_init_fails)
{
	const char	unread[] = "intake: 3: cannot read the settings\n";
	struct child	c;
	int		empty[2], i;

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

	configure_servers_();
	ck_assert_int_eq(pipe(empty), 0);
	ck_assert_int_eq(close(empty[1]), 0);
	cfg_stream_set_password_fd(cfg_stream_list_find(cfg_get_streams(),
	    CFG_DEFAULT), empty[0]);
	start_alone_(&c, "", worker_args[5]);
	cfg_msg_compose_stream(&c.channel, CFG_DEFAULT);
	child_send(&c.channel, STREAMER_PEER, 1, dup(STDIN_FILENO), "s", 2);
	ck_assert_int_eq(child_end(&c), 5);
	expect_logged_(unread);

	for (i = 0; i < 2; i++) {
		start_with_peers_(&c, i);
		ck_assert_int_eq(child_end(&c), 5);
		expect_logged_(unread);

		start_with_peers_(&c, i);
		child_send(&c.channel, STREAMER_PEER, 2, -1, "s", 2);
		ck_assert_int_eq(child_end(&c), 5);
		expect_logged_(unread);

		start_with_peers_(&c, i);
		child_send(&c.channel, STREAMER_STARTED, 2, dup(STDIN_FILENO),
		    "s", 2);
		ck_assert_int_eq(child_end(&c), 5);
		expect_logged_(unread);
	}
}
END_TEST

static void
configure_stream_(const char *stream, const char *name, const char *command)
{
	cfg_encoder_t	e = cfg_encoder_list_get(cfg_get_encoders(), name);
	cfg_stream_t	s = cfg_stream_list_get(cfg_get_streams(), stream);

	ck_assert_int_eq(cfg_encoder_set_program(e, cfg_get_encoders(),
	    command, NULL), 0);
	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(), name,
	    NULL), 0);
}

static void
configure_(const char *command)
{
	cfg_decoder_t	d = cfg_decoder_list_get(cfg_get_decoders(), "D");
	FILE		*file = fopen(TRACK, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fputs("content", file), 0);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert_int_eq(cfg_decoder_set_program(d, cfg_get_decoders(),
	    "cat @T@", NULL), 0);
	ck_assert_int_eq(cfg_decoder_add_match(d, cfg_get_decoders(), ".txt",
	    NULL), 0);
	configure_stream_(CFG_DEFAULT, "E", command);
	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
}

START_TEST(test_streamer_reencode)
{
	configure_("cat");
	expect_end_("tracks", 0,
	    RUNNING "cat\nintake: 3: content, running\n"
	    RUNNING "cat\nintake: 3: content, running\n");

	configure_("cat; exec >&-; sleep 0.2; echo >" MARKER);
	expect_end_("tracks", 0,
	    RUNNING "cat; exec >&-; sleep 0.2; echo >" MARKER
	    "\nintake: 3: content, ended\n"
	    RUNNING "cat; exec >&-; sleep 0.2; echo >" MARKER
	    "\nintake: 3: content, ended\n");
}
END_TEST

START_TEST(test_streamer_encoder_reads_files)
{
	cfg_encoder_list_t	encoders = cfg_get_encoders();

	configure_("cat @T@");
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "E"), encoders, ".txt", NULL), 0);
	expect_end_("encoder alone", 0, DECODING
	    "intake: 3: content, running\n");
}
END_TEST

START_TEST(test_streamer_encoder_without_input)
{
	char	expected[256];

	configure_("echo >" MARKER);
	(void)snprintf(expected, sizeof(expected), "intake: 6: running command: "
	    "echo >" MARKER "\nintake: 3: execution error: echo >" MARKER
	    ": %s\n", strerror(EMFILE));
	expect_end_("encoder without input", 0, expected);
	ck_assert_int_eq(access(MARKER, F_OK), -1);
	ck_assert_int_eq(errno, ENOENT);
}
END_TEST

START_TEST(test_streamer_live)
{
	cfg_intake_t	i = cfg_intake_list_get(cfg_get_intakes(),
			    CFG_DEFAULT);
	cfg_decoder_t	d;
	char		expected[256];

	configure_("cat");
	d = cfg_decoder_list_get(cfg_get_decoders(), "live");
	ck_assert_int_eq(cfg_decoder_set_program(d, cfg_get_decoders(),
	    "echo >" MARKER "; cat", NULL), 0);
	expect_end_("live", 1, INVALID);

	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "stdin",
	    NULL), 0);
	expect_end_("live", 0, "intake: 6: running command: echo >" MARKER
	    "; cat\nintake: 6: running command: cat\n"
	    "intake: 3: content, ended\n");
	(void)snprintf(expected, sizeof(expected), "intake: 6: running command:"
	    " echo >" MARKER "; cat\nintake: 3: execution error: echo >" MARKER
	    "; cat: %s\n", strerror(EMFILE));
	expect_end_("live without input", 0, expected);
	ck_assert_int_eq(access(MARKER, F_OK), -1);
	ck_assert_int_eq(errno, ENOENT);
	expect_end_("request valid", 1, INVALID);
	expect_end_("request encode valid", 1, INVALID);
}
END_TEST

START_TEST(test_streamer_encoders)
{
	configure_("printf one; exit 1");
	configure_stream_("second", "E2", "printf two; exit 2");
	configure_stream_("third", "E3", "printf three; exit 3");
	num_streams = 3;
	expect_end_("encoders", 0,
	    "intake: 6: running command: printf one; exit 1\n"
	    "intake: 6: running command: printf two; exit 2\n"
	    "intake: 6: running command: printf three; exit 3\n"
	    "intake: 3: one, 1\nintake: 3: two, 2\nintake: 3: three, 3\n");
}
END_TEST

/* A ksh keeps a copy of what it closes until it runs another program. */
START_TEST(test_streamer_encoder_closes_input)
{
	configure_("exec <&-; exec sh -c 'echo x; exec cat /dev/zero'");
	ck_assert_int_eq(cfg_set_program_verbosity(0, NULL), 0);
	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	expect_end_("closes input", 0, "");
}
END_TEST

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
	expect_end_("let go", 0, RUNNING LINGERS "\n" RUNNING LINGERS "\n"
	    RUNNING LINGERS "\n" RUNNING LINGERS "\n");
}
END_TEST

/* Programs end when nobody reads their output any more, as after a skip. */
START_TEST(test_streamer_reencode_skipped)
{
	configure_("cat; cat /dev/zero");
	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	expect_end_("tracks", 0,
	    RUNNING "cat; cat /dev/zero\nintake: 3: content,"
	    " running\n"
	    RUNNING "cat; cat /dev/zero\nintake: 3: content,"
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
	    RUNNING "cat\nintake: 3: content, running\n");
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

START_TEST(test_streamer_programs_intake)
{
	const char	name[] = "it's \"$HOME\" = \\ Radio";
	const char	named[] = "IT'S \"$home\" = \\ radio";
	cfg_intake_t	i;

	ck_assert_int_eq(setenv("EZSTREAM_INTAKE", "outer", 1), 0);
	configure_queries_("echo \"$EZSTREAM_INTAKE\"");
	write_program_(PLAYLIST, "echo \"$EZSTREAM_INTAKE\"", 0700);
	expect_end_("query", 0, "intake: 3: default|, 0\n");
	expect_end_("pick", 0, "intake: 3: default|, 0\n");

	i = cfg_intake_list_get(cfg_get_intakes(), name);
	ck_assert_int_eq(cfg_intake_set_type(i, cfg_get_intakes(), "program",
	    NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(i, cfg_get_intakes(),
	    PLAYLIST, NULL), 0);
	ck_assert_int_eq(cfg_stream_set_intake(cfg_stream_list_find(
	    cfg_get_streams(), CFG_DEFAULT), cfg_get_streams(), named, NULL),
	    0);
	expect_end_("query", 0,
	    "intake: 3: it's \"$HOME\" = \\ Radio|, 0\n");
	expect_end_("pick", 0,
	    "intake: 3: it's \"$HOME\" = \\ Radio|, 0\n");

	configure_(NOTE_INTAKE);
	expect_end_("tracks", 0,
	    RUNNING NOTE_INTAKE "\nintake: 3: outer, running\n"
	    RUNNING NOTE_INTAKE "\nintake: 3: outer, running\n");
	ck_assert_int_eq(unsetenv("EZSTREAM_INTAKE"), 0);
}
END_TEST

START_TEST(test_streamer_query_output)
{
	configure_queries_("echo text; cat /dev/zero 2>/dev/null; exit 0");
	expect_end_("query", 0, "intake: 3: text|, 0\n");
	configure_queries_("exit 0");
	expect_end_("query", 0, "intake: 3: , 0\n");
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

START_TEST(test_streamer_tags)
{
	const char	*tags = SRCDIR "/test01-artist+album+title.ogg";
	char		 what[PATH_MAX], expected[PATH_MAX];

	(void)snprintf(what, sizeof(what), "tags %s", tags);
	(void)snprintf(expected, sizeof(expected),
	    "intake: 3: %s: test title\n", tags);
	expect_end_(what, 0, expected);
	expect_end_("tags raise 9", 0, "intake: 3: raise 9: signal 9\n");
	process_libc.fork = fork_once_;
	num_forks = 2;
	(void)snprintf(expected, sizeof(expected),
	    "intake: 3: %s: %s\n", tags, strerror(EAGAIN));
	expect_end_(what, 0, expected);
}
END_TEST

START_TEST(test_streamer_tags_let_go)
{
	configure_queries_("echo $$ >>" PIDS "; echo $PPID >>" PIDS
	    "; exec sleep 60");
	expect_end_("let tags go", 0,
	    "intake: 3: " SRCDIR "/test15-title.ogg: test title\n");
}
END_TEST

START_TEST(test_streamer_reencode_fails)
{
	char	expected[512];

	configure_("cat");
	process_libc.fork = fork_once_;
	num_forks = 2;
	(void)snprintf(expected, sizeof(expected), DECODING
	    "intake: 3: execution error: cat '" TRACK "': %s\n",
	    strerror(EAGAIN));
	expect_end_("failed", 0, expected);
	num_forks = 3;
	(void)snprintf(expected, sizeof(expected), RUNNING "cat\n"
	    "intake: 3: execution error: cat: %s\n", strerror(EAGAIN));
	expect_end_("failed", 0, expected);
}
END_TEST

START_TEST(test_streamer_reencode_long_metadata)
{
	configure_("cat");
	expect_end_("long", 0, RUNNING "cat\nintake: 3: content, running\n");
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
	expect_end_("request tags empty", 1, INVALID);
	expect_end_("request tags unterminated", 1, INVALID);
	expect_end_("request type", 1, INVALID);
	expect_end_("request empty", 1, INVALID);
	expect_end_("request damaged", 1, INVALID);
	expect_end_("request nameless", 1, INVALID);
	expect_end_("request encode empty", 1, INVALID);
	expect_end_("request encode damaged", 1, INVALID);
	expect_end_("request encode nameless", 1, INVALID);
	expect_end_("request encode unknown stream", 1, INVALID);

	/* Such an encoder has no use for a decoder. */
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(
	    cfg_get_encoders(), "E"), cfg_get_encoders(), ".txt", NULL), 0);
	expect_end_("request valid", 1, INVALID);

	s = cfg_stream_list_find(cfg_get_streams(), CFG_DEFAULT);
	ck_assert_int_eq(cfg_stream_set_encoder(s, cfg_get_streams(),
	    "missing", NULL), 0);
	expect_end_("request valid", 1, INVALID);
	expect_end_("request encode valid", 1, INVALID);

	num_streams = 2;
	expect_end_("request encode last stream", 1, INVALID);
	configure_stream_("second", "E2", "sleep 60");
	expect_end_("request encode valid", 1, INVALID);
	expect_end_("decodes", 0, DECODING);
	num_streams = 1;
	ck_assert_int_eq(cfg_init(), 0);
	expect_end_("request valid", 1, INVALID);
	(void)cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);
	expect_end_("request valid", 1, INVALID);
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
	ck_assert_int_eq(start_worker_(self, stream_names), 1);
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &saved), 0);
	(void)snprintf(expected, sizeof(expected), "worker: 3: pipe: %s\n",
	    strerror(EMFILE));
	expect_logged_(expected);
}
END_TEST

/*
 * Two events in every order, each of them either at once or after the worker
 * has dealt with the first one.
 */
enum event {
	EVENT_QUERY,
	EVENT_DECODER,
	EVENT_ENCODER,
	EVENT_SECOND_ENCODER,
	EVENT_QUERY_ENDS,
	EVENT_DECODER_ENDS,
	EVENT_ENCODER_ENDS,
	EVENT_SECOND_ENCODER_ENDS,
	EVENT_OLD_ENDS,
	EVENT_INTAKE_WAITS,
	EVENT_STREAM_WAITS,
	EVENT_SECOND_WAITS,
	EVENT_TAGS,
	EVENT_LET_GO,
	EVENT_SIGNAL,
	EVENT_FINISHED,
	EVENT_INTAKE_GIVES_UP,
	EVENT_STREAM_GIVES_UP,
	EVENT_SECOND_GIVES_UP,
	EVENT_INTAKE_ENDS,
	EVENT_STREAM_ENDS,
	EVENT_SECOND_ENDS,
	EVENT_INTAKE_FAILS,
	EVENT_INTAKE_DIES,
	EVENT_INTAKE_ERRS,
	EVENT_STREAM_FAILS,
	EVENT_STREAM_DIES,
	EVENT_STREAM_ERRS,
	EVENT_SECOND_FAILS,
	EVENT_SECOND_DIES,
	EVENT_SECOND_ERRS,
	EVENT_CONTROL_ENDS,
	NUM_EVENTS
};

#define NUM_LASTING	((int)EVENT_INTAKE_FAILS)
#define NUM_OLD 	3	/* of one stream, one of each */
#define MAX_EVENTS	8
#define MAX_PROGRAMS	(NUM_PROGRAMS * NUM_FIFOS * 2)
#define OTHER(event)	(NUM_EVENTS + (int)(event))
#define COLLECT_MS	10000

/* The processes are numbered in the order of their start. */
static const struct {
	int		 who;
	const char	*order;
	int		 status;
	const char	*fault;
} ends[] = {
	{ 0, "exit 0", 0, NULL },
	{ 1, "exit 0", 0, NULL },
	{ 2, "exit 0", 0, NULL },
	{ 0, "exit 4", 4, NULL },
	{ 0, "raise", 1, SIGNAL },
	{ 0, "noise", 1, NO_MESSAGE },
	{ 1, "exit 5", 5, NULL },
	{ 1, "raise", 1, SIGNAL },
	{ 1, "noise", 1, NO_MESSAGE },
	{ 2, "exit 6", 6, NULL },
	{ 2, "raise", 1, SIGNAL },
	{ 2, "noise", 1, NO_MESSAGE }
};

static const char *const	waits[NUM_PROCESSES] = {
	"a file", "a server", "a socket", "a drive"
};

struct model_programme {
	int		 first;
	int		 num_processes;
	int		 is_late;
	int		 is_over;
	int		 has_given_up;
	long		 finished_s;
	int		 num_kinds;
	int		 num_asked[NUM_PROGRAMS];
	int		 has_ended[NUM_PROGRAMS][NUM_FIFOS];
	int		 query_reads_tags[NUM_FIFOS];
	int		 last_query_let_go;
};

static struct {
	int		 orders[NUM_PROCESSES][2];
	int		 reply[2];
	int		 fifos[NUM_PROGRAMS][2 * NUM_FIFOS][2];

	struct model_programme	 programmes[2];
	int		 num_programmes;

	int		 events[MAX_EVENTS];
	int		 num_events;
	int		 num_done;
	int		 at_once;	/* the number of the event, or 0 */

	int		 num_processes;
	int		 is_alive[NUM_PROCESSES];
	int		 is_waiting[NUM_PROCESSES];
	int		 is_due;
	long		 now_s;
	int		 seconds_passed;
	int		 seconds_away;	/* before both events are seen */
	int		 seconds_between;
	char		 warnings[256];
	int		 has_control;
	int		 num_signals;
	int		 all_killed;
	int		 failures[2];	/* in ends */
	char		 logged[2][128];
	int		 num_failures;

	/* First ezstream's own processes, and then the programs. */
	pid_t		 pids[NUM_PROCESSES + MAX_PROGRAMS];
	int		 num_pids;
	int		 kinds[MAX_PROGRAMS];
	int		 owners[MAX_PROGRAMS];
} model;

static pid_t
model_fork_(void)
{
	const pid_t	pid = fork();

	if (0 < pid)
		model.pids[model.num_pids++] = pid;

	return (pid);
}

static int
model_clock_gettime_(clockid_t id, struct timespec *ts)
{
	ck_assert_int_eq((int)id, (int)CLOCK_MONOTONIC);
	ts->tv_sec = (time_t)model.now_s;
	ts->tv_nsec = 0;

	return (0);
}

static int
model_is_tags_(pid_t pid)
{
	const struct model_programme	*p;
	int				 i, number[2] = { 0, 0 }, owner;

	for (i = 0; i < model.num_pids - model.num_processes; i++) {
		if (STREAMER_QUERY != model.kinds[i])
			continue;
		owner = model.owners[i];
		p = &model.programmes[owner];
		if (pid == model.pids[model.num_processes + i])
			return (p->query_reads_tags[number[owner]]);
		number[owner]++;
	}

	return (0);
}

static int
model_kill_(pid_t pid, int sig)
{
	int	i;

	ck_assert_int_eq(sig, SIGKILL);
	if (model_is_tags_(pid))
		return (kill(pid, sig));
	ck_assert_int_eq((int)pid, 0);
	ck_assert(!model.has_control);
	for (i = 0; !model.all_killed && i < model.num_processes; i++) {
		if (model.is_alive[i])
			(void)kill(model.pids[i], SIGKILL);
	}
	model.all_killed = 1;

	return (0);
}

static void
model_order_(int to, const char *what)
{
	const int	is_two = 1 < model.num_programmes;
	const int	slot = is_two && 2 <= to ? 2 + OTHER_INTAKE - to : to;
	char		order[ORDER_SIZE] = "";

	(void)snprintf(order, sizeof(order), "%s", what);
	ck_assert_int_eq((int)write(model.orders[slot][1], order,
	    sizeof(order)), (int)sizeof(order));
}

static int
model_find_program_(int owner, int kind, pid_t *pid)
{
	int	i, num = 0;

	for (i = 0; i < model.num_pids - model.num_processes; i++) {
		if (owner == model.owners[i] && kind == model.kinds[i]) {
			*pid = model.pids[model.num_processes + i];
			num++;
		}
	}

	return (num - 1);
}

static void
model_wait_(pid_t pid)
{
	siginfo_t	info;

	while (0 > waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT))
		ck_assert_int_eq(errno, EINTR);
}

static void
model_wait_for_reply_(void)
{
	char	c;

	while (1 != read(model.reply[0], &c, 1))
		ck_assert_int_eq(errno, EINTR);
}

static void
model_end_program_(int owner, int kind, int number, pid_t pid)
{
	struct model_programme	*const p = &model.programmes[owner];
	const int		 fifo = owner * NUM_FIFOS + number;

	if (0 > number || p->has_ended[kind][number])
		return;
	ck_assert_int_eq((int)write(model.fifos[kind][fifo][1], "\n", 1), 1);
	p->has_ended[kind][number] = 1;
	model_wait_(pid);
}

static void
model_let_query_go_(struct model_programme *p)
{
	const int	last = p->num_asked[STREAMER_QUERY] - 1;

	if (0 <= last && p->query_reads_tags[last])
		p->has_ended[STREAMER_QUERY][last] = 1;
}

static void
model_ask_(int owner, int kind, int is_tags)
{
	const char		*names[] = {
		"query ", "decoder", "encoder", "second"
	};
	struct model_programme	*const p = &model.programmes[owner];
	const int		 number = p->num_asked[kind];
	char			 order[ORDER_SIZE];
	int			 i, num = 0;

	if (STREAMER_QUERY == kind) {
		model_let_query_go_(p);
		p->query_reads_tags[number] = is_tags;
		p->last_query_let_go = 0;
	}

	for (i = 0; i < NUM_PROGRAMS; i++)
		num += model.programmes[0].num_asked[i] +
		    model.programmes[1].num_asked[i];
	model.kinds[num] = kind;
	model.owners[num] = owner;
	(void)snprintf(order, sizeof(order), "%s", names[kind]);
	if (STREAMER_QUERY == kind)
		(void)snprintf(order, sizeof(order), "%s%d",
		    is_tags ? "tags " : names[kind],
		    is_tags ? owner * NUM_FIFOS + number : number);
	p->num_asked[kind]++;
	model_order_(p->first, order);
	model_wait_for_reply_();
}

static void
model_expect_failure_(const struct model_programme *p, int end)
{
	const char	*const intakes[] = { CFG_DEFAULT, "other" };
	const int	 who = ends[end].who;
	const int	 number = (int)(p - model.programmes);
	const int	 noise_hides_input = 0 < model.at_once &&
			    0 == strcmp(ends[end].order, "noise");
	const int	 has_input = model.is_waiting[p->first + who] &&
			    !noise_hides_input;
	char		*const line = model.logged[model.num_failures];

	line[0] = '\0';
	if (NULL != ends[end].fault)
		(void)snprintf(line, sizeof(model.logged[0]),
		    "worker: 3: %s: %s: process %s%s%s%s\n",
		    0 == who ? "intake" : "stream",
		    0 == who ? intakes[number] : stream_names[number + who - 1],
		    ends[end].fault, has_input ? "; last input: " : "",
		    has_input ? waits[p->first + who] : "",
		    has_input ? ", server" : "");
	model.failures[model.num_failures++] = end;
}

/* The numbers of these events are in the order of what ends. */
static void
model_end_process_(const struct model_programme *p, int end)
{
	const int	who = p->first + ends[end].who;

	if (!model.is_alive[who])
		return;
	model_order_(who, ends[end].order);
	if (0 == strcmp(ends[end].order, "noise"))
		model_wait_for_reply_();
	else
		model_wait_(model.pids[who]);
	model.is_alive[who] = 0;
	if (0 != ends[end].status)
		model_expect_failure_(p, end);
}

/* A program that is just being started has it open, too. */
static void
model_end_control_(void)
{
	struct pollfd	fds;

	ck_assert_int_eq(close(control[1]), 0);
	model.has_control = 0;
	fds.fd = worker_signals_fd();
	fds.events = POLLHUP;
	while (0 > poll(&fds, 1, -1))
		ck_assert_int_eq(errno, EINTR);
}

static void
model_do_(int numbered)
{
	const int		 owner = numbered / NUM_EVENTS;
	const enum event	 event = (enum event)(numbered % NUM_EVENTS);
	const int		 kind = (int)event % NUM_PROGRAMS;
	struct model_programme	*const p = &model.programmes[owner];
	const int		 has_intake = model.is_alive[p->first];
	int			 who, number;
	pid_t			 pid = 0;
	char			 order[ORDER_SIZE];

	switch (event) {
	case EVENT_QUERY:
	case EVENT_DECODER:
	case EVENT_ENCODER:
	case EVENT_SECOND_ENCODER:
		if (has_intake)
			model_ask_(owner, kind, 0);
		break;
	case EVENT_TAGS:
		if (has_intake)
			model_ask_(owner, STREAMER_QUERY, 1);
		break;
	case EVENT_LET_GO:
		if (!has_intake)
			break;
		model_order_(p->first, "let go");
		model_wait_for_reply_();
		model_let_query_go_(p);
		p->last_query_let_go = 1;
		break;
	case EVENT_QUERY_ENDS:
	case EVENT_DECODER_ENDS:
	case EVENT_ENCODER_ENDS:
	case EVENT_SECOND_ENCODER_ENDS:
		number = model_find_program_(owner, kind, &pid);
		model_end_program_(owner, kind, number, pid);
		break;
	case EVENT_CONTROL_ENDS:
		model_end_control_();
		break;
	case EVENT_SIGNAL:
		if (!model.has_control)
			break;
		ck_assert_int_eq(worker_send_signal(control[1], SIGUSR1), 0);
		model.num_signals++;
		break;
	case EVENT_INTAKE_WAITS:
	case EVENT_STREAM_WAITS:
	case EVENT_SECOND_WAITS:
		who = p->first + (int)event - (int)EVENT_INTAKE_WAITS;
		if (!model.is_alive[who])
			break;
		(void)snprintf(order, sizeof(order), "waits %s", waits[who]);
		model_order_(who, order);
		model_wait_for_reply_();
		model.is_waiting[who] = 1;
		break;
	case EVENT_FINISHED:
		if (!has_intake)
			break;
		model_order_(p->first, "finish 0");
		model_wait_for_reply_();
		p->finished_s = model.now_s;
		break;
	case EVENT_INTAKE_GIVES_UP:
	case EVENT_STREAM_GIVES_UP:
	case EVENT_SECOND_GIVES_UP:
		who = p->first + (int)event - (int)EVENT_INTAKE_GIVES_UP;
		if (!model.is_alive[who])
			break;
		model_order_(who, "finish 1");
		model_wait_for_reply_();
		p->has_given_up = 1;
		if (EVENT_INTAKE_GIVES_UP == event)
			p->finished_s = model.now_s;
		break;
	case EVENT_OLD_ENDS:
		if (NUM_OLD >= model.num_pids - model.num_processes)
			break;
		for (number = 0; number < NUM_OLD; number++)
			model_end_program_(0, model.kinds[number], 0,
			    model.pids[model.num_processes + number]);
		break;
	default:
		model_end_process_(p, (int)event - (int)EVENT_INTAKE_ENDS);
		break;
	}
}

static char
model_state_(const struct model_programme *p, int kind)
{
	const int	last = p->num_asked[kind] - 1;

	if (0 > last || (STREAMER_QUERY == kind && p->last_query_let_go))
		return ('-');

	return (p->has_ended[kind][last] ? 'e' : 'r');
}

/* SIGCHLD may come a moment after the end of a program. */
static int
model_is_collected_(void)
{
	siginfo_t	info;
	int		i, num[2][NUM_PROGRAMS] = { { 0 }, { 0 } };
	int		owner, kind, number;

	for (i = 0; i < model.num_pids - model.num_processes; i++) {
		owner = model.owners[i];
		kind = model.kinds[i];
		number = num[owner][kind]++;
		if (model.programmes[owner].has_ended[kind][number] &&
		    0 == waitid(P_PID,
		    (id_t)model.pids[model.num_processes + i], &info,
		    WEXITED | WNOWAIT | WNOHANG))
			return (0);
	}

	return (1);
}

static void
model_check_programs_(const struct model_programme *p)
{
	char	text[NUM_PROGRAMS + 1];
	int	i;

	model_order_(p->first, "report");
	ck_assert_int_eq((int)read(model.reply[0], text, sizeof(text)),
	    p->num_kinds + 1);
	for (i = 0; i < p->num_kinds; i++)
		ck_assert_int_eq(text[i], model_state_(p, i));
	ck_assert_int_eq(text[p->num_kinds], '0' + model.num_signals);
}

static void
model_expect_warning_(const char *how, const char *what)
{
	const size_t	len = strlen(model.warnings);

	(void)snprintf(&model.warnings[len], sizeof(model.warnings) - len,
	    "worker: 4: %s for %s\n", how, what);
}

/* Whoever has ended doesn't wait. If nobody does, they wait for each other. */
static int
model_is_running_(const struct model_programme *p)
{
	int	i;

	for (i = 0; i < p->num_processes; i++) {
		if (model.is_alive[p->first + i])
			return (1);
	}

	return (0);
}

static int
model_is_finishing_(const struct model_programme *p)
{
	return (0 <= p->finished_s && !p->is_over && model_is_running_(p));
}

static int
model_be_late_(void)
{
	const char		*how[] = {
		"still waiting", "waited 10 seconds"
	};
	struct model_programme	*p;
	int			 i, n, who, num, num_late = 0;

	for (i = 0; i < model.num_programmes; i++) {
		p = &model.programmes[i];
		num_late += model_is_running_(p) && !p->is_late;
	}
	if (0 == num_late)
		return (0);
	for (i = 0; i < 2 * model.num_programmes; i++) {
		p = &model.programmes[i % model.num_programmes];
		if (!model_is_running_(p))
			continue;
		num = 0;
		for (n = 0; n < p->num_processes; n++) {
			who = p->first + n;
			if (!model.is_alive[who] || !model.is_waiting[who])
				continue;
			model_expect_warning_(how[i / model.num_programmes],
			    waits[who]);
			num++;
		}
		if (0 == num)
			model_expect_warning_(how[i / model.num_programmes],
			    "the next track");
		p->is_late = 1;
	}
	model.now_s += 10 - model.seconds_passed;

	return (1);
}

static int
model_be_over_(void)
{
	struct model_programme	*p;
	size_t			 len;
	int			 i, n;

	for (n = 0; n < model.num_programmes; n++) {
		p = &model.programmes[n];
		if (!model_is_finishing_(p))
			continue;
		p->is_over = model.is_due = 1;
		model.now_s = p->finished_s + STREAMER_LAG_S;
		model.seconds_passed = STREAMER_LAG_S;
		if (0 < model.seconds_between)
			model_expect_warning_("still waiting",
			    waits[STREAMER_STREAM]);
		for (i = STREAMER_STREAM; i < p->num_processes; i++) {
			len = strlen(model.warnings);
			if (model.is_alive[p->first + i])
				(void)snprintf(&model.warnings[len],
				    sizeof(model.warnings) - len,
				    NOT_DONE("%s"),
				    stream_names[n + i - STREAMER_STREAM]);
		}
	}

	return (model.is_due);
}

static void
model_give_up_(void)
{
	const struct model_programme	*p;
	int				 i, n;

	model.is_due = 0;
	for (n = 0; n < model.num_programmes; n++) {
		p = &model.programmes[n];
		for (i = 0; p->is_over && i < p->num_processes; i++)
			model.is_alive[p->first + i] = 0;
	}
}

static int
model_timeout_(void)
{
	const struct model_programme	*p;
	int				 n, left, least = -1;

	for (n = 0; n < model.num_programmes; n++) {
		p = &model.programmes[n];
		if (!model_is_running_(p))
			continue;
		left = p->is_late ? -1 : 10 - model.seconds_passed;
		if (model_is_finishing_(p)) {
			left -= model.seconds_between;
			if (STREAMER_LAG_S < left)
				left = STREAMER_LAG_S;
		}
		if (0 <= left && (0 > least || left < least))
			least = left;
	}

	return (0 > least ? -1 : 1000 * least);
}

static int
model_poll_(struct pollfd *fds, nfds_t num, int timeout)
{
	const struct model_programme	*p;
	int				 ret, n, end;

	while (0 >= (ret = poll(fds, num, 0))) {
		if (0 > ret)
			continue;
		ck_assert_int_eq(model.num_failures, 0);
		ck_assert(model.has_control);
		if (!model_is_collected_()) {
			ck_assert_int_ne(poll(fds, num, COLLECT_MS), 0);
			continue;
		}
		for (n = 0; n < model.num_programmes; n++) {
			p = &model.programmes[n];
			if (model.is_alive[p->first])
				model_check_programs_(p);
		}
		if (model.is_due) {
			ck_assert_int_eq(timeout, 0);
			model_give_up_();
			return (0);
		}
		ck_assert_int_eq(timeout, model_timeout_());
		if (model.num_done == model.num_events) {
			if (model_be_over_() || model_be_late_())
				return (0);
			for (n = 0; n < model.num_programmes; n++) {
				p = &model.programmes[n];
				for (end = 0; end < p->num_processes; end++)
					model_end_process_(p, end);
			}
			continue;
		}
		if (model.num_done == model.num_events - 1)
			model.now_s += model.seconds_between;
		model_do_(model.events[model.num_done++]);
		if (0 < model.at_once && model.at_once == model.num_done) {
			model_do_(model.events[model.num_done++]);
			model.now_s += model.seconds_away;
		}
	}

	return (ret);
}

static void
model_restore_control_(void)
{
	int	fds[2];

	if (model.has_control)
		return;
	ck_assert_int_eq(worker_pipe(fds), 0);
	ck_assert_int_eq(dup2(fds[0], control[0]), control[0]);
	ck_assert_int_eq(fcntl(control[0], F_SETFD, FD_CLOEXEC), 0);
	ck_assert_int_eq(close(fds[0]), 0);
	control[1] = fds[1];
}

static void
model_end_programs_(void)
{
	siginfo_t	info;
	pid_t		pid;
	int		i, num[2][NUM_PROGRAMS] = { { 0 }, { 0 } };
	int		owner, kind;

	for (i = 0; i < model.num_pids - model.num_processes; i++) {
		owner = model.owners[i];
		kind = model.kinds[i];
		pid = model.pids[model.num_processes + i];
		model_end_program_(owner, kind, num[owner][kind]++, pid);
		if (model_is_tags_(pid) && 0 == waitid(P_PID, (id_t)pid,
		    &info, WEXITED | WNOWAIT | WNOHANG))
			(void)kill(pid, SIGKILL);
	}
	while (0 < waitpid(-1, NULL, 0))
		;
}

static int
model_is_right_(int ret, const char *logged)
{
	int	i, status = 0;

	if (model.all_killed)
		return (1);
	for (i = 0; i < model.num_failures; i++) {
		if (ends[model.failures[i]].status == ret &&
		    0 == strcmp(model.logged[i], logged))
			return (1);
	}

	for (i = 0; i < model.num_programmes; i++) {
		if (model_is_running_(&model.programmes[i]))
			return (0);
		status |= model.programmes[i].has_given_up;
	}

	return (0 == model.num_failures && status == ret &&
	    0 == strcmp(model.warnings, logged));
}

static void
try_events_(const int *before, int num_before, int first, int second,
    int at_once)
{
	struct model_programme	*p;
	int			 i, num, ret, num_fds = open_fds_();
	char			 logged[4096];

	memset(model.programmes, 0, sizeof(model.programmes));
	model.num_programmes = (int)num_programmes;
	model.num_processes = 0;
	for (i = 0; i < model.num_programmes; i++) {
		p = &model.programmes[i];
		num = 0 < i ? 1 : (int)num_streams - model.num_programmes + 1;
		p->first = model.num_processes;
		p->num_processes = 1 + num;
		p->num_kinds = (int)STREAMER_ENCODER + num;
		p->finished_s = -1;
		model.num_processes += p->num_processes;
	}
	for (i = 0; i < NUM_PROCESSES; i++)
		model.is_alive[i] = i < model.num_processes;
	memset(model.is_waiting, 0, sizeof(model.is_waiting));
	model.is_due = model.seconds_passed = 0;
	model.warnings[0] = '\0';
	for (i = 0; i < num_before; i++)
		model.events[i] = before[i];
	model.events[num_before] = first;
	model.events[num_before + 1] = second;
	model.num_events = num_before + 2;
	model.at_once = at_once ? num_before + 1 : 0;
	model.num_done = model.num_failures = model.num_pids = 0;
	model.has_control = 1;
	model.num_signals = 0;
	model.all_killed = 0;

	(void)unlink(LOG);
	(void)fflush(NULL);
	ret = start_worker_(self, stream_names);
	model_end_programs_();
	ck_assert_msg(model.has_control || model.all_killed,
	    "events %d, %d: control's end was missed", first, second);
	model_restore_control_();
	read_log_(logged, sizeof(logged));
	ck_assert_msg(model_is_right_(ret, logged),
	    "events %d, %d, at once %d: status %d, logged: %s", first,
	    second, at_once, ret, logged);
	ck_assert_int_eq(open_fds_(), num_fds);
}

/* Open at both ends, so that a line waits for its reader. */
static void
model_open_fifo_(const char *path, int fds[2])
{
	int	i;

	(void)unlink(path);
	ck_assert_int_eq(mkfifo(path, 0600), 0);
	fds[0] = open(path, O_RDONLY | O_NONBLOCK);
	fds[1] = open(path, O_WRONLY);
	for (i = 0; i < 2; i++) {
		ck_assert_int_ge(fds[i], 0);
		ck_assert_int_eq(fcntl(fds[i], F_SETFD, FD_CLOEXEC), 0);
	}
}

static void
model_name_fifo_(char *path, size_t size, int kind, int number)
{
	const char	*queries[] = { "artist", "album", "title", "" };
	const char	*intakes[] = { CFG_DEFAULT, "other" };

	if (STREAMER_DECODER == kind)
		(void)snprintf(path, size, DECODER_FIFO, number);
	else if (STREAMER_ENCODER == kind)
		(void)snprintf(path, size, ENCODER_FIFO, number);
	else if (STREAMER_QUERY == kind)
		(void)snprintf(path, size, QUERY_FIFO "%s%s",
		    intakes[number / NUM_FIFOS], queries[number % NUM_FIFOS]);
	else
		(void)snprintf(path, size, SECOND_FIFO, number);
}

static void
model_open_(void)
{
	char	text[64];
	int	i, kind, n;

	for (i = 0; i < MAX_PROGRAMS; i++) {
		kind = i / (2 * NUM_FIFOS);
		n = i % (2 * NUM_FIFOS);
		model_name_fifo_(text, sizeof(text), kind, n);
		model_open_fifo_(text, model.fifos[kind][n]);
	}
	for (i = 0; i < NUM_PROCESSES; i++) {
		ck_assert_int_eq(pipe(model.orders[i]), 0);
		ck_assert_int_eq(fcntl(model.orders[i][1], F_SETFD,
		    FD_CLOEXEC), 0);
	}
	ck_assert_int_eq(pipe(model.reply), 0);
	ck_assert_int_eq(fcntl(model.reply[0], F_SETFD, FD_CLOEXEC), 0);
	(void)snprintf(text, sizeof(text), "%d %d %d %d %d",
	    model.orders[0][0], model.orders[1][0], model.orders[2][0],
	    model.orders[3][0], model.reply[1]);
	ck_assert_int_eq(setenv(ORDERS_ENV, text, 1), 0);
}

static void
model_close_(void)
{
	char	path[64];
	int	i, kind, n;

	for (i = 0; i < MAX_PROGRAMS; i++) {
		kind = i / (2 * NUM_FIFOS);
		n = i % (2 * NUM_FIFOS);
		model_name_fifo_(path, sizeof(path), kind, n);
		(void)unlink(path);
		ck_assert_int_eq(close(model.fifos[kind][n][0]), 0);
		ck_assert_int_eq(close(model.fifos[kind][n][1]), 0);
	}
	for (i = 0; i < 2; i++) {
		for (kind = 0; kind < NUM_PROCESSES; kind++)
			ck_assert_int_eq(close(model.orders[kind][i]), 0);
		ck_assert_int_eq(close(model.reply[i]), 0);
	}
}

static int
is_about_second_(int event)
{
	return (EVENT_SECOND_ENCODER == event ||
	    EVENT_SECOND_ENCODER_ENDS == event ||
	    EVENT_SECOND_WAITS == event || EVENT_SECOND_GIVES_UP == event ||
	    EVENT_SECOND_ENDS == event ||
	    (EVENT_SECOND_FAILS <= event && EVENT_SECOND_ERRS >= event));
}

static int
is_request_(int event)
{
	return (EVENT_SECOND_ENCODER >= event || EVENT_TAGS == event);
}

/* The intake process waits for each answer. */
static int
can_be_at_once_(int first, int second)
{
	if (is_request_(second) || (EVENT_LET_GO == second &&
	    (EVENT_QUERY == first || EVENT_TAGS == first)))
		return (0);

	return (is_request_(first) || first < second);
}

static int
is_of_both_(int event)
{
	return (EVENT_CONTROL_ENDS == event || EVENT_SIGNAL == event);
}

static void
configure_pairs_(void)
{
	configure_queries_("read line <" QUERY_FIFO "$EZSTREAM_INTAKE$1");
	ck_assert_int_eq(cfg_decoder_set_program(cfg_decoder_list_get(
	    cfg_get_decoders(), "D"), cfg_get_decoders(),
	    "read line <@T@", NULL), 0);
	ck_assert_int_eq(cfg_encoder_set_program(cfg_encoder_list_get(
	    cfg_get_encoders(), "E"), cfg_get_encoders(),
	    "read line <@T@", NULL), 0);
	configure_stream_("second", "E2", "read line <@T@");
	ck_assert_int_eq(cfg_set_program_verbosity(0, NULL), 0);
	model_open_();
	ck_assert_int_eq(setenv(ROLE_ENV, "obey", 1), 0);
	ck_assert_int_eq(setenv(OTHER_ENV, "obey", 1), 0);
	stream_does_("obey");
	process_libc.fork = model_fork_;
	progress_libc.clock_gettime = model_clock_gettime_;
	streamer_libc.clock_gettime = model_clock_gettime_;
	streamer_libc.kill = model_kill_;
	streamer_libc.poll = model_poll_;
}

START_TEST(test_streamer_event_pairs)
{
	const int	before[2][MAX_EVENTS] = {
		{ EVENT_DECODER, EVENT_ENCODER, EVENT_QUERY,
		    EVENT_DECODER, EVENT_ENCODER, EVENT_TAGS },
		{ EVENT_DECODER, EVENT_ENCODER, EVENT_SECOND_ENCODER,
		    EVENT_QUERY, EVENT_SECOND_ENCODER }
	};
	const int	is_second = 2 <= _i;
	const int	num_before = 0 == _i % 2 ? 0 : is_second ? 5 : 6;
	int		first, second, num_fds = open_fds_();

	configure_pairs_();
	num_streams = is_second ? 2 : 1;
	for (first = 0; first < NUM_EVENTS; first++) {
		for (second = 0; second < NUM_EVENTS; second++) {
			if (is_second != (is_about_second_(first) ||
			    is_about_second_(second)))
				continue;
			if (first < NUM_LASTING)
				try_events_(before[is_second], num_before,
				    first, second, 0);
			if (can_be_at_once_(first, second))
				try_events_(before[is_second], num_before,
				    first, second, 1);
		}
	}
	model_close_();
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

START_TEST(test_streamer_two_event_pairs)
{
	const int	before[] = {
		EVENT_DECODER, EVENT_ENCODER, EVENT_QUERY,
		OTHER(EVENT_DECODER), OTHER(EVENT_ENCODER), OTHER(EVENT_QUERY)
	};
	int		first, second, num_fds = open_fds_();

	configure_pairs_();
	(void)configure_two_("program", "program");
	for (first = 0; first < NUM_EVENTS; first++) {
		for (second = 0; second < NUM_EVENTS; second++) {
			if (is_about_second_(first) ||
			    is_about_second_(second) || is_of_both_(second))
				continue;
			if (0 == _i && first < NUM_LASTING)
				try_events_(before, 6, first, OTHER(second),
				    0);
			if (1 == _i && second < NUM_LASTING)
				try_events_(before, 6, OTHER(second), first,
				    0);
			if (2 == _i)
				try_events_(before, 6, first, OTHER(second),
				    1);
		}
	}
	model_close_();
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

static int	timeouts[3];
static int	num_timeouts;

static int
clock_exact_(clockid_t id, struct timespec *ts)
{
	static const struct timespec	looks[] = {
		{ 100, 900000000L }, { 108, 400000000L },
		{ 108, 400000000L }, { 109, 400000000L }
	};
	static int			num_looks;

	(void)id;
	*ts = looks[num_looks];
	if (3 > num_looks)
		num_looks++;

	return (0);
}

static int
poll_exact_(struct pollfd *fds, nfds_t num, int timeout)
{
	if (10000 != timeout && 3 > num_timeouts)
		timeouts[num_timeouts++] = timeout;

	return (poll(fds, num, 10000 != timeout ? 0 : timeout));
}

START_TEST(test_streamer_finished_exactly)
{
	model.now_s = 100;
	progress_libc.clock_gettime = model_clock_gettime_;
	streamer_libc.clock_gettime = clock_exact_;
	streamer_libc.poll = poll_exact_;
	stream_does_("stuck");
	expect_end_("finish 0", 0, NOT_DONE("default"));
	ck_assert_int_eq(num_timeouts, 2);
	ck_assert_int_eq(timeouts[0], 500);
	ck_assert_int_eq(timeouts[1], 0);
}
END_TEST

static int
clock_away_(clockid_t id, struct timespec *ts)
{
	static int	num_looks;
	siginfo_t	info;
	int		i, ret = clock_gettime(id, ts);

	if (0 == num_looks++)
		return (ret);
	for (i = 0; i < model.num_pids; i++) {
		while (0 > waitid(P_PID, (id_t)model.pids[i], &info,
		    WEXITED | WNOWAIT) && EINTR == errno)
			;
	}
	ts->tv_sec += 60;

	return (ret);
}

/* The worker was stopped, and reads first what it has missed. */
START_TEST(test_streamer_was_away)
{
	model_open_();
	ck_assert_int_eq(setenv(ROLE_ENV, "obey", 1), 0);
	stream_does_("obey");
	process_libc.fork = model_fork_;
	progress_libc.clock_gettime = model_clock_gettime_;
	streamer_libc.poll = model_poll_;
	model.seconds_away = 60;
	try_events_(NULL, 0, EVENT_INTAKE_WAITS, EVENT_STREAM_WAITS, 1);
	model.seconds_away = 0;
	streamer_libc.clock_gettime = model_clock_gettime_;
	model.seconds_between = 3;
	try_events_(NULL, 0, EVENT_STREAM_WAITS, EVENT_FINISHED, 0);
	model.seconds_between = 10;
	try_events_(NULL, 0, EVENT_STREAM_WAITS, EVENT_FINISHED, 0);
	model.seconds_between = 0;
	model_close_();

	streamer_libc.poll = poll;
	streamer_libc.clock_gettime = clock_away_;
	model.num_pids = 0;
	stream_does_("exit 0");
	expect_end_("finish 0 ends", 0, "");
}
END_TEST

static void
add_others_(TCase *tc_streamer)
{
	tcase_add_test(tc_streamer, test_streamer_requested);
	tcase_add_test(tc_streamer, test_streamer_settings);
	tcase_add_loop_test(tc_streamer, test_streamer_peers, 1, 4);
	tcase_add_test(tc_streamer, test_streamer_one_status_line);
	tcase_add_test(tc_streamer, test_streamer_two_peers);
	tcase_add_test(tc_streamer, test_streamer_two_stdin);
	tcase_add_test(tc_streamer, test_streamer_no_null);
	tcase_add_test(tc_streamer, test_streamer_two_signals);
	tcase_add_test(tc_streamer, test_streamer_two_end);
	tcase_add_test(tc_streamer, test_streamer_signals);
	tcase_add_test(tc_streamer, test_streamer_signal_lost);
	tcase_add_test(tc_streamer, test_streamer_dies);
	tcase_add_test(tc_streamer, test_streamer_dies_reading);
	tcase_add_test(tc_streamer, test_streamer_status);
	tcase_add_test(tc_streamer, test_streamer_poll_fails);
	tcase_add_test(tc_streamer, test_streamer_finished);
	tcase_add_test(tc_streamer, test_streamer_finished_exactly);
	tcase_add_test(tc_streamer, test_streamer_outlives_program);
	tcase_add_test(tc_streamer, test_streamer_asked);
	tcase_add_test(tc_streamer, test_streamer_invalid);
	tcase_add_test(tc_streamer, test_streamer_reencode);
	tcase_add_test(tc_streamer, test_streamer_encoder_reads_files);
	tcase_add_test(tc_streamer, test_streamer_encoder_without_input);
	tcase_add_test(tc_streamer, test_streamer_live);
	tcase_add_test(tc_streamer, test_streamer_encoders);
	tcase_add_test(tc_streamer, test_streamer_encoder_closes_input);
	tcase_add_test(tc_streamer, test_streamer_sleeps);
	tcase_add_test(tc_streamer, test_streamer_reencode_let_go);
	tcase_add_test(tc_streamer, test_streamer_reencode_skipped);
	tcase_add_test(tc_streamer, test_streamer_reencode_refused);
	tcase_add_test(tc_streamer, test_streamer_reencode_fails);
	tcase_add_test(tc_streamer, test_streamer_reencode_long_metadata);
	tcase_add_test(tc_streamer, test_streamer_reencode_quiet);
	tcase_add_test(tc_streamer, test_streamer_queries);
	tcase_add_test(tc_streamer, test_streamer_programs_intake);
	tcase_add_test(tc_streamer, test_streamer_query_output);
	tcase_add_test(tc_streamer, test_streamer_queries_meanwhile);
	tcase_add_test(tc_streamer, test_streamer_queries_refused);
	tcase_add_test(tc_streamer, test_streamer_tags);
	tcase_add_test(tc_streamer, test_streamer_tags_let_go);
	tcase_add_test(tc_streamer, test_streamer_requests_invalid);
	tcase_add_test(tc_streamer, test_streamer_control_gone);
	tcase_add_test(tc_streamer, test_streamer_run_fails);
	tcase_add_test(tc_streamer, test_streamer_was_away);
	tcase_add_test(tc_streamer, test_streamer_start_fails);
	tcase_add_test(tc_streamer, test_streamer_two_start_fails);
	tcase_add_loop_test(tc_streamer, test_streamer_too_few_files, 0, 11);
	tcase_add_test(tc_streamer, test_streamer_init_fails);
}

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
	if (1 == PART) {
		add_others_(tc_streamer);
		tcase_add_loop_test(tc_streamer, test_streamer_event_pairs, 0,
		    3);
	} else {
		tcase_add_loop_test(tc_streamer, test_streamer_event_pairs, 3,
		    4);
		tcase_add_loop_test(tc_streamer, test_streamer_two_event_pairs,
		    0, 3);
	}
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
	    0 > cfg_set_program_config_file("radio.xml", NULL) ||
	    0 > worker_pipe(control))
		ck_abort_msg("setup_checked failed");
	worker_args = args = worker_argv_create(argv, self, control[0],
	    control[0]);
	if (1 != worker_init(&argc, &args, &path, &cfg_fd))
		ck_abort_msg("setup_checked failed");
	xfree(args);
	hooks_trust_environment();
	hooks_capture_log();
	log_libc.vsyslog = report_log_;
	memset(&act, 0, sizeof(act));
	act.sa_handler = SIG_IGN;
	for (i = 0; i < 3; i++)
		(void)sigaction(signals[i], &act, &saved_actions[i]);
	(void)sigaction(SIGPIPE, &act, &saved_sigpipe);
	saved_process = process_libc;
	saved_streamer = streamer_libc;
	saved_worker = worker_libc;
	saved_progress = progress_libc;
	saved_util = util_libc;
	num_forks = 1;
	num_passwords = 0;
	num_streams = num_programmes = 1;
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
	streamer_libc = saved_streamer;
	worker_libc = saved_worker;
	progress_libc = saved_progress;
	util_libc = saved_util;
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
