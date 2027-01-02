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
#include <unistd.h>

#include "attributes.h"
#include "cfg.h"
#include "intake.h"
#include "child_private.h"
#include "intake_private.h"
#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "relay.h"
#include "relay_private.h"
#include "sender.h"
#include "sender_private.h"
#include "streamer.h"
#include "tags.h"
#include "worker.h"
#include "xalloc.h"

#include "hooks.h"
#include "script.h"

#define NUM_FDS 	64
#define NUM_STREAMS	3
#define NUM_PROGRAMS	((int)STREAMER_ENCODER + NUM_STREAMS)
#define TEST_TIMEOUT_S	180
#define CLOCK_MS	100000LL	/* when a script begins */
#define NUM_PARTS	4	/* as in Makefile.am */
#define NAME_(part)	"check_intake-" #part "-"
#define NAME(part)	NAME_(part)
#define PREFIX		NAME(PART)
#define LIST		BUILDDIR "/" PREFIX "list.m3u"
#define TAGGED		BUILDDIR "/" PREFIX "tagged.mp3"
#define LINK		BUILDDIR "/" PREFIX "link.mp3"
#define DIRECTORY	BUILDDIR "/" PREFIX "dir"
#define FILE_A		BUILDDIR "/" PREFIX "a.raw"

#define UNTAGGED(ms, f) #ms " log 6: " PREFIX f ".raw: unable to extract" \
			    " metadata\n"
#define NAMED(ms, f)	#ms " log 5: streaming: " PREFIX f " (" PREFIX f \
			    ".raw)\n"
#define TRACK(ms, pos, f) \
			UNTAGGED(ms, f) NAMED(ms, f) \
			    #ms " < track [" pos "] " PREFIX f " " f "\n"
#define NO_TAGS(ms, f, cause) \
			#ms " log 4: " PREFIX f ".raw: failed to read tags: " \
			    cause "\n"
#define UP(ms, s)	#ms " log 4: stream: default: up after " s " seconds\n"
#define ENDED(ms)	#ms " > ended\n"
#define START		"0 > connected\n"
#define GOODBYE(ms)	#ms " < end\n" #ms " > hang-up\n"
#define GAVE_UP		2
#define DECODE(ms, n)	#ms " decode " n "\n" #ms " log 6: running command:" \
			    " decoder\n"
#define ENCODE(ms, n)	#ms " encode " n "\n" #ms " log 6: running command:" \
			    " encoder\n"
#define GETS(ms, raw)	#ms " encoder gets " raw "\n"
#define CODEC(ms, n)	DECODE(ms, n) ENCODE(ms, n) GETS(ms, "raw")
#define FED(ms) 	#ms " encoder input ends\n"
#define LET_GO(p)	" log 4: program still running after its track: " p "\n"
#define EARLY(how, f)	" log 4: encoder " how " before the end of " PREFIX \
			    f ".raw: encoder\n"
#define RATE(ms, n, s)	#ms " log 5: decoder output: " n " bytes per second," \
			    " measured over " s " seconds\n"
#define SKIPPING	" log 5: USR1 signal received: skipping current track\n"
#define NO_TRACK	" log 5: USR1 signal received: no track to skip\n"
#define REREAD		" log 6: HUP signal received: playlist re-read" \
			    " scheduled\n"

Suite * intake_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	log_fake_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	live_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static void	model_look_(void);
static void	model_note_next_(void);
static int	model_plays_(void);

static struct {
	struct imsgbuf	 peer;
	struct imsgbuf	*channel;
	int		 deaf;
	size_t		 num_filled;
	int		 is_stuck;
	int		 is_blocked;
	int		 encoder_stops;
	int		 is_dry;
	long long	 dry_since;
	long long	 due;
	int		 raw_input;
	int		 num_read;
	int		 num_encoders;
} streams[NUM_STREAMS];
static size_t			 num_streams;

/* What a script does or notes about a stream begins with this. */
static const char *const	 marks[NUM_STREAMS] = { "", "2 ", "3 " };

static const char *const	 stream_names[NUM_STREAMS] = {
	CFG_DEFAULT, "second", "third"
};

static struct intake_libc	 saved_libc;
static struct relay_libc	 saved_relay_libc;
static struct child_libc	 saved_child_libc;
static int			 is_refusing;
static char			 real[PATH_MAX];
static cfg_intake_t		 intake;
static struct imsgbuf		 worker;
static int			 signals[2];
static int			 is_stopped;
static int			 stops_after;	/* it starts this program */
static int			 output;
static long			 answer_at;
static uint32_t 		 request;

static struct imsgbuf		 reader;
static int			 is_reading;
static char			 tags_path[PATH_MAX];
static long			 tags_ms;
static long			 tags_at;
static int			 tags_status;
static int			 tags_have_ended;
static int			 num_tags;

static long			 codec_ms[NUM_PROGRAMS];
static int			 encoder_status;
static int			 decoder_status;
static long			 done_at[NUM_PROGRAMS];
static int			 is_silent;
static int			 is_lasting;
static int			 is_live;
static int			 live_writer;
static int			 loses_stdin;
static long			 raw_ms;
static long			 raw_at;
static int			 raw_output;
static int			 raw_burst;
static char			 raw_letter;
static int			 num_written;
static int			 num_relayed;
static size_t			 step_left;
static int			 hides_raw_audio;
static int			 leaves_job;
static int			 answers;
static int			 num_requests;
static int			 finished_status;
static const char		*picks;
static long			 pick_ms;
static int			 num_picks;
static int			 num_clocks;
static long			 clock_ms;
static int			 num_queries;
static int			 failed_query;
static int			 fails_on;
static const char		*names;
static const char		*spaces;
static long			 query_ms;
static int			 refuses;
static int			 num_pipes;
static int			 num_messages;
static uint32_t 		 most_waiting;
static int			 poll_error;
static int			 num_poll_errors;
static int			 num_stdin_errors;
static char			 report[128];
static char			 reports[1024];
static struct pollfd		*polled;
static nfds_t			 num_polled;
static int			 polled_ms;

/* Without the directory, which tells where the tree lives. */
static void
log_fake_(int priority, const char *fmt, va_list ap)
{
	char	 text[PATH_MAX + 512], *found;

	(void)vsnprintf(text, sizeof(text), fmt, ap);
	while (NULL != (found = strstr(text, real)))
		memmove(found, found + strlen(real),
		    strlen(found + strlen(real)) + 1);
	script_note("log %d: %s", priority, text);
}

/* Every look at the clock takes a microsecond, or stands for a slow file. */
static int
clock_fake_(clockid_t id, struct timespec *ts)
{
	int	ret;

	if (0 < clock_ms)
		script_pass(clock_ms);
	ret = script_clock_gettime(id, ts);

	ts->tv_nsec += 1000L * (++num_clocks % 1000);

	return (ret);
}

static void
write_file_(const char *path, const char *text, size_t len)
{
	FILE	*file = fopen(path, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_uint_eq(fwrite(text, 1, len, file), len);
	ck_assert_int_eq(fclose(file), 0);
}

static void
write_list_(const char *letters)
{
	char	text[1024];
	size_t	len = 0;

	for (; '\0' != *letters; letters++)
		len += (size_t)snprintf(&text[len], sizeof(text) - len,
		    "%s/" PREFIX "%c.raw\n", BUILDDIR, *letters);
	write_file_(LIST, text, len);
}

static int
output_(const char *text)
{
	int	fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq((int)write(fds[1], text, strlen(text)),
	    (int)strlen(text));
	ck_assert_int_eq(close(fds[1]), 0);

	return (fds[0]);
}

static void
tell_(uint32_t type, uint32_t id, int fd, const void *data, size_t len)
{
	script_int_eq(imsg_compose(&worker, type, id, 0, fd, data, len), 1);
	script_int_eq(imsgbuf_flush(&worker), 0);
}

static void
tell_end_(int number, int status)
{
	tell_(STREAMER_ENDED, (uint32_t)number, -1, &status, sizeof(status));
}

static void
start_query_(const char *command, long ms, int is_refused)
{
	int	fds[2];

	if (is_refused) {
		tell_(STREAMER_REFUSED, 0, -1, NULL, 0);
		return;
	}
	if (0 <= output)
		script_int_eq(close(output), 0);
	script_int_eq(pipe(fds), 0);
	output = fds[1];
	tell_(STREAMER_STARTED, 0, fds[0], command, strlen(command) + 1);
	answer_at = script_now() + ms;
	script_later(ms, "answer");
}

static void
start_tags_(struct imsg *msg)
{
	struct ibuf	path;
	int		pair[2];

	script_int_eq(is_reading, 0);
	script_int_eq(imsg_get_ibuf(msg, &path), 0);
	(void)snprintf(tags_path, sizeof(tags_path), "%s",
	    (char *)ibuf_data(&path));
	num_tags++;
	if (0 > tags_status) {
		tell_(STREAMER_FAILED, EAGAIN, -1, ibuf_data(&path),
		    ibuf_size(&path));
		return;
	}
	script_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	script_int_eq(fcntl(pair[1], F_SETFL, O_NONBLOCK), 0);
	script_int_eq(imsgbuf_init(&reader, pair[1]), 0);
	script_int_eq(imsgbuf_set_maxsize(&reader, STREAMER_MSG_MAX), 0);
	is_reading = 1;
	tell_(STREAMER_STARTED, 0, pair[0], ibuf_data(&path),
	    ibuf_size(&path));
	tags_at = script_now() + tags_ms;
	if (0 <= tags_ms)
		script_later(tags_ms, "tags");
}

static void
end_tags_(void)
{
	is_reading = 0;
	imsgbuf_clear(&reader);
	script_int_eq(close(reader.fd), 0);
}

/* A long answer doesn't fit into the channel at once. */
static void
send_tags_(void)
{
	if (!is_reading || 0 == imsgbuf_queuelen(&reader))
		return;
	if (0 > imsgbuf_write(&reader))
		script_int_eq(errno, EPIPE);
	if (0 < imsgbuf_queuelen(&reader))
		return;
	end_tags_();
	tags_have_ended = 1;
}

static void
tell_end_of_tags_(void)
{
	if (!tags_have_ended)
		return;
	tags_have_ended = 0;
	tell_end_(STREAMER_QUERY, tags_status);
	if (STREAMER_QUERY == stops_after) {
		is_stopped = 1;
		stops_after = -1;
	}
}

static void
answer_tags_(void)
{
	mdata_t 	 tags;
	char		*data = NULL;
	size_t		 len = 0;

	if (!is_reading || script_now() != tags_at)
		return;
	tags = mdata_read_tags(tags_path);
	if (NULL != tags)
		data = mdata_pack(tags, &len);
	mdata_destroy(&tags);
	script_int_eq(imsg_compose(&reader, TAGS_ANSWER, 0, 0, -1, data, len),
	    1);
	xfree(data);
	send_tags_();
}

/* The program has been let go if another one was asked for since. */
static void
answer_query_(void)
{
	char	text[64];
	int	status = 0;

	if (0 > output || script_now() != answer_at)
		return;
	if (MDATA_NUM_REQUESTS != request) {
		(void)snprintf(text, sizeof(text), "%s%c%d%s\n", spaces,
		    names[request], num_queries, spaces);
		if (' ' == names[request])
			text[0] = '\n';
		if (num_queries == failed_query)
			status = system("exit 3");
	} else {
		(void)snprintf(text, sizeof(text), "%s/" PREFIX "%c.raw\n",
		    BUILDDIR, *picks);
		if ('\0' == *picks)
			text[0] = '\0';
		else
			picks++;
	}
	tell_end_(STREAMER_QUERY, status);
	if (leaves_job && !answers)
		return;
	if ((ssize_t)strlen(text) != write(output, text, strlen(text)))
		ck_assert_int_eq(errno, EPIPE);
	if (leaves_job)
		return;
	script_int_eq(close(output), 0);
	output = -1;
}

static void
write_raw_(void)
{
	if (0 > raw_output)
		return;
	if (1 == write(raw_output, &raw_letter, 1)) {
		num_written++;
		return;
	}
	ck_assert_int_eq(errno, EPIPE);
	script_note("nobody reads from the decoder");
	ck_assert_int_eq(close(raw_output), 0);
	raw_output = -1;
}

static void
look_at_encoder_(size_t i)
{
	int	*const input = &streams[i].raw_input;
	char	raw[16];
	ssize_t n;
	int	k;

	while (0 <= *input) {
		n = read(*input, raw, sizeof(raw) - 1);
		if (0 > n) {
			script_int_eq(errno, EAGAIN);
			return;
		}
		if (0 == n) {
			script_note("%sencoder input ends", marks[i]);
			ck_assert_int_eq(close(*input), 0);
			*input = -1;
			return;
		}
		raw[n] = '\0';
		if (!hides_raw_audio)
			script_note("%sencoder gets %s", marks[i], raw);
		for (k = 0; is_lasting && k < (int)n; k++)
			script_int_eq(raw[k], raw_letter);
		streams[i].num_read += (int)n;
	}
}

/* One letter stands for as much as the relay reads at once. */
static ssize_t
read_much_(int fd, void *buf, size_t len)
{
	const ssize_t	n = read(fd, buf, 1);

	num_relayed += 1 == n;

	return (1 == n ? (ssize_t)len : n);
}

static ssize_t
write_much_(int fd, const void *buf, size_t len)
{
	const ssize_t	n = write(fd, buf, 1);

	return (1 == n ? (ssize_t)len : n);
}

/* One letter stands for RELAY_STEP bytes. */
static ssize_t
read_step_(int fd, void *buf, size_t len)
{
	static char	letter;
	ssize_t 	n;

	if (0 == step_left) {
		n = read(fd, &letter, 1);
		if (1 != n)
			return (n);
		step_left = RELAY_STEP;
	}
	if (len > step_left)
		len = step_left;
	memset(buf, letter, len);
	step_left -= len;

	return ((ssize_t)len);
}

static void
use_much_raw_audio_(void)
{
	relay_libc.read = read_much_;
	relay_libc.write = write_much_;
}

static void
go_on_(void)
{
	if (0 > raw_output || script_now() != raw_at)
		return;
	if (3 > num_written)
		write_raw_();
	else {
		ck_assert_int_eq(close(raw_output), 0);
		raw_output = -1;
	}
	raw_at = script_now() + raw_ms;
	script_later(raw_ms, "goes on");
}

static int
start_decoder_(void)
{
	size_t	i;
	int	fds[2], n;

	if (!is_lasting)
		return (output_("raw"));
	if (0 <= raw_output) {
		ck_assert_int_eq((int)write(raw_output, "x", 1), -1);
		ck_assert_int_eq(errno, EPIPE);
		ck_assert_int_eq(close(raw_output), 0);
	}
	ck_assert_int_eq(pipe(fds), 0);
	raw_output = fds[1];
	raw_letter = 'z' == raw_letter ? 'a' : (char)(raw_letter + 1);
	num_written = num_relayed = 0;
	step_left = 0;
	for (i = 0; i < num_streams; i++)
		streams[i].num_read = 0;
	for (n = 0; n < raw_burst; n++)
		write_raw_();
	if (0 < raw_ms) {
		raw_at = script_now() + raw_ms;
		script_later(raw_ms, "goes on");
	}

	return (fds[0]);
}

static void
start_encoder_(struct imsg *msg)
{
	const size_t	i = imsg_get_id(msg);
	int		*const input = &streams[i].raw_input;

	look_at_encoder_(i);
	ck_assert_int_eq(*input, -1);
	*input = imsg_get_fd(msg);
	streams[i].num_encoders++;
	streams[i].num_read = 0;
	if (0 <= *input)
		ck_assert_int_eq(fcntl(*input, F_SETFL, O_NONBLOCK), 0);
}

static void
check_live_input_(int fd)
{
	struct stat	passed, own;

	if (!is_live) {
		script_int_eq(fd, -1);
		return;
	}
	ck_assert_int_eq(fstat(fd, &passed), 0);
	ck_assert_int_eq(fstat(STDIN_FILENO, &own), 0);
	ck_assert(passed.st_dev == own.st_dev && passed.st_ino == own.st_ino);
	ck_assert_int_eq(close(fd), 0);
}

static void
start_codec_(struct imsg *msg)
{
	const int	is_decoder = STREAMER_DECODE == imsg_get_type(msg);
	const size_t	i = imsg_get_id(msg);
	const int	number = is_decoder ? STREAMER_DECODER :
			    STREAMER_ENCODER + (int)i;
	const char	*commands[NUM_PROGRAMS] = {
		"", "decoder", "encoder", "2 encoder", "3 encoder"
	};
	struct ibuf	data;
	mdata_t 	md;

	ck_assert_uint_lt(i, num_streams);
	script_int_eq(imsg_get_ibuf(msg, &data), 0);
	md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
	ck_assert_ptr_ne(md, NULL);
	script_note("%s%s %s", marks[i], is_decoder ? "decode" : "encode",
	    NULL == mdata_get_name(md) ? "-" : mdata_get_name(md));
	mdata_destroy(&md);
	if (is_decoder)
		check_live_input_(imsg_get_fd(msg));
	if (number == refuses) {
		if (!is_silent)
			tell_(STREAMER_REFUSED, 0, -1, NULL, 0);
		return;
	}
	if (!is_decoder)
		start_encoder_(msg);
	tell_(STREAMER_STARTED, 0, is_decoder ? start_decoder_() :
	    output_("encoded"), commands[number],
	    strlen(commands[number]) + 1);
	is_stopped = number == stops_after;
	done_at[number] = script_now() + codec_ms[number];
	if (0 <= codec_ms[number])
		script_later(codec_ms[number], commands[number]);
}

static void
take_request_(struct imsg *msg)
{
	struct ibuf	 data;
	const char	*name;

	if (STREAMER_WAITS == imsg_get_type(msg)) {
		script_int_eq(imsg_get_id(msg), 0);
		script_int_eq(imsg_get_ibuf(msg, &data), 0);
		name = strrchr(ibuf_data(&data), '/');
		if (0 == strncmp(ibuf_data(&data), "file ", 5))
			(void)snprintf(report, sizeof(report), "file %s",
			    NULL == name ? "?" : &name[1]);
		else
			(void)snprintf(report, sizeof(report), "%s",
			    (char *)ibuf_data(&data));
		(void)snprintf(&reports[strlen(reports)], sizeof(reports) -
		    strlen(reports), "%s\n", report);
		return;
	}
	if (STREAMER_FINISHED == imsg_get_type(msg)) {
		ck_assert_int_eq(finished_status, -1);
		finished_status = (int)imsg_get_id(msg);
		return;
	}
	if (STREAMER_TAGS == imsg_get_type(msg)) {
		start_tags_(msg);
		return;
	}
	if (STREAMER_LET_GO == imsg_get_type(msg)) {
		tags_have_ended = 0;
		if (!is_reading)
			return;
		script_note("no more tags");
		end_tags_();
		return;
	}
	num_requests++;
	switch (imsg_get_type(msg)) {
	case STREAMER_METADATA:
		request = imsg_get_id(msg);
		if (MDATA_ARTIST == request) {
			script_note("query");
			num_queries++;
		}
		start_query_("meta", MDATA_ARTIST == request ? query_ms : 0,
		    0 > failed_query ||
		    (fails_on && num_queries > failed_query));
		break;
	case STREAMER_PLAYLIST:
		request = MDATA_NUM_REQUESTS;
		script_note("pick");
		num_picks++;
		start_query_("pick", pick_ms, NULL == picks);
		break;
	case STREAMER_DECODE:
	case STREAMER_ENCODE:
		start_codec_(msg);
		break;
	default:
		abort();
	}
}

static void
check_report_(void)
{
	if (NULL != polled && 0 != polled_ms && is_reading)
		script_int_eq(strncmp(report, "file ", 5), 0);
	else if (NULL != polled && 0 != polled_ms && '\0' != report[0] &&
	    0 == poll(polled, num_polled, 0)) {
		script_int_eq(0 <= output, 1);
		script_str_eq(report, MDATA_NUM_REQUESTS == request ?
		    "playlist program /some/pick" : "metadata program meta");
	}
	polled = NULL;
}

static void
look_at_worker_(void)
{
	struct pollfd	fds;
	struct imsg	msg;
	size_t		i;

	for (i = 0; i < num_streams; i++)
		look_at_encoder_(i);
	send_tags_();
	if (is_stopped || 0 > worker.fd)
		return;
	tell_end_of_tags_();
	fds.fd = worker.fd;
	fds.events = POLLIN;
	while (1 == poll(&fds, 1, 0) && 0 < imsgbuf_read(&worker)) {
		while (1 == imsgbuf_get(&worker, &msg)) {
			take_request_(&msg);
			imsg_free(&msg);
		}
	}
	check_report_();
}

static int
act_as_worker_(const char *what)
{
	const char	no_size[IMSG_HEADER_SIZE] = { 0 };
	int		num;

	if (0 == strcmp(what, "answer"))
		answer_query_();
	else if (0 == strcmp(what, "tags"))
		answer_tags_();
	else if (0 == strcmp(what, "decoder")) {
		if (script_now() == done_at[STREAMER_DECODER])
			tell_end_(STREAMER_DECODER, 0);
	} else if (0 == strcmp(what, "goes on"))
		go_on_();
	else if (0 == strncmp(what, "decoder writes", 14)) {
		num = 1 < atoi(&what[14]) ? atoi(&what[14]) : 1;
		for (; 0 < num; num--)
			write_raw_();
	}
	else if (0 == strncmp(what, "burst ", 6))
		raw_burst = atoi(&what[6]);
	else if (0 == strcmp(what, "decoder closes")) {
		ck_assert_int_eq(close(raw_output), 0);
		raw_output = -1;
	} else if (0 == strcmp(what, "decoder ends")) {
		ck_assert_int_eq(close(raw_output), 0);
		raw_output = -1;
		tell_end_(STREAMER_DECODER, decoder_status);
	} else if (0 == strcmp(what, "input"))
		script_int_eq(write(live_writer, "x", 1), 1);
	else if (0 == strcmp(what, "input ends")) {
		ck_assert_int_eq(close(live_writer), 0);
		live_writer = -1;
	} else if (0 == strcmp(what, "encoders recover"))
		encoder_status = 0;
	else if (0 == strcmp(what, "stopped"))
		is_stopped = 1;
	else if (0 == strcmp(what, "continues")) {
		is_stopped = 0;
		look_at_worker_();
	} else if (0 == strcmp(what, "slow"))
		query_ms = 5000;
	else if (0 == strcmp(what, "fast"))
		query_ms = 1000;
	else if (0 == strcmp(what, "worker ends")) {
		ck_assert_int_eq(close(worker.fd), 0);
		worker.fd = -1;
	} else if (0 == strcmp(what, "worker errs"))
		ck_assert_int_eq((int)write(worker.fd, no_size,
		    sizeof(no_size)), (int)sizeof(no_size));
	else if (0 == strcmp(what, "descriptor lost"))
		tell_(STREAMER_STARTED, 0, -1, "/a", 3);
	else
		return (0);

	return (1);
}

static void
answer_with_(size_t i, uint32_t type, uint32_t id, size_t len)
{
	streams[i].is_stuck = 0;
	script_int_eq(imsg_compose(&streams[i].peer, type, id, 0, -1,
	    &streams[i].due, len), 1);
	script_int_eq(imsgbuf_flush(&streams[i].peer), 0);
}

static void
answer_(size_t i, uint32_t type, size_t len)
{
	answer_with_(i, type, 0, len);
}

static void
answer_short_(size_t i, long long due)
{
	streams[i].is_stuck = 0;
	script_int_eq(imsg_compose(&streams[i].peer, SENDER_SHORT, 0, 0, -1,
	    &due, sizeof(due)), 1);
	script_int_eq(imsgbuf_flush(&streams[i].peer), 0);
}

static void
send_(size_t i, uint32_t type)
{
	streams[i].due = SENDER_LOST == type ? 0 : streams[i].due + 1;
	answer_(i, type, sizeof(streams[i].due));
}

static void
hang_up_one_(size_t i)
{
	imsgbuf_clear(&streams[i].peer);
	ck_assert_int_eq(close(streams[i].peer.fd), 0);
	streams[i].peer.fd = -1;
}

static void
hang_up_(void)
{
	size_t	i;

	for (i = 0; i < num_streams; i++) {
		if (0 <= streams[i].peer.fd)
			hang_up_one_(i);
	}
}

/* How much a channel holds depends on the system, so fill it up. */
static void
stop_reading_(size_t i)
{
	static const char	filler[65536];
	size_t			len = sizeof(filler);
	ssize_t 		n;

	streams[i].deaf = 1;
	while (0 < len) {
		n = send(streams[i].channel->fd, filler, len, MSG_DONTWAIT);
		if (0 < n)
			streams[i].num_filled += (size_t)n;
		else
			len /= 2;
	}
}

static void
read_again_(size_t i)
{
	char		filler[65536];
	size_t		len;
	ssize_t 	n;

	streams[i].deaf = 0;
	while (0 < streams[i].num_filled) {
		len = sizeof(filler) < streams[i].num_filled ?
		    sizeof(filler) : streams[i].num_filled;
		n = read(streams[i].peer.fd, filler, len);
		script_int_eq(0 < n, 1);
		streams[i].num_filled -= (size_t)n;
	}
}

static int
act_as_stream_(size_t i, const char *what)
{
	const char	no_size[IMSG_HEADER_SIZE] = { 0 };
	const int	number = STREAMER_ENCODER + (int)i;

	if (0 == strcmp(what, "connected"))
		answer_(i, SENDER_CONNECTED, 0);
	else if (0 == strcmp(what, "not connected"))
		answer_(i, SENDER_NOT_CONNECTED, 0);
	else if (0 == strcmp(what, "ended"))
		send_(i, SENDER_ENDED);
	else if (0 == strncmp(what, "ended at ", 9)) {
		streams[i].due = CLOCK_MS + atol(&what[9]);
		answer_(i, SENDER_ENDED, sizeof(streams[i].due));
	} else if (0 == strcmp(what, "ended, played")) {
		streams[i].due = 0;
		answer_with_(i, SENDER_ENDED, 1, sizeof(streams[i].due));
	} else if (0 == strcmp(what, "ended empty") ||
	    0 == strcmp(what, "refused empty")) {
		streams[i].due = 0;
		answer_(i, 'e' == what[0] ? SENDER_ENDED : SENDER_REFUSED,
		    sizeof(streams[i].due));
	} else if (0 == strcmp(what, "refused"))
		send_(i, SENDER_REFUSED);
	else if (0 == strcmp(what, "lost"))
		send_(i, SENDER_LOST);
	else if (0 == strcmp(what, "invalid"))
		send_(i, SENDER_SKIP);
	else if (0 == strcmp(what, "on time"))
		answer_(i, SENDER_ON_TIME, 0);
	else if (0 == strcmp(what, "short"))
		answer_short_(i, CLOCK_MS + script_now());
	else if (0 == strncmp(what, "short for ", 10))
		answer_short_(i, CLOCK_MS + script_now() + atol(&what[10]));
	else if (0 == strcmp(what, "short somehow"))
		answer_(i, SENDER_SHORT, 0);
	else if (0 == strcmp(what, "runs dry")) {
		streams[i].is_dry = 1;
		streams[i].dry_since = is_live ? 0 : CLOCK_MS + script_now();
	} else if (0 == strcmp(what, "recovers"))
		streams[i].is_dry = 0;
	else if (0 == strcmp(what, "ended somehow"))
		answer_(i, SENDER_ENDED, 0);
	else if (0 == strcmp(what, "damaged"))
		ck_assert_int_eq((int)write(streams[i].peer.fd, no_size,
		    sizeof(no_size)), (int)sizeof(no_size));
	else if (0 == strcmp(what, "hang-up"))
		hang_up_one_(i);
	else if (0 == strcmp(what, "stuck"))
		streams[i].is_stuck = 1;
	else if (0 == strcmp(what, "blocked") || 0 == strcmp(what, "unblocked"))
		streams[i].is_blocked = 'b' == what[0];
	else if (0 == strcmp(what, "deaf"))
		stop_reading_(i);
	else if (0 == strcmp(what, "listens"))
		read_again_(i);
	else if (0 == strcmp(what, "encoder closes")) {
		ck_assert_int_eq(close(streams[i].raw_input), 0);
		streams[i].raw_input = -1;
	} else if (0 == strcmp(what, "encoder ends"))
		tell_end_(number, encoder_status);
	else if (0 == strcmp(what, "encoder stops"))
		streams[i].encoder_stops = 1;
	else if (0 == strcmp(what, "encoder reads"))
		streams[i].encoder_stops = 0;
	else if (0 == strcmp(what, "encoder")) {
		if (script_now() == done_at[number])
			tell_end_(number, encoder_status);
	} else if (0 == strcmp(what, "encoder fails"))
		refuses = number;
	else if (0 == strcmp(what, "encoder works"))
		refuses = -1;
	else
		return (0);

	return (1);
}

static size_t
stream_of_(const char *what)
{
	size_t	i;

	for (i = NUM_STREAMS - 1; 0 < i; i--) {
		if (0 == strncmp(what, marks[i], strlen(marks[i])))
			break;
	}

	return (i);
}

static void
act_(const char *what)
{
	const size_t	i = stream_of_(what);

	if (act_as_worker_(what) || act_as_stream_(i, &what[strlen(marks[i])]))
		return;
	if (0 == strcmp(what, "HUP"))
		ck_assert_int_eq(worker_send_signal(signals[1], SIGHUP), 0);
	else if (0 == strcmp(what, "refuse") || 0 == strcmp(what, "accept"))
		is_refusing = 'r' == what[0];
	else if (0 == strcmp(what, "poll fails")) {
		num_poll_errors = 1;
		ck_assert_int_eq(worker_send_signal(signals[1], SIGHUP), 0);
	} else if (0 == strcmp(what, "USR1"))
		ck_assert_int_eq(worker_send_signal(signals[1], SIGUSR1), 0);
	else if (0 == strcmp(what, "USR2"))
		ck_assert_int_eq(worker_send_signal(signals[1], SIGUSR2), 0);
	else if (0 == strcmp(what, "control ends")) {
		ck_assert_int_eq(close(signals[1]), 0);
		signals[1] = -1;
	} else if (0 == strcmp(what, "no stdin"))
		ck_assert_int_eq(close(STDIN_FILENO), 0);
	else if (0 == strncmp(what, "list ", 5))
		write_list_(&what[5]);
	else if (0 == strcmp(what, "no list"))
		ck_assert_int_eq(unlink(LIST), 0);
	else if (0 == strcmp(what, "no file a"))
		ck_assert_int_eq(unlink(FILE_A), 0);
	else if (0 == strcmp(what, "report"))
		script_note("%s", report);
	else if (0 == strcmp(what, "sleeps"))
		ck_assert_int_eq(polled_ms, -1);
	else if (0 != strcmp(what, "nothing"))
		abort();
}

static long long
take_start_(size_t i, struct ibuf *data)
{
	long long	start;

	script_int_eq(ibuf_get(data, &start, sizeof(start)), 0);
	if (1 == num_streams)
		ck_assert_int_eq(start, streams[i].due);

	return (start);
}

static void
check_limit_(struct imsg *msg)
{
	script_int_eq((int)imsg_get_id(msg), 1 < num_streams ? 9000 : 0);
}

static void
note_track_(size_t i, struct imsg *msg)
{
	struct ibuf	 data;
	const char	*position;
	char		 content, at[32] = "";
	mdata_t 	 md = NULL;
	size_t		 len;
	int		 fd = imsg_get_fd(msg);

	ck_assert_int_eq(0 > fd, SENDER_GO_ON == imsg_get_type(msg));
	check_limit_(msg);
	ck_assert_int_eq(imsg_get_ibuf(msg, &data), 0);
	if (1 < num_streams)
		(void)snprintf(at, sizeof(at), " at %lld",
		    take_start_(i, &data) - CLOCK_MS);
	else
		(void)take_start_(i, &data);
	position = ibuf_data(&data);
	len = strlen(position) + 1;
	if (len < ibuf_size(&data)) {
		md = mdata_unpack(position + len, ibuf_size(&data) - len);
		ck_assert_ptr_ne(md, NULL);
	}
	if (0 <= fd) {
		if (1 != read(fd, &content, 1))
			content = '?';
		ck_assert_int_eq(close(fd), 0);
	}
	script_note("%s< track [%s] %s %s%c%s", marks[i], position,
	    NULL == md ? "-" : NULL != mdata_get_title(md) ?
	    mdata_get_title(md) : mdata_get_name(md),
	    0 > fd ? "same input" : "", 0 > fd ? ' ' : content, at);
	mdata_destroy(&md);
}

static void
note_live_(size_t i, struct imsg *msg)
{
	const size_t	no_title = sizeof(long long) + 1;
	struct ibuf	data;
	char		content;
	mdata_t 	md = NULL;
	int		fd = imsg_get_fd(msg);

	script_int_eq((int)imsg_get_id(msg), 9000);
	ck_assert_int_eq(imsg_get_ibuf(msg, &data), 0);
	if (no_title < ibuf_size(&data)) {
		md = mdata_unpack((char *)ibuf_data(&data) + no_title,
		    ibuf_size(&data) - no_title);
		ck_assert_ptr_ne(md, NULL);
	}
	script_int_eq(read(fd, &content, 1), 1);
	ck_assert_int_eq(close(fd), 0);
	script_note("%s< live %s %c", marks[i], NULL == md ? "-" :
	    mdata_get_title(md), content);
	mdata_destroy(&md);
}

static void
note_message_(size_t i, struct imsg *msg)
{
	const char	*const tracks[] = { "track", "track 2", "track 3" };
	const char	*const updates[] = { "update", "update 2", "update 3" };
	const char	*const skips[] = { "skip", "skip 2", "skip 3" };
	const char	*const asks[] = { "ask", "ask 2", "ask 3" };
	struct ibuf	 data;
	mdata_t 	 md;

	num_messages++;
	switch (imsg_get_type(msg)) {
	case SENDER_TRACK:
	case SENDER_GO_ON:
		note_track_(i, msg);
		script_event(tracks[i]);
		break;
	case SENDER_LIVE:
		note_live_(i, msg);
		script_event(tracks[i]);
		break;
	case SENDER_METADATA:
		ck_assert_int_eq(imsg_get_ibuf(msg, &data), 0);
		md = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
		ck_assert_ptr_ne(md, NULL);
		script_note("%s< update %s", marks[i], mdata_get_title(md));
		mdata_destroy(&md);
		script_event(updates[i]);
		break;
	case SENDER_SKIP:
		script_note("%s< skip", marks[i]);
		script_event(skips[i]);
		break;
	case SENDER_ASK:
		if ((is_live || 1 < num_streams) && !streams[i].is_stuck) {
			if (streams[i].is_dry)
				answer_short_(i, streams[i].dry_since);
			else
				answer_(i, SENDER_ON_TIME, 0);
			break;
		}
		script_note("%s< ask", marks[i]);
		script_event(asks[i]);
		break;
	default:
		abort();
	}
}

static void
look_at_stream_(size_t i)
{
	const char	*const ends[] = { "end", "end 2", "end 3" };
	struct imsgbuf	*const peer = &streams[i].peer;
	struct pollfd	 fds;
	struct imsg	 msg;

	fds.fd = peer->fd;
	fds.events = POLLIN;
	while (!streams[i].deaf && 0 <= peer->fd && 1 == poll(&fds, 1, 0)) {
		if (0 == imsgbuf_read(peer)) {
			script_note("%s< end", marks[i]);
			script_event(ends[i]);
			streams[i].deaf = 1;
			break;
		}
		while (1 == imsgbuf_get(peer, &msg)) {
			note_message_(i, &msg);
			imsg_free(&msg);
		}
	}
}

static void
look_(void)
{
	size_t	i;

	look_at_worker_();
	for (i = 0; i < num_streams; i++)
		look_at_stream_(i);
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
stop_encoders_(struct pollfd *fds, nfds_t num)
{
	size_t	i = 0;

	for (; 0 < num; num--, fds++) {
		if (POLLOUT == fds->events && streams[i++].encoder_stops)
			fds->events = 0;
	}
}

/*
 * By POSIX, poll() reports a socket that is shut down as writable. Linux does
 * so only once the other end has read everything.
 */
static void
check_for_busy_loop_(size_t i, const struct pollfd *fds, nfds_t num)
{
	const int	fd = streams[i].channel->fd;

	for (; 0 < num; num--, fds++) {
		if (fd == fds->fd && 0 != (POLLOUT & fds->events) &&
		    0 <= streams[i].peer.fd && 0 > send(fd, "", 0, 0) &&
		    EPIPE == errno)
			ck_abort_msg("a busy loop:\n%s", script_trace());
	}
}

static int
poll_fake_(struct pollfd *fds, nfds_t num, int timeout)
{
	uint32_t	waiting;
	size_t		i;

	for (i = 0; i < num_streams; i++) {
		waiting = imsgbuf_queuelen(streams[i].channel);
		if (most_waiting < waiting)
			most_waiting = waiting;
		check_for_busy_loop_(i, fds, num);
	}
	stop_encoders_(fds, num);
	polled = fds;
	num_polled = num;
	polled_ms = timeout;
	if (0 < num_poll_errors || (1 == num && 0 < num_stdin_errors)) {
		num_poll_errors -= 0 < num_poll_errors;
		num_stdin_errors -= 1 == num;
		errno = poll_error;
		return (-1);
	}

	return (script_poll(fds, num, timeout));
}

static int
write_fake_(struct imsgbuf *channel)
{
	int	is_refused = is_refusing;
	size_t	i;

	for (i = 0; i < num_streams; i++) {
		if (streams[i].channel == channel && streams[i].is_blocked)
			is_refused = 1;
	}
	if (!is_refused)
		return (imsgbuf_write(channel));
	errno = EMFILE;

	return (-1);
}

static int
sleep_fake_(const struct timespec *pause, struct timespec *left)
{
	(void)left;
	script_pass((long)(pause->tv_nsec / 1000000));

	return (0);
}

static const struct script	 other_end = { act_, look_, hang_up_ };

static void
open_stream_(size_t i, struct streamer_peer *peer)
{
	struct imsgbuf	*const channel = &peer->channel;
	int		 pair[2];

	streams[i].channel = channel;
	streams[i].deaf = 0;
	streams[i].num_filled = 0;
	streams[i].is_stuck = streams[i].encoder_stops = 0;
	streams[i].is_blocked = streams[i].is_dry = 0;
	streams[i].due = 0;
	streams[i].raw_input = -1;
	streams[i].num_encoders = 0;
	peer->stream = xstrdup(stream_names[i]);
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(&streams[i].peer, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(channel, pair[1]), 0);
	imsgbuf_allow_fdpass(&streams[i].peer);
	imsgbuf_allow_fdpass(channel);
	ck_assert_int_eq(imsgbuf_set_maxsize(channel, SENDER_MSG_MAX), 0);
}

static void
close_stream_(size_t i, struct streamer_peer *peer)
{
	xfree(peer->stream);
	imsgbuf_clear(&peer->channel);
	ck_assert_int_eq(close(peer->channel.fd), 0);
	if (0 <= streams[i].raw_input)
		ck_assert_int_eq(close(streams[i].raw_input), 0);
}

static void
open_live_input_(void)
{
	int	fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(dup2(fds[0], STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(fds[0]), 0);
	live_writer = fds[1];
}

static int
run_with_(const struct script *other, const struct script_step *steps)
{
	struct streamer_peer	peers[NUM_STREAMS];
	struct imsgbuf		programs;
	char			number[16];
	size_t			i;
	int			workers[2], ret;

	script_start(other, steps);
	is_stopped = 0;
	output = raw_output = -1;
	raw_letter = '`';
	num_clocks = 0;
	num_queries = 0;
	num_requests = num_picks = num_tags = tags_have_ended = 0;
	finished_status = -1;
	num_messages = 0;
	most_waiting = 0;
	report[0] = reports[0] = '\0';
	polled = NULL;
	if (is_live)
		open_live_input_();
	for (i = 0; i < num_streams; i++)
		open_stream_(i, &peers[i]);
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, workers), 0);
	ck_assert_int_eq(fcntl(workers[0], F_SETFL, O_NONBLOCK), 0);
	ck_assert_int_eq(imsgbuf_init(&worker, workers[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&programs, workers[1]), 0);
	imsgbuf_allow_fdpass(&worker);
	imsgbuf_allow_fdpass(&programs);
	ck_assert_int_eq(imsgbuf_set_maxsize(&worker, STREAMER_MSG_MAX), 0);
	ck_assert_int_eq(imsgbuf_set_maxsize(&programs, STREAMER_MSG_MAX), 0);
	ck_assert_int_eq(worker_pipe(signals), 0);
	(void)snprintf(number, sizeof(number), "%d", signals[0]);
	ck_assert_int_eq(worker_take_signals(number), 0);

	if (loses_stdin)
		ck_assert_int_eq(close(STDIN_FILENO), 0);
	ret = intake_run(peers, (int)num_streams, &programs);
	if (0 > fcntl(STDIN_FILENO, F_GETFD))
		ck_assert_int_eq(open("/dev/null", O_RDONLY), STDIN_FILENO);

	other->look();
	hang_up_();
	for (i = 0; i < num_streams; i++)
		close_stream_(i, &peers[i]);
	imsgbuf_clear(&worker);
	imsgbuf_clear(&programs);
	if (0 <= worker.fd)
		ck_assert_int_eq(close(worker.fd), 0);
	ck_assert_int_eq(close(workers[1]), 0);
	if (0 <= output)
		ck_assert_int_eq(close(output), 0);
	if (0 <= raw_output)
		ck_assert_int_eq(close(raw_output), 0);
	if (is_reading)
		end_tags_();
	if (0 <= live_writer)
		ck_assert_int_eq(close(live_writer), 0);
	live_writer = -1;
	ck_assert_int_eq(close(signals[0]), 0);
	if (0 <= signals[1])
		ck_assert_int_eq(close(signals[1]), 0);

	return (ret);
}

static int
run_(const struct script_step *steps)
{
	const int	num_fds = open_fds_();
	const int	ret = run_with_(&other_end, steps);

	ck_assert_int_eq(open_fds_(), num_fds);
	if (1 != finished_status)
		return (ret);
	ck_assert_int_eq(ret, 0);

	return (GAVE_UP);
}

static void
expect_(const struct script_step *steps, int status, const char *expected)
{
	const int	ret = run_(steps);

	ck_assert_str_eq(script_trace(), expected);
	ck_assert_int_eq(ret, status);
}

static void
use_(const char *type, const char *filename, const char *once)
{
	cfg_intake_list_t	l = cfg_get_intakes();

	ck_assert_int_eq(cfg_intake_set_type(intake, l, type, NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(intake, l, filename, NULL),
	    0);
	ck_assert_int_eq(cfg_intake_set_stream_once(intake, l, once, NULL),
	    0);
}

static void
use_queries_(const char *interval, long ms)
{
	ck_assert_int_eq(cfg_set_metadata_program("meta", NULL), 0);
	if (NULL != interval)
		ck_assert_int_eq(cfg_set_metadata_refresh_interval(interval,
		    NULL), 0);
	query_ms = ms;
}

static int
pipe_fail_(int fds[2])
{
	(void)fds;
	errno = EMFILE;

	return (-1);
}

static int
pipe_some_(int fds[2])
{
	return (0 < num_pipes-- ? pipe(fds) : pipe_fail_(fds));
}

static void
use_streams_(size_t num)
{
	cfg_stream_list_t	l = cfg_get_streams();
	size_t			i;

	(void)cfg_encoder_list_get(cfg_get_encoders(), "E");
	for (i = 0; i < num; i++)
		ck_assert_int_eq(cfg_stream_set_encoder(cfg_stream_list_get(l,
		    stream_names[i]), l, "E", NULL), 0);
	num_streams = num;
}

static void
use_encoder_(void)
{
	use_streams_(1);
}

/* 'f': fed by the decoder, 'c': copy, 'r': encoder that reads the file */
static void
use_kinds_(const char *kinds)
{
	cfg_stream_list_t	l = cfg_get_streams();
	cfg_encoder_list_t	encoders = cfg_get_encoders();
	size_t			i;

	(void)cfg_encoder_list_get(encoders, "E");
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "R"), encoders, ".raw", NULL), 0);
	for (i = 0; '\0' != kinds[i]; i++) {
		if ('c' == kinds[i])
			continue;
		ck_assert_int_eq(cfg_stream_set_encoder(cfg_stream_list_get(l,
		    stream_names[i]), l, 'f' == kinds[i] ? "E" : "R", NULL),
		    0);
	}
	num_streams = i;
}

START_TEST(test_intake_reports)
{
	const struct script_step	tracks[] = {
		{ "0", "connected" },
		{ "track", "HUP" },
		{ "0", "ended" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	picked[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	hangs[] = {
		{ "0", "connected" },
		{ "2500", "report" },
		{ "3000", "USR1" },
		{ "4000", "report" },
		{ "7500", "report" },
		{ "7500", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	(void)run_(tracks);
	ck_assert_str_eq(reports, "file " PREFIX "list.m3u\n\n"
	    "file " PREFIX "a.raw\n\n"
	    "file " PREFIX "a.raw\n\n"
	    "file " PREFIX "list.m3u\n\n"
	    "file " PREFIX "b.raw\n\n"
	    "file " PREFIX "b.raw\n\n");

	use_("program", "/some/pick", "yes");
	picks = "a";
	(void)run_(picked);
	ck_assert_str_eq(reports, "playlist program /some/pick\n\n"
	    "file " PREFIX "a.raw\n\n"
	    "file " PREFIX "a.raw\n\n"
	    "playlist program /some/pick\n\n");

	use_("file", FILE_A, "yes");
	use_queries_(NULL, 0);
	(void)run_(picked);
	ck_assert_str_eq(reports, "metadata program meta\n\n"
	    "metadata program meta\n\nmetadata program meta\n\n"
	    "metadata program meta\n\nfile " PREFIX
	    "a.raw\n\n");

	use_("file", FILE_A, "no");
	query_ms = 60000;
	expect_(hangs, 0, START "0 query\n2500 > report\n"
	    "2500 metadata program meta\n3000 > USR1\n3000" SKIPPING
	    "4000 > report\n4000 metadata program meta\n5000" LET_GO("meta")
	    "5000 query\n7500 > report\n7500 metadata program meta\n"
	    "7500 > hang-up\n");
	ck_assert_str_eq(reports, "metadata program meta\n\n"
	    "metadata program meta\n\n");
}
END_TEST

START_TEST(test_intake_playlist)
{
	const struct script_step	once[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	again[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "ended" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	expect_(once, 0, START TRACK(0, "   1/2   ", "a") ENDED(0)
	    TRACK(0, "   2/2   ", "b") ENDED(0));
	use_("playlist", LIST, "no");
	expect_(again, 0, START TRACK(0, "   1/2   ", "a") ENDED(0)
	    TRACK(0, "   2/2   ", "b") ENDED(0)
	    TRACK(0, "   1/2   ", "a") "0 > hang-up\n");
}
END_TEST

static const char *
tracks_(void)
{
	static char	 letters[64];
	const char	*trace = script_trace();
	size_t		 num = 0;

	while (NULL != (trace = strstr(trace, "] " PREFIX))) {
		trace += strlen("] " PREFIX);
		letters[num++] = *trace;
	}
	letters[num] = '\0';

	return (letters);
}

static int
is_shuffled_(const char *letters)
{
	int	num[10] = { 0 }, i;

	ck_assert_uint_eq(strlen(letters), 10);
	for (i = 0; i < 10; i++)
		num[letters[i] - 'a']++;
	for (i = 0; i < 10; i++)
		ck_assert_int_eq(num[i], 1);

	return (0 != strcmp(letters, "abcdefghij"));
}

/* One of 3628800 lists stays the same by chance. */
START_TEST(test_intake_shuffle)
{
	struct script_step	steps[14];
	size_t			i;

	ck_assert_int_eq(cfg_intake_set_shuffle(intake, cfg_get_intakes(),
	    "yes", NULL), 0);
	write_list_("abcdefghij");
	memset(steps, 0, sizeof(steps));
	for (i = 0; i < 13; i++) {
		steps[i].when = "track";
		steps[i].what = "ended";
	}
	steps[0].when = "0";
	steps[0].what = "connected";
	ck_assert_int_eq(run_(steps), 0);
	ck_assert(is_shuffled_(tracks_()));

	steps[1].what = "HUP";
	steps[2].when = "0";
	ck_assert_int_eq(run_(steps), 0);
	ck_assert(is_shuffled_(&tracks_()[1]));
}
END_TEST

START_TEST(test_intake_rel_to_list)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_file_(DIRECTORY "/list.m3u", "x.raw\n", 6);
	write_file_(DIRECTORY "/x.raw", "x", 1);
	use_("playlist", DIRECTORY "/list.m3u", "yes");
	expect_(steps, 0, START
	    "0 log 3: x.raw: No such file or directory\n");
	ck_assert_int_eq(cfg_intake_set_rel_to_list(intake, cfg_get_intakes(),
	    "yes", NULL), 0);
	expect_(steps, 0, START
	    "0 log 6: " PREFIX "dir/x.raw: unable to extract metadata\n"
	    "0 log 5: streaming: x (" PREFIX "dir/x.raw)\n"
	    "0 < track [   1/1   ] x x\n0 > ended\n");
}
END_TEST

START_TEST(test_intake_nothing_to_play)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	later[] = {
		{ "0", "connected" },
		{ "end", "nothing" },
		{ "700", "USR1" },
		{ "800", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("");
	expect_(later, GAVE_UP, START "0 log 4: " LIST ": playlist empty\n"
	    "0 log 3: " LIST ": nothing to stream; giving up\n0 < end\n"
	    "0 > nothing\n700 > USR1\n700" NO_TRACK "800 > hang-up\n");
	expect_(steps, GAVE_UP, START "0 log 4: " LIST ": playlist empty\n"
	    "0 log 3: " LIST ": nothing to stream; giving up\n" GOODBYE(0));
	ck_assert_int_eq(unlink(LIST), 0);
	expect_(steps, GAVE_UP, START "0 log 3: " LIST
	    ": No such file or directory\n" GOODBYE(0));
	use_("program", "/some/pick", "no");
	expect_(steps, GAVE_UP, START "0 pick\n0 log 3: /some/pick: output read"
	    " error: EOF\n0 log 3: /some/pick: nothing to stream; giving up"
	    "\n" GOODBYE(0));
	picks = NULL;
	expect_(steps, GAVE_UP, START "0 pick\n0 log 3: /some/pick: nothing to"
	    " stream; giving up\n" GOODBYE(0));
}
END_TEST

START_TEST(test_intake_playlist_program)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "HUP" },
		{ "0", "ended" },
		{ "track", "ended" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	use_("program", "/some/pick", "no");
	picks = "ab";
	expect_(steps, GAVE_UP, START "0 pick\n" TRACK(0, "pick", "a")
	    "0 > HUP\n0 > ended\n0" REREAD "0 pick\n"
	    TRACK(0, "pick", "b") ENDED(0)
	    "0 pick\n0 log 3: /some/pick: output read error: EOF\n"
	    "0 pick\n0 log 3: /some/pick: output read error: EOF\n"
	    "0 log 3: /some/pick: nothing to stream; giving up\n" GOODBYE(0));
}
END_TEST

START_TEST(test_intake_first_connection_fails)
{
	const struct script_step	steps[] = {
		{ "100", "not connected" },
		{ "5100", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_list_("a");
	expect_(steps, 0, "100 > not connected\n5100 > connected\n"
	    UNTAGGED(5100, "a") UP(5100, "5.0") NAMED(5100, "a")
	    "5100 < track [   1/1   ] " PREFIX "a a\n5100 > ended\n");
}
END_TEST

/* The programs of a skipped or lost track are ended before anything else. */
START_TEST(test_intake_playlist_program_lost)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "lost" },
		{ "5000", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_("program", "/some/pick", "no");
	picks = "ab";
	expect_(steps, 0, START "0 pick\n" TRACK(0, "pick", "a") "0 > lost\n"
	    "5000 > connected\n5000 pick\n" UNTAGGED(5000, "b")
	    UP(5000, "5.0") NAMED(5000, "b")
	    "5000 < track [pick] " PREFIX "b b\n5000 > hang-up\n");
}
END_TEST

START_TEST(test_intake_encoder)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "USR1" },
		{ "skip", "nothing" },
		{ "700", "ended" },
		{ "track", "lost" },
		{ "6000", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	use_encoder_();
	write_list_("abc");
	expect_(steps, 0, START
	    UNTAGGED(0, "a") CODEC(0, PREFIX "a")
	    NAMED(0, "a") FED(0) "0 < track [   1/3   ] " PREFIX "a e\n"
	    "0 > USR1\n0" SKIPPING "0 < skip\n0 > nothing\n700 > ended\n"
	    UNTAGGED(700, "b") CODEC(700, PREFIX "b")
	    NAMED(700, "b") FED(700) "700 < track [   2/3   ] " PREFIX "b e\n"
	    "700 > lost\n6000 > connected\n"
	    UNTAGGED(6000, "c") CODEC(6000, PREFIX "c") UP(6000, "5.3")
	    NAMED(6000, "c") FED(6000) "6000 < track [   3/3   ] " PREFIX
	    "c e\n"
	    "6000 > ended\n");
}
END_TEST

START_TEST(test_intake_encoder_reads_files)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	errs[] = {
		{ "0", "connected" },
		{ "500", "worker errs" },
		{ NULL, NULL }
	};
	cfg_encoder_list_t		encoders = cfg_get_encoders();

	use_encoder_();
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "E"), encoders, ".raw", NULL), 0);
	write_list_("a");
	expect_(steps, 0, START UNTAGGED(0, "a") ENCODE(0, PREFIX "a")
	    NAMED(0, "a") "0 < track [   1/1   ] " PREFIX "a e\n"
	    ENDED(0));

	refuses = STREAMER_ENCODER;
	is_silent = 1;
	ck_assert_int_eq(run_(errs), 1);
	ck_assert_ptr_eq(strstr(script_trace(), "streaming"), NULL);
}
END_TEST

START_TEST(test_intake_encoder_reads_files_fails)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "ended" },
		{ "2000", "USR1" },
		{ "skip", "ended" },
		{ "3000", "lost" },
		{ "3000", "connected" },
		{ "5000", "ended" },
		{ NULL, NULL }
	};
	const char			*how[] = {
		"exited with code 3", "ended by signal 9"
	};
	cfg_encoder_list_t		 encoders = cfg_get_encoders();
	char				 expected[2048];
	int				 i;

	use_encoder_();
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "E"), encoders, ".raw", NULL), 0);
	write_list_("abcd");
	codec_ms[STREAMER_ENCODER] = 500;
	for (i = 0; i < 2; i++) {
		encoder_status = system(0 == i ? "exit 3" : "kill -9 $$");
		(void)snprintf(expected, sizeof(expected), "%s%s%s%s%s%s%s",
		    START UNTAGGED(0, "a") ENCODE(0, PREFIX "a") NAMED(0, "a")
		    "0 < track [   1/4   ] " PREFIX "a e\n1000 > ended\n"
		    "1000 log 4: encoder ", how[i], ": " PREFIX
		    "a.raw: encoder\n",
		    UNTAGGED(1000, "b") ENCODE(1000, PREFIX "b")
		    NAMED(1000, "b") "1000 < track [   2/4   ] " PREFIX
		    "b e\n2000 > USR1\n2000" SKIPPING "2000 < skip\n"
		    "2000 > ended\n",
		    UNTAGGED(2000, "c") ENCODE(2000, PREFIX "c")
		    NAMED(2000, "c") "2000 < track [   3/4   ] " PREFIX
		    "c e\n3000 > lost\n3000 > connected\n"
		    UNTAGGED(3000, "d") ENCODE(3000, PREFIX "d")
		    UP(3000, "0.0") NAMED(3000, "d") "3000 < track [   4/4   ] " PREFIX
		    "d e\n5000 > ended\n5000 log 4: encoder ", how[i],
		    ": " PREFIX "d.raw: encoder\n");
		expect_(steps, 0, expected);
	}
}
END_TEST

START_TEST(test_intake_encoder_not_started)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ NULL, NULL }
	};
	const struct script_step	errs[] = {
		{ "0", "connected" },
		{ "500", "worker errs" },
		{ NULL, NULL }
	};
	char				expected[1024];

	use_encoder_();
	write_list_("a");
	refuses = STREAMER_ENCODER;
	codec_ms[STREAMER_DECODER] = -1;
	expect_(steps, 0, START UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    "0 encode " PREFIX "a\n2000" LET_GO("decoder"));

	is_silent = 1;
	ck_assert_int_eq(run_(errs), 1);

	intake_libc.pipe = pipe_fail_;
	(void)snprintf(expected, sizeof(expected), "%s%s\n2000%s", START
	    UNTAGGED(0, "a") DECODE(0, PREFIX "a") "0 log 3: pipe: ",
	    strerror(EMFILE), LET_GO("decoder"));
	expect_(steps, 0, expected);
}
END_TEST

/* 100 errors in a row are allowed, and a skipped track isn't one. */
START_TEST(test_intake_decoder_skipped)
{
	const struct script_step	steps[] = {
		{ "0", "stopped" },
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "1000", "continues" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const char			missing[] = BUILDDIR "/" PREFIX
					    "none.raw\n";
	const char			tracks[] = BUILDDIR "/" PREFIX
					    "a.raw\n" BUILDDIR "/" PREFIX
					    "b.raw\n";
	const size_t			len = strlen(missing);
	char				*list;
	int				i;

	list = xcalloc(100 * len + sizeof(tracks), sizeof(char));
	for (i = 0; i < 100; i++)
		memcpy(&list[(size_t)i * len], missing, len);
	memcpy(&list[100 * len], tracks, sizeof(tracks));
	write_file_(LIST, list, strlen(list));
	xfree(list);

	use_encoder_();
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n500" SKIPPING), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), " encode " PREFIX "a"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "< track [ 102/102 ] " PREFIX
	    "b e\n"), NULL);
}
END_TEST

START_TEST(test_intake_encoder_ends_first)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "nothing" },
		{ "500", "decoder writes" },
		{ "1000", "ended" },
		{ "1500", "decoder writes" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_encoder_();
	write_list_("ab");
	is_lasting = 1;
	codec_ms[STREAMER_DECODER] = -1;
	expect_(steps, 0, START UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    ENCODE(0, PREFIX "a") GETS(0, "a") NAMED(0, "a")
	    "0 < track [   1/2   ] " PREFIX "a e\n0 > nothing\n"
	    "500 > decoder writes\n" GETS(500, "a") "1000 > ended\n"
	    FED(1000) "1500 > decoder writes\n"
	    "1500 nobody reads from the decoder\n3000" LET_GO("decoder")
	    "3000" EARLY("exited with code 0", "a")
	    UNTAGGED(3000, "b") DECODE(3000, PREFIX "b")
	    ENCODE(3000, PREFIX "b") GETS(3000, "b") NAMED(3000, "b")
	    "3000 < track [   2/2   ] " PREFIX "b e\n3000 > hang-up\n"
	    FED(3000));
}
END_TEST

START_TEST(test_intake_encoder_fails)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "encoder closes" },
		{ "500", "decoder writes" },
		{ "1000", "decoder writes" },
		{ "2000", "ended" },
		{ "track", "decoder closes" },
		{ "3000", "ended" },
		{ NULL, NULL }
	};
	const char			*how[] = {
		EARLY("exited with code 3", "a"),
		EARLY("ended by signal 9", "a")
	};
	char				expected[2048];
	int				i;

	use_encoder_();
	write_list_("ab");
	is_lasting = 1;
	for (i = 0; i < 2; i++) {
		encoder_status = system(0 == i ? "exit 3" : "kill -9 $$");
		(void)snprintf(expected, sizeof(expected), "%s%s%s%s", START
		    UNTAGGED(0, "a") DECODE(0, PREFIX "a")
		    ENCODE(0, PREFIX "a") GETS(0, "a") NAMED(0, "a")
		    "0 < track [   1/2   ] " PREFIX "a e\n"
		    "0 > encoder closes\n500 > decoder writes\n"
		    "1000 > decoder writes\n"
		    "1000 nobody reads from the decoder\n2000 > ended\n",
		    "2000", how[i],
		    UNTAGGED(2000, "b") DECODE(2000, PREFIX "b")
		    ENCODE(2000, PREFIX "b") GETS(2000, "b") NAMED(2000, "b")
		    "2000 < track [   2/2   ] " PREFIX "b e\n"
		    "2000 > decoder closes\n" FED(2000) ENDED(3000));
		expect_(steps, 0, expected);
	}

	codec_ms[STREAMER_ENCODER] = -1;
	(void)run_(steps);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4000" LET_GO("encoder")),
	    NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "before the end"), NULL);
}
END_TEST

static ssize_t
read_fail_(int fd, void *buf, size_t size)
{
	(void)fd;
	(void)buf;
	(void)size;
	errno = EIO;

	return (-1);
}

/* The error is an old one. */
static ssize_t
read_end_(int fd, void *buf, size_t size)
{
	(void)fd;
	(void)buf;
	(void)size;
	errno = EPIPE;

	return (0);
}

START_TEST(test_intake_decoder_unreadable)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	char				expected[1024];

	use_encoder_();
	write_list_("a");
	relay_libc.read = read_fail_;
	(void)snprintf(expected, sizeof(expected), "%s%s\n%s", START
	    UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    "0 log 3: decoder: output read error: ", strerror(EIO),
	    ENCODE(0, PREFIX "a") FED(0) NAMED(0, "a")
	    "0 < track [   1/1   ] " PREFIX "a e\n" ENDED(0));
	expect_(steps, 0, expected);

	relay_libc.read = read_end_;
	expect_(steps, 0, START UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    ENCODE(0, PREFIX "a") FED(0) NAMED(0, "a")
	    "0 < track [   1/1   ] " PREFIX "a e\n" ENDED(0));
}
END_TEST

START_TEST(test_intake_file)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "USR1" },
		{ "skip", "ended" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const char	track[] = "0 log 6: " FILE_A ": unable to extract"
			    " metadata\n0 log 5: streaming: " PREFIX "a ("
			    FILE_A ")\n0 < track [] " PREFIX "a a\n";
	char		expected[2048];

	use_("file", FILE_A, "no");
	(void)snprintf(expected, sizeof(expected), "%s%s%s%s%s%s%s", START,
	    track, "0 > ended\n", track, "0 > USR1\n0" SKIPPING
	    "0 < skip\n0 > ended\n", track, "0 > hang-up\n");
	expect_(steps, 0, expected);

	use_("file", FILE_A, "yes");
	(void)snprintf(expected, sizeof(expected), "%s%s%s", START, track,
	    "0 > ended\n");
	expect_(steps, 0, expected);
}
END_TEST

/* USR1 only counts for a track that has been chosen and isn't over. */
START_TEST(test_intake_usr1)
{
	const struct script_step	steps[] = {
		{ "0", "USR1" },
		{ "100", "connected" },
		{ "track", "nothing" },
		{ "500", "USR1" },
		{ "500", "USR1" },
		{ "600", "USR1" },
		{ "900", "ended" },
		{ "track", "lost" },
		{ "2000", "USR1" },
		{ "3000", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_list_("abc");
	expect_(steps, 0, "0 > USR1\n0" NO_TRACK "100 > connected\n"
	    TRACK(100, "   1/3   ", "a") "100 > nothing\n500 > USR1\n"
	    "500 > USR1\n500" SKIPPING "500" NO_TRACK "500 < skip\n"
	    "600 > USR1\n600" NO_TRACK "900 > ended\n"
	    TRACK(900, "   2/3   ", "b") "900 > lost\n2000 > USR1\n"
	    "2000" NO_TRACK "3000 > connected\n"
	    UNTAGGED(3000, "c") UP(3000, "2.1") NAMED(3000, "c")
	    "3000 < track [   3/3   ] " PREFIX "c c\n" ENDED(3000));
}
END_TEST

START_TEST(test_intake_usr1_meanwhile)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "USR1" },
		{ "1000", "USR1" },
		{ "2500", "USR1" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_("program", "/some/pick", "no");
	use_queries_(NULL, 1000);
	use_encoder_();
	picks = "ab";
	pick_ms = 2000;
	expect_(steps, 0, START "0 pick\n1000 > USR1\n1000 > USR1\n"
	    "1000" NO_TRACK "1000" NO_TRACK "2000 query\n2500 > USR1\n"
	    "2500" SKIPPING "3000 pick\n5000 query\n"
	    CODEC(6000, "[unknown]")
	    "6000 log 5: streaming: S2 (" PREFIX "b.raw)\n" FED(6000)
	    "6000 < track [pick] T2 e\n6000 > hang-up\n");
}
END_TEST

/* A program that fails after the skip is no error. */
START_TEST(test_intake_usr1_not_opened)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_list_("ab");
	use_queries_(NULL, 1000);
	failed_query = 1;
	expect_(steps, 0, START "0 query\n500 > USR1\n"
	    "500" SKIPPING
	    "1000 query\n2000 log 5: streaming: S2 (" PREFIX "b.raw)\n"
	    "2000 < track [   2/2   ] T2 b\n2000 > ended\n");
}
END_TEST

START_TEST(test_intake_hup)
{
	const struct script_step	steps[] = {
		{ "0", "HUP" },
		{ "0", "connected" },
		{ "track", "list cab" },
		{ "0", "ended" },
		{ "track", "HUP" },
		{ "0", "list bc" },
		{ "0", "ended" },
		{ "track", "list ac" },
		{ "0", "HUP" },
		{ "0", "ended" },
		{ NULL, NULL }
	};

	write_list_("ab");
	expect_(steps, 0, "0 > HUP\n0 > connected\n0" REREAD
	    TRACK(0, "   1/2   ", "a") "0 > list cab\n0 > ended\n"
	    "0 log 5: rereading playlist\n"
	    TRACK(0, "   3/3   ", "b") "0 > HUP\n0 > list bc\n0 > ended\n"
	    "0" REREAD "0 log 5: rereading playlist\n"
	    TRACK(0, "   2/2   ", "c") "0 > list ac\n0 > HUP\n0 > ended\n"
	    "0" REREAD "0 log 5: rereading playlist\n");
}
END_TEST

START_TEST(test_intake_hup_removed)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "list b" },
		{ "0", "HUP" },
		{ "0", "ended" },
		{ "track", "no list" },
		{ "0", "HUP" },
		{ "0", "ended" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	expect_(steps, GAVE_UP, START TRACK(0, "   1/2   ", "a") "0 > list b\n"
	    "0 > HUP\n0 > ended\n0" REREAD "0 log 5: rereading playlist\n"
	    "0 log 5: " FILE_A ": no longer in playlist; starting from the"
	    " top\n" TRACK(0, "   1/1   ", "b") "0 > no list\n0 > HUP\n"
	    "0 > ended\n0" REREAD "0 log 5: rereading playlist\n"
	    "0 log 3: " LIST ": No such file or directory\n" GOODBYE(0));
}
END_TEST

START_TEST(test_intake_usr2)
{
	const struct script_step	steps[] = {
		{ "0", "USR2" },
		{ "100", "connected" },
		{ "update", "nothing" },
		{ "500", "USR2" },
		{ "update", "nothing" },
		{ "900", "USR2" },
		{ "1000", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	without[] = {
		{ "0", "USR2" },
		{ "100", "connected" },
		{ "500", "USR2" },
		{ "900", "ended" },
		{ NULL, NULL }
	};

	write_list_("a");
	expect_(without, 0, "0 > USR2\n100 > connected\n"
	    TRACK(100, "   1/1   ", "a") "500 > USR2\n900 > ended\n");

	use_queries_(NULL, 0);
	failed_query = 4;
	expect_(steps, 0, "0 > USR2\n100 > connected\n100 query\n"
	    "100 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "100 log 6: running metadata program: meta\n"
	    "100 query\n100 < track [   1/1   ] T1 a\n100 < update T2\n"
	    "100 > nothing\n"
	    "500 > USR2\n500 log 6: running metadata program: meta\n"
	    "500 query\n500 < update T3\n500 > nothing\n900 > USR2\n"
	    "900 log 6: running metadata program: meta\n900 query\n"
	    "900 log 3: meta: exited with error code 3\n"
	    "900 log 4: metadata update failed; keeping the current metadata"
	    "\n1000 > ended\n");

	ck_assert_int_eq(cfg_set_metadata_no_updates("yes", NULL), 0);
	ck_assert_int_eq(cfg_set_metadata_refresh_interval("1", NULL), 0);
	expect_(without, 0, "0 > USR2\n100 > connected\n100 query\n"
	    "100 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "100 < track [   1/1   ] T1 a\n500 > USR2\n900 > ended\n");
}
END_TEST

#define QUERY(ms)	#ms " log 6: running metadata program: meta\n" \
			    #ms " query\n"

START_TEST(test_intake_decodes_meanwhile)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "slow" },
		{ "1000", "USR2" },
		{ "2000", "decoder writes" },
		{ "3000", "decoder closes" },
		{ "update", "ended" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "yes");
	use_encoder_();
	use_queries_(NULL, 0);
	is_lasting = 1;
	expect_(steps, 0, START "0 query\n" DECODE(0, "[unknown]")
	    ENCODE(0, "[unknown]") GETS(0, "a") "0 log 5: streaming: S1 ("
	    FILE_A ")\n0 < track [] T1 e\n0 > slow\n1000 > USR2\n"
	    QUERY(1000) "2000 > decoder writes\n" GETS(2000, "a")
	    "3000 > decoder closes\n" FED(3000) "6000 < update T2\n"
	    "6000 > ended\n");
}
END_TEST

/* The time counts from the end of the last query, however long it took. */
START_TEST(test_intake_interval)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "8200", "USR2" },
		{ "10000", "ended" },
		{ "12000", "ended" },
		{ NULL, NULL }
	};

	write_list_("ab");
	use_queries_("2", 1500);
	expect_(steps, 0, START "0 query\n"
	    "1500 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "1500 < track [   1/2   ] T1 a\n"
	    QUERY(3500) "5000 < update T2\n" QUERY(7000) "8200 > USR2\n"
	    "8500 log 6: running metadata program: meta\n"
	    "8500 query\n8500 < update T3\n10000 > ended\n10000 query\n"
	    "11500 log 5: streaming: S5 (" PREFIX "b.raw)\n"
	    "11500 < track [   2/2   ] T5 b\n12000 > ended\n");
}
END_TEST

/* As soon as the last one has ended, but at most once a second. */
START_TEST(test_intake_interval_0)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "3300", "USR1" },
		{ "4100", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	slow[] = {
		{ "0", "connected" },
		{ "3000", "USR1" },
		{ "9000", "ended" },
		{ NULL, NULL }
	};

	write_list_("a");
	use_queries_("0", 0);
	expect_(steps, 0, START "0 query\n"
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/1   ] T1 a\n" QUERY(1000) "1000 < update T2\n"
	    QUERY(2000) "2000 < update T3\n" QUERY(3000) "3000 < update T4\n"
	    "3300 > USR1\n3300" SKIPPING "3300 < skip\n4100 > ended\n");
	use_queries_("0", 1300);
	expect_(slow, 0, START "0 query\n"
	    "1300 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "1300 log 6: running metadata program: meta\n"
	    "1300 query\n1300 < track [   1/1   ] T1 a\n"
	    "2600 log 6: running metadata program: meta\n"
	    "2600 query\n2600 < update T2\n3000 > USR1\n3000" SKIPPING
	    "3000 < skip\n9000 > ended\n");
	use_queries_("2147483647", 0);
	expect_(slow, 0, START "0 query\n"
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/1   ] T1 a\n3000 > USR1\n3000" SKIPPING
	    "3000 < skip\n9000 > ended\n");
}
END_TEST

/* The server doesn't answer, so the stream process reads nothing. */
START_TEST(test_intake_never_blocks)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "3000000", "USR1" },
		{ "3000500", "listens" },
		{ "skip", "ended" },
		{ NULL, NULL }
	};

	write_list_("a");
	use_queries_("0", 0);
	log_set_verbosity(1);
	ck_assert_int_eq(run_(steps), 0);
	/* one for the track, and one for each full second before USR1 */
	ck_assert_int_eq(num_queries, 1 + 2999);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3000000" SKIPPING), NULL);
	/* a title and a skip */
	ck_assert_uint_eq(most_waiting, 2);
	ck_assert_int_eq(num_messages, 1 + 2);
}
END_TEST

START_TEST(test_intake_newest_title)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "1000", "USR2" },
		{ "2000", "USR2" },
		{ "3000", "USR2" },
		{ "4000", "listens" },
		{ "5000", "USR2" },
		{ "6000", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	skip[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "1000", "USR2" },
		{ "2000", "USR2" },
		{ "3000", "USR1" },
		{ "4000", "listens" },
		{ "5000", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	next[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "1000", "USR2" },
		{ "2000", "USR2" },
		{ "3000", "ended" },
		{ "4000", "listens" },
		{ "5000", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	slow[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "1000", "USR2" },
		{ "2000", "USR2" },
		{ "2500", "slow" },
		{ "3000", "USR1" },
		{ "4000", "listens" },
		{ "9000", "ended" },
		{ NULL, NULL }
	};

	write_list_("a");
	use_queries_(NULL, 0);
	expect_(steps, 0, START "0 query\n"
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/1   ] T1 a\n0 > deaf\n"
	    "1000 > USR2\n" QUERY(1000) "2000 > USR2\n" QUERY(2000)
	    "3000 > USR2\n" QUERY(3000)
	    "4000 > listens\n4000 < update T2\n4000 < update T4\n"
	    "5000 > USR2\n" QUERY(5000) "5000 < update T5\n"
	    "6000 > ended\n");
	expect_(skip, 0, START "0 query\n"
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/1   ] T1 a\n0 > deaf\n"
	    "1000 > USR2\n" QUERY(1000) "2000 > USR2\n" QUERY(2000)
	    "3000 > USR1\n3000" SKIPPING
	    "4000 > listens\n4000 < update T2\n4000 < skip\n"
	    "5000 > ended\n");
	write_list_("ab");
	expect_(next, 0, START "0 query\n"
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/2   ] T1 a\n0 > deaf\n"
	    "1000 > USR2\n" QUERY(1000) "2000 > USR2\n" QUERY(2000)
	    "3000 > ended\n3000 query\n"
	    "3000 log 5: streaming: S4 (" PREFIX "b.raw)\n"
	    "4000 > listens\n4000 < update T2\n"
	    "4000 < track [   2/2   ] T4 b\n5000 > ended\n");

	use_("stdin", "ignored", "no");
	ck_assert_int_eq(run_(skip), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3000 > USR1\n"
	    "3000 query\n3000 log 5: streaming: S4 (stdin)\n"
	    "4000 > listens\n4000 < update T2\n"
	    "4000 < track [] T4 same input \n5000 > ended\n"), NULL);
	ck_assert_int_eq(run_(slow), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3000 > USR1\n"
	    "3000 query\n4000 > listens\n4000 < update T2\n"
	    "4000 < update T3\n8000 log 5: streaming: S4 (stdin)\n"
	    "8000 < track [] T4 same input \n9000 > ended\n"), NULL);
}
END_TEST

START_TEST(test_intake_stdin)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "nothing" },
		{ "500", "USR1" },
		{ "track", "lost" },
		{ "5500", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	crossing[] = {
		{ "0", "connected" },
		{ "track", "USR1" },
		{ "0", "ended" },
		{ NULL, NULL }
	};
	const char			streaming[] =
					    " log 5: streaming: standard input\n";
	char				expected[1024];

	use_("stdin", "ignored", "no");
	(void)snprintf(expected, sizeof(expected), START "0%s"
	    "0 < track [] - s\n0 > nothing\n500 > USR1\n500%s"
	    "500 < track [] - same input \n500 > lost\n5500 > connected\n"
	    UP(5500, "5.0") "5500%s5500 < track [] - t\n5500 > ended\n",
	    streaming, streaming, streaming);
	expect_(steps, 0, expected);

	(void)snprintf(expected, sizeof(expected), START "0%s"
	    "0 < track [] - d\n0 > USR1\n0 > ended\n0" NO_TRACK, streaming);
	expect_(crossing, 0, expected);

	use_("stdin", "ignored", "yes");
	(void)snprintf(expected, sizeof(expected), START "0%s"
	    "0 < track [] - i\n0 > nothing\n500 > USR1\n", streaming);
	expect_(steps, 0, expected);
}
END_TEST

START_TEST(test_intake_stdin_metadata)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "2600", "USR1" },
		{ "3000", "ended" },
		{ NULL, NULL }
	};

	use_("stdin", "ignored", "no");
	use_queries_(NULL, 1000);
	expect_(steps, 0, START "0 query\n500 > USR1\n1000 query\n"
	    "2000 log 5: streaming: S2 (stdin)\n2000 < track [] T2 s\n"
	    "2600 > USR1\n2600 query\n3000 > ended\n");
}
END_TEST

/* The stream process has no input any more when the program has ended. */
START_TEST(test_intake_stdin_lost_meanwhile)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1500", "USR1" },
		{ "2000", "lost" },
		{ "7000", "connected" },
		{ "8500", "ended" },
		{ NULL, NULL }
	};

	use_("stdin", "ignored", "no");
	use_queries_(NULL, 1000);
	expect_(steps, 0, START "0 query\n"
	    "1000 log 5: streaming: S1 (stdin)\n1000 < track [] T1 s\n"
	    "1500 > USR1\n1500 query\n2000 > lost\n7000 > connected\n"
	    "7000 query\n" UP(8000, "6.0")
	    "8000 log 5: streaming: S3 (stdin)\n"
	    "8000 < track [] T3 t\n8500 > ended\n");
}
END_TEST

START_TEST(test_intake_errors)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "ended" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	never[] = {
		{ "0", "connected" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	char				list[256];
	const char			*trace;
	int				num;

	use_("playlist", LIST, "yes");
	(void)snprintf(list, sizeof(list), "%s/" PREFIX "none.raw\n"
	    "%s/" PREFIX "a\n%s\n", BUILDDIR, BUILDDIR, FILE_A);
	write_file_(LIST, list, strlen(list));
	expect_(steps, 0, START
	    "0 log 3: " BUILDDIR "/" PREFIX "none.raw: No such file or"
	    " directory\n0 log 3: " BUILDDIR "/" PREFIX "a: cannot determine"
	    " file type\n" TRACK(0, "   3/3   ", "a") ENDED(0));

	use_encoder_();
	refuses = STREAMER_DECODER;
	use_("file", FILE_A, "no");
	log_set_verbosity(1);
	ck_assert_int_eq(run_(never), GAVE_UP);
	trace = script_trace();
	for (num = 0; NULL != (trace = strstr(trace, "0 decode "));
	    trace++)
		num++;
	ck_assert_int_eq(num, 101);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n0 log 3: too many errors; giving up\n"), NULL);

	use_("stdin", "ignored", "no");
	use_queries_(NULL, 0);
	failed_query = -1;
	ck_assert_int_eq(run_(never), GAVE_UP);
	ck_assert_int_eq(num_queries, 101);
	ck_assert_ptr_ne(strstr(script_trace(), GOODBYE(0)), NULL);
}
END_TEST

/* The stream process still plays, and its server may block it. */
START_TEST(test_intake_gives_up_while_playing)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "nothing" },
		{ "500", "USR1" },
		{ NULL, NULL }
	};
	const char			expected[] = START "0 query\n"
					    "0 log 5: streaming: S1 (stdin)\n"
					    "0 < track [] T1 s\n0 > nothing\n"
					    "500 > USR1\n500 query\n";

	use_("stdin", "ignored", "no");
	use_queries_(NULL, 0);
	failed_query = 2;
	fails_on = 1;
	ck_assert_int_eq(run_(steps), GAVE_UP);
	ck_assert_int_eq(num_queries, 102);
	ck_assert_int_eq(strncmp(script_trace(), expected, strlen(expected)),
	    0);
	ck_assert_ptr_eq(strstr(script_trace(), "< end"), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "stuck"), NULL);
}
END_TEST

/* With a metadata program, nobody has looked at the file before. */
START_TEST(test_intake_file_missing)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ NULL, NULL }
	};

	use_("file", BUILDDIR "/" PREFIX "none.raw", "yes");
	use_queries_(NULL, 0);
	expect_(steps, 0, START "0 query\n0 log 3: " BUILDDIR "/" PREFIX
	    "none.raw: No such file or directory\n");
}
END_TEST

START_TEST(test_intake_named)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	cfg_stream_t			s = cfg_stream_list_get(
					    cfg_get_streams(), CFG_DEFAULT);

	ck_assert_int_eq(cfg_stream_set_intake(s, cfg_get_streams(), "other",
	    NULL), 0);
	intake = cfg_intake_list_get(cfg_get_intakes(), "other");
	use_("file", FILE_A, "yes");
	use_queries_(NULL, 0);
	names = "ALT ";
	expect_(steps, 0, START "0 query\n0 log 5: streaming: [unknown] ("
	    FILE_A ")\n0 < track [] T1 a\n0 > ended\n");
}
END_TEST

START_TEST(test_intake_normalizes_metadata)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "yes");
	use_queries_(NULL, 0);
	spaces = "  ";
	expect_(steps, 0, START "0 query\n0 log 5: streaming:   S1   ("
	    FILE_A ")\n0 < track []   T1   a\n0 > ended\n");
	ck_assert_int_eq(cfg_set_metadata_normalize_strings("yes", NULL), 0);
	expect_(steps, 0, START "0 query\n0 log 5: streaming: S1 ("
	    FILE_A ")\n0 < track [] T1 a\n0 > ended\n");
}
END_TEST

/* A track that plays starts the count again; one that is refused doesn't. */
START_TEST(test_intake_refused)
{
	struct script_step	steps[204];
	const char		*trace;
	int			i, num;

	use_("stdin", "ignored", "no");
	memset(steps, 0, sizeof(steps));
	steps[0].when = "0";
	steps[0].what = "connected";
	for (i = 1; i < 203; i++) {
		steps[i].when = "track";
		steps[i].what = 100 == i ? "lost" : "refused";
		if (101 == i) {
			steps[i].when = "0";
			steps[i].what = "connected";
		}
	}
	ck_assert_int_eq(run_(steps), GAVE_UP);
	trace = script_trace();
	for (num = 0; NULL != (trace = strstr(trace, "< track")); trace++)
		num++;
	ck_assert_int_eq(num, 201);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n0 > refused\n0 log 3: too many errors; giving up\n"), NULL);
}
END_TEST

static void
expect_starts_(const char *expected)
{
	char		 starts[1024] = "";
	const char	*line, *end;

	for (line = script_trace(); '\0' != *line; line = end + 1) {
		end = strchr(line, '\n');
		ck_assert_ptr_ne(end, NULL);
		if (NULL == strstr(line, "< track") ||
		    end < strstr(line, "< track"))
			continue;
		(void)snprintf(&starts[strlen(starts)],
		    sizeof(starts) - strlen(starts), "%ld ", atol(line));
	}
	ck_assert_str_eq(starts, expected);
}

#define EMPTY	{ "track", "ended empty" }
#define REFUSED	{ "track", "refused empty" }

START_TEST(test_intake_ends_at_once)
{
	const struct {
		struct script_step	 steps[12];
		const char		*starts;
		int			 status;
	}		cases[] = {
		{ { { "0", "connected" }, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
		    { "track", "hang-up" } }, "0 0 0 1000 2000 3000 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, { "track", "ended" },
		    EMPTY, EMPTY, EMPTY, { "track", "hang-up" } },
		    "0 0 0 0 0 0 1000 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, { "track", "lost" },
		    { "0", "connected" }, EMPTY, EMPTY, EMPTY,
		    { "track", "hang-up" } }, "0 0 0 0 0 0 1000 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, { "track", "USR1" },
		    { "skip", "ended empty" }, EMPTY, EMPTY, EMPTY,
		    { "track", "hang-up" } }, "0 0 0 0 0 0 1000 ", 0 },
		{ { { "0", "connected" }, { "1000", "ended empty" },
		    { "2000", "ended empty" }, { "3000", "ended empty" },
		    { "4000", "ended empty" }, { "track", "hang-up" } },
		    "0 1000 2000 3000 4000 ", 0 },
		{ { { "0", "connected" }, { "999", "ended empty" },
		    { "1998", "ended empty" }, { "2997", "ended empty" },
		    { "track", "hang-up" } }, "0 999 1998 2998 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, EMPTY,
		    { "300", "USR1" }, { "600", "HUP" }, EMPTY,
		    { "track", "hang-up" } }, "0 0 0 1000 2000 ", 0 },
		{ { { "0", "connected" }, REFUSED, REFUSED, REFUSED, REFUSED,
		    { "track", "hang-up" } }, "0 0 0 0 0 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, EMPTY,
		    { "300", "control ends" } }, "0 0 0 ", 0 },
		{ { { "0", "connected" }, EMPTY, EMPTY, EMPTY,
		    { "300", "invalid" } }, "0 0 0 ", 1 }
	};

	use_("file", FILE_A, "no");
	log_set_verbosity(1);
	ck_assert_int_eq(run_(cases[_i].steps), cases[_i].status);
	expect_starts_(cases[_i].starts);
}
END_TEST

START_TEST(test_intake_ends_at_once_forever)
{
	struct script_step	steps[104];
	char			expected[1024] = "0 0 0 ";
	int			i;

	use_("file", FILE_A, "no");
	log_set_verbosity(1);
	memset(steps, 0, sizeof(steps));
	steps[0].when = "0";
	steps[0].what = "connected";
	for (i = 1; i <= 101; i++) {
		steps[i].when = "track";
		steps[i].what = "ended empty";
		if (3 < i)
			(void)snprintf(&expected[strlen(expected)],
			    sizeof(expected) - strlen(expected), "%d ",
			    (i - 3) * 1000);
	}
	steps[i].when = "end";
	steps[i].what = "hang-up";
	ck_assert_int_eq(run_(steps), GAVE_UP);
	expect_starts_(expected);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n98000 log 3: too many errors; giving up\n"), NULL);
}
END_TEST

START_TEST(test_intake_ends_without_time)
{
	struct script_step	steps[105];
	char			when[103][16];
	int			i;

	use_("file", FILE_A, "no");
	log_set_verbosity(1);
	memset(steps, 0, sizeof(steps));
	steps[0].when = "0";
	steps[0].what = "connected";
	for (i = 1; i <= 102; i++) {
		(void)snprintf(when[i], sizeof(when[i]), "%d", i * 1000);
		steps[i].when = when[i];
		steps[i].what = "ended empty";
	}
	steps[i].when = "track";
	steps[i].what = "hang-up";
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_eq(strstr(script_trace(), "too many errors"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n102000 < track"), NULL);
}
END_TEST

START_TEST(test_intake_ends_at_once_last)
{
	const struct script_step	steps[] = {
		{ "0", "connected" }, EMPTY, EMPTY, EMPTY,
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("aaa");
	ck_assert_int_eq(run_(steps), 0);
	expect_starts_("0 0 0 ");
	ck_assert_int_eq(script_now(), 0);
}
END_TEST

START_TEST(test_intake_ends_at_once_streams)
{
	const struct script_step	both[] = {
		{ "0", "connected" }, { "0", "2 connected" },
		{ "track 2", "ended empty" }, { "0", "2 ended empty" },
		{ "track 2", "ended empty" }, { "0", "2 ended empty" },
		{ "track 2", "ended empty" }, { "0", "2 ended empty" },
		{ "track 2", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	one[] = {
		{ "0", "connected" }, { "0", "2 connected" },
		{ "track 2", "ended empty" }, { "0", "2 ended at 1" },
		{ "track 2", "ended empty" }, { "0", "2 ended at 2" },
		{ "track 2", "ended empty" }, { "0", "2 ended at 3" },
		{ "track 2", "control ends" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "no");
	log_set_verbosity(1);
	num_streams = 2;
	ck_assert_int_eq(run_(both), 0);
	expect_starts_("0 0 0 0 0 0 1000 1000 ");
	ck_assert_int_eq(run_(one), 0);
	expect_starts_("0 0 0 0 0 0 0 0 ");
}
END_TEST

static void
write_tagged_(size_t title_len)
{
	const size_t	 frame = title_len + 1, tag = frame + 10;
	char		*data = calloc(tag + 10, 1);

	ck_assert_ptr_ne(data, NULL);
	memcpy(data, "ID3\3", 4);
	data[6] = (char)(tag >> 21 & 0x7f);
	data[7] = (char)(tag >> 14 & 0x7f);
	data[8] = (char)(tag >> 7 & 0x7f);
	data[9] = (char)(tag & 0x7f);
	memcpy(&data[10], "TIT2", 4);
	data[14] = (char)(frame >> 24 & 0xff);
	data[15] = (char)(frame >> 16 & 0xff);
	data[16] = (char)(frame >> 8 & 0xff);
	data[17] = (char)(frame & 0xff);
	memset(&data[21], 't', title_len);
	write_file_(TAGGED, data, tag + 10);
	free(data);
}

START_TEST(test_intake_long_metadata)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	cfg_encoder_list_t		encoders = cfg_get_encoders();

	use_("file", TAGGED, "yes");
	write_tagged_(5);
	expect_(steps, 0, START "0 log 5: streaming: ttttt (" TAGGED ")\n"
	    "0 < track [] ttttt I\n0 > ended\n");
	write_tagged_(SENDER_MSG_MAX / 2);
	expect_(steps, 0, START "0 log 3: cannot stream: " TAGGED
	    ": metadata longer than 1048576 bytes\n");
	use_("file", TAGGED, "no");
	ck_assert_int_eq(run_(steps), GAVE_UP);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n0 log 3: too many errors; giving up\n"), NULL);
	use_("file", TAGGED, "yes");
	use_encoder_();
	expect_(steps, 0, START "0 log 3: cannot reencode: " TAGGED
	    ": metadata longer than 1048576 bytes\n");
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "E"), encoders, ".mp3", NULL), 0);
	expect_(steps, 0, START "0 log 3: cannot reencode: " TAGGED
	    ": metadata longer than 1048576 bytes\n");
}
END_TEST

static size_t
packed_len_(const char *name)
{
	mdata_t 	md = mdata_create(), tags;
	char		path[PATH_MAX + 64], *data;
	size_t		len;

	(void)snprintf(path, sizeof(path), "%s%s", real, name);
	ck_assert_int_eq(mdata_set_file(md, path), 0);
	tags = mdata_read_tags(path);
	mdata_set_tags(md, tags);
	mdata_destroy(&tags);
	data = mdata_pack(md, &len);
	xfree(data);
	mdata_destroy(&md);

	return (len);
}

START_TEST(test_intake_tags)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_tagged_(5);
	write_file_(LIST, TAGGED "\n", strlen(TAGGED "\n"));
	tags_ms = 7999;
	expect_(steps, 0, START "7999 log 5: streaming: ttttt (" PREFIX
	    "tagged.mp3)\n7999 < track [   1/1   ] ttttt I\n7999 > ended\n");
	ck_assert_int_eq(num_tags, 1);

	write_list_("ab");
	tags_ms = 5000;
	expect_(steps, 0, START TRACK(5000, "   1/2   ", "a") ENDED(5000)
	    TRACK(10000, "   2/2   ", "b") ENDED(10000));
	ck_assert_int_eq(num_tags, 2);
}
END_TEST

START_TEST(test_intake_tags_time_out)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	stopped[] = {
		{ "0", "stopped" },
		{ "0", "connected" },
		{ "track", "ended" },
		{ "track", "nothing" },
		{ "20000", "continues" },
		{ "21000", "ended" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_list_("ab");
	tags_ms = -1;
	expect_(steps, 0, START NO_TAGS(8000, "a", "timeout")
	    "8000 no more tags\n" NAMED(8000, "a")
	    "8000 < track [   1/2   ] " PREFIX "a a\n" ENDED(8000)
	    NO_TAGS(16000, "b", "timeout")
	    "16000 no more tags\n" NAMED(16000, "b")
	    "16000 < track [   2/2   ] " PREFIX "b b\n" ENDED(16000));

	write_list_("abc");
	tags_ms = 0;
	expect_(stopped, 0, "0 > stopped\n" START
	    NO_TAGS(8000, "a", "timeout") NAMED(8000, "a")
	    "8000 < track [   1/3   ] " PREFIX "a a\n" ENDED(8000)
	    NO_TAGS(16000, "b", "timeout") NAMED(16000, "b")
	    "16000 < track [   2/3   ] " PREFIX "b b\n16000 > nothing\n"
	    "20000 > continues\n20000 no more tags\n20000 no more tags\n"
	    ENDED(21000) TRACK(21000, "   3/3   ", "c") ENDED(21000));
}
END_TEST

START_TEST(test_intake_tags_fail)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const char			*track = NAMED(0, "a")
					    "0 < track [   1/1   ] " PREFIX
					    "a a\n" ENDED(0);
	char				 expected[1024];

	write_list_("a");
	tags_status = SIGSEGV;
	(void)snprintf(expected, sizeof(expected), START
	    NO_TAGS(0, "a", "signal 11") "%s", track);
	expect_(steps, 0, expected);
	tags_status = system("exit 1");
	(void)snprintf(expected, sizeof(expected), START
	    NO_TAGS(0, "a", "invalid") "%s", track);
	expect_(steps, 0, expected);
	tags_status = -1;
	(void)snprintf(expected, sizeof(expected), START
	    NO_TAGS(0, "a", "%s") "%s", strerror(EAGAIN), track);
	expect_(steps, 0, expected);

	write_tagged_(5);
	use_("file", TAGGED, "yes");
	tags_status = SIGSEGV;
	expect_(steps, 0, START "0 log 4: " TAGGED
	    ": failed to read tags: signal 11\n0 log 5: streaming: " PREFIX
	    "tagged (" TAGGED ")\n0 < track [] " PREFIX "tagged I\n"
	    ENDED(0));
	use_("playlist", LIST, "yes");

	use_encoder_();
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "0 encode " PREFIX "a\n"),
	    NULL);
}
END_TEST

START_TEST(test_intake_tags_not_confined)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	tags_status = system("exit 2");
	expect_(steps, GAVE_UP, START GOODBYE(0));
}
END_TEST

START_TEST(test_intake_tags_skipped)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "2000", "USR1" },
		{ "3000", "HUP" },
		{ "3500", "USR1" },
		{ "4000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "2000", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	gone[] = {
		{ "0", "connected" },
		{ "2000", "worker ends" },
		{ NULL, NULL }
	};

	write_list_("abc");
	tags_ms = -1;
	expect_(steps, 0, START "2000 > USR1\n2000" SKIPPING
	    "2000 no more tags\n3000 > HUP\n3000" REREAD
	    "3500 > USR1\n3500" SKIPPING "3500 no more tags\n"
	    "3500 log 5: rereading playlist\n4000 > hang-up\n"
	    "4000 no more tags\n");
	expect_(ends, 0, START "2000 > control ends\n2000 no more tags\n");
	expect_(gone, 0, START "2000 > worker ends\n");
}
END_TEST

START_TEST(test_intake_tags_resolved)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	write_tagged_(5);
	(void)unlink(LINK);
	ck_assert_int_eq(symlink(PREFIX "tagged.mp3", LINK), 0);
	use_("file", LINK, "yes");
	expect_(steps, 0, START "0 log 5: streaming: ttttt (" LINK ")\n"
	    "0 < track [] ttttt I\n0 > ended\n");
	ck_assert_str_eq(strrchr(tags_path, '/'), "/" PREFIX "tagged.mp3");

	write_file_(TAGGED, "x", 1);
	expect_(steps, 0, START "0 log 5: streaming: " PREFIX "link (" LINK
	    ")\n0 < track [] " PREFIX "link x\n0 > ended\n");
}
END_TEST

START_TEST(test_intake_encoder_cut_off)
{
	const struct script_step	skip[] = {
		{ "0", "connected" },
		{ "track", "USR1" },
		{ "0", "encoder closes" },
		{ "0", "decoder writes" },
		{ "500", "ended" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "0", "connected" },
		{ "track", "encoder closes" },
		{ "0", "decoder writes" },
		{ "500", "lost" },
		{ "500", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost_first[] = {
		{ "0", "connected" },
		{ "track", "lost" },
		{ "0", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	never[] = {
		{ "0", "connected" },
		{ "500", "decoder writes" },
		{ NULL, NULL }
	};
	const struct script_step	*cases[] = { skip, lost, lost_first };
	int				 i;

	use_encoder_();
	write_list_("ab");
	is_lasting = 1;
	for (i = 0; i < 3; i++) {
		(void)run_(cases[i]);
		ck_assert_ptr_ne(strstr(script_trace(), "< track [   2/2   ]"),
		    NULL);
		ck_assert_ptr_eq(strstr(script_trace(), "before the end"),
		    NULL);
	}

	/* It holds the title twice, and fits only without the position. */
	write_file_(LIST, TAGGED "\n", strlen(TAGGED "\n"));
	write_tagged_(1);
	write_tagged_(1 + (SENDER_MSG_MAX - packed_len_(PREFIX
	    "tagged.mp3")) / 2);
	codec_ms[STREAMER_DECODER] = 1000;
	ck_assert_int_eq(run_(never), 0);
	ck_assert_ptr_ne(strstr(script_trace(), " encode "), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n0 log 3: cannot stream: "
	    PREFIX "tagged.mp3: metadata longer than 1048576 bytes\n"),
	    NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n500 > decoder writes\n"
	    "500 nobody reads from the decoder\n"), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "before the end"), NULL);
}
END_TEST

START_TEST(test_intake_alone)
{
	const struct script_step	at_once[] = {
		{ "0", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	outage[] = {
		{ "0", "connected" },
		{ "track", "lost" },
		{ "800", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unread[] = {
		{ "0", "connected" },
		{ "track", "deaf" },
		{ "500", "USR1" },
		{ "600", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	control[] = {
		{ "0", "connected" },
		{ "track", "USR2" },
		{ "0", "control ends" },
		{ NULL, NULL }
	};

	const struct script_step	picking[] = {
		{ "0", "connected" },
		{ "1000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	asking[] = {
		{ "0", "connected" },
		{ "2500", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	expect_(at_once, 0, "0 > hang-up\n");
	expect_(outage, 0, START TRACK(0, "   1/2   ", "a") "0 > lost\n"
	    "800 > hang-up\n");
	expect_(unread, 0, START TRACK(0, "   1/2   ", "a") "0 > deaf\n"
	    "500 > USR1\n500" SKIPPING "600 > hang-up\n");
	expect_(control, 0, START TRACK(0, "   1/2   ", "a") "0 > USR2\n"
	    "0 > control ends\n");

	use_("program", "/some/pick", "no");
	use_queries_(NULL, 1000);
	pick_ms = 2000;
	picks = "ab";
	expect_(picking, 0, START "0 pick\n1000 > hang-up\n");
	picks = "ab";
	expect_(asking, 0, START "0 pick\n2000 query\n2500 > hang-up\n");
}
END_TEST

START_TEST(test_intake_invalid)
{
	struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "invalid" },
		{ NULL, NULL }
	};

	write_list_("ab");
	expect_(steps, 1, START TRACK(0, "   1/2   ", "a") "0 > invalid\n"
	    "0 log 3: the stream process sent an invalid message\n");
	steps[1].what = "ended somehow";
	expect_(steps, 1, START TRACK(0, "   1/2   ", "a")
	    "0 > ended somehow\n"
	    "0 log 3: the stream process sent an invalid message\n");
	steps[1].what = "short somehow";
	expect_(steps, 1, START TRACK(0, "   1/2   ", "a")
	    "0 > short somehow\n"
	    "0 log 3: the stream process sent an invalid message\n");
	steps[1].what = "damaged";
	expect_(steps, 1, START TRACK(0, "   1/2   ", "a") "0 > damaged\n"
	    "0 log 3: the stream process sent an invalid message\n");
}
END_TEST

START_TEST(test_intake_poll_fails)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "poll fails" },
		{ NULL, NULL }
	};
	const struct {
		int	error, reason;
	}				fatal[] = {
		{ EINVAL, EMFILE }, { ENOMEM, ENOMEM }
	};
	char				expected[1024];
	size_t				i;

	write_list_("a");
	use_("playlist", LIST, "no");
	for (i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++) {
		poll_error = fatal[i].error;
		(void)snprintf(expected, sizeof(expected),
		    START TRACK(0, "   1/1   ", "a") "500 > poll fails\n"
		    "500 log 6: HUP signal received: playlist re-read "
		    "scheduled\n500 log 3: poll: %s\n",
		    strerror(fatal[i].reason));
		expect_(steps, 1, expected);
	}
}
END_TEST

START_TEST(test_intake_refused_messages)
{
	const struct script_step	steps[] = {
		{ "0", "refuse" },
		{ "0", "connected" },
		{ "1000", "accept" },
		{ "track", "ended" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	forever[] = {
		{ "0", "refuse" },
		{ "0", "connected" },
		{ NULL, NULL }
	};
	char				expected[512];

	write_list_("a");
	(void)snprintf(expected, sizeof(expected), "0 > refuse\n" START
	    "8000 log 4: " PREFIX "a.raw: failed to read tags: timeout\n"
	    "8000 no more tags\n" NAMED(8000, "a")
	    "17950 log 1: sendmsg: %s\n", strerror(EMFILE));
	expect_(forever, 1, expected);
	ck_assert_int_eq(run_(steps), 0);
	expect_starts_("1000 ");

	use_encoder_();
	(void)snprintf(expected, sizeof(expected), "0 > refuse\n" START
	    "8000 log 4: " PREFIX "a.raw: failed to read tags: timeout\n"
	    "8000 no more tags\n9950 log 1: sendmsg: %s\n",
	    strerror(EMFILE));
	expect_(forever, 1, expected);
}
END_TEST

START_TEST(test_intake_stdin_closed)
{
	const struct script_step	steps[] = {
		{ "0", "no stdin" },
		{ "0", "connected" },
		{ NULL, NULL }
	};
	char				expected[256];

	use_("stdin", "ignored", "yes");
	(void)snprintf(expected, sizeof(expected), "0 > no stdin\n" START
	    "0 log 3: standard input: %s\n", strerror(EBADF));
	expect_(steps, 0, expected);
}
END_TEST

/* A signal waits for a file access of ezstream's own, but isn't lost. */
START_TEST(test_intake_slow_files)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "300", "USR1" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "300", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	opened[] = {
		{ "0", "connected" },
		{ "2700", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	later[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ "1200", "hang-up" },
		{ NULL, NULL }
	};

	write_list_("ab");
	clock_ms = 500;
	expect_(steps, 0, START "300 > USR1\n1500" SKIPPING
	    "1500 no more tags\n" UNTAGGED(5000, "b") NAMED(5500, "b")
	    "6000 < track [   2/2   ] " PREFIX "b b\n6000 > ended\n");
	expect_(ends, 0, START "300 > hang-up\n1500 no more tags\n");
	expect_(opened, 0, START UNTAGGED(2500, "a") "2700 > hang-up\n");
	expect_(later, 0, START UNTAGGED(2500, "a") NAMED(3000, "a")
	    "3500 < track [   1/2   ] " PREFIX "a a\n3500 > ended\n"
	    "3500 > hang-up\n");
}
END_TEST

/* A program that nobody needs any more gets 2 s, and signals act meanwhile. */
START_TEST(test_intake_lets_codec_go)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "skip", "ended" },
		{ "1000", "USR1" },
		{ "1500", "list ac" },
		{ "1500", "HUP" },
		{ "track", "nothing" },
		{ "4000", "ended" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "skip", "ended" },
		{ "1000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	once[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};
	const char			next[] = FILE_A "\n" BUILDDIR "/"
					    PREFIX "none.raw\n";
	char				expected[2048];

	use_encoder_();
	write_list_("ab");
	codec_ms[STREAMER_DECODER] = codec_ms[STREAMER_ENCODER] = -1;
	(void)snprintf(expected, sizeof(expected), "%s", START
	    UNTAGGED(0, "a") CODEC(0, PREFIX "a")
	    NAMED(0, "a") FED(0) "0 < track [   1/2   ] " PREFIX "a e\n"
	    "500 > USR1\n500" SKIPPING "500 < skip\n500 > ended\n"
	    "1000 > USR1\n1000" NO_TRACK "1500 > list ac\n1500 > HUP\n"
	    "1500" REREAD "2500" LET_GO("decoder")
	    "2500" LET_GO("encoder")
	    "2500 log 5: rereading playlist\n");
	(void)run_(steps);
	ck_assert_int_eq(strncmp(script_trace(), expected, strlen(expected)),
	    0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4000 > ended\n6000"
	    LET_GO("decoder") "6000" LET_GO("encoder")), NULL);

	write_list_("ab");
	codec_ms[STREAMER_DECODER] = 1700;
	codec_ms[STREAMER_ENCODER] = 2200;
	(void)run_(steps);
	ck_assert_ptr_eq(strstr(script_trace(), "still running"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(),
	    "\n2200 log 5: rereading playlist"), NULL);

	/* They get their time together. */
	write_list_("ab");
	codec_ms[STREAMER_ENCODER] = -1;
	(void)run_(steps);
	ck_assert_ptr_eq(strstr(script_trace(), LET_GO("decoder")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n2500" LET_GO("encoder")
	    "2500 log 5: rereading playlist"), NULL);

	codec_ms[STREAMER_DECODER] = -1;
	ck_assert_int_eq(run_(ends), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n1000 > hang-up\n"), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "still running"), NULL);

	write_file_(LIST, next, strlen(next));
	expect_(once, 0, START UNTAGGED(0, "a") CODEC(0, PREFIX "a")
	    NAMED(0, "a") FED(0) "0 < track [   1/2   ] " PREFIX "a e\n"
	    ENDED(0) "2000" LET_GO("decoder") "2000" LET_GO("encoder")
	    "2000 log 3: " BUILDDIR "/" PREFIX "none.raw: No such file or"
	    " directory\n");
}
END_TEST

START_TEST(test_intake_lets_query_go)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "USR1" },
		{ "2000", "fast" },
		{ "track", "slow" },
		{ "5000", "USR2" },
		{ "5500", "USR1" },
		{ "skip", "ended" },
		{ "6000", "fast" },
		{ "track", "slow" },
		{ "9000", "USR2" },
		{ "9500", "ended" },
		{ NULL, NULL }
	};

	write_list_("abc");
	use_queries_(NULL, 5000);
	expect_(steps, 0, START "0 query\n1000 > USR1\n1000" SKIPPING
	    "2000 > fast\n3000" LET_GO("meta") "3000 query\n"
	    "4000 log 5: streaming: S2 (" PREFIX "b.raw)\n"
	    "4000 < track [   2/3   ] T2 b\n4000 > slow\n5000 > USR2\n"
	    QUERY(5000) "5500 > USR1\n5500" SKIPPING "5500 < skip\n"
	    "5500 > ended\n6000 > fast\n7500" LET_GO("meta") "7500 query\n"
	    "8500 log 5: streaming: S4 (" PREFIX "c.raw)\n"
	    "8500 < track [   3/3   ] T4 c\n8500 > slow\n9000 > USR2\n"
	    QUERY(9000) "9500 > ended\n11500" LET_GO("meta"));
}
END_TEST

START_TEST(test_intake_query_leaves_job)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "3000", "USR1" },
		{ "4000", "hang-up" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "no");
	use_queries_(NULL, 1000);
	leaves_job = 1;
	expect_(steps, 0, START "0 query\n3000 > USR1\n3000" SKIPPING
	    "3000 query\n4000 > hang-up\n");
	answers = 1;
	expect_(steps, 0, START "0 query\n1000 log 5: streaming: S1 ("
	    FILE_A ")\n1000 < track [] T1 a\n3000 > USR1\n3000" SKIPPING
	    "3000 < skip\n4000 > hang-up\n");
}
END_TEST

START_TEST(test_intake_usr1_at_once)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "USR1" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "connected" },
		{ "1500", "USR2" },
		{ "1500", "USR1" },
		{ "skip", "ended" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "yes");
	use_queries_(NULL, 1000);
	expect_(steps, 0, START "0 query\n1000 > USR1\n1000" SKIPPING);
	ck_assert_int_eq(num_requests, 1);
	expect_(both, 0, START "0 query\n1000 log 5: streaming: S1 ("
	    FILE_A ")\n1000 < track [] T1 a\n1500 > USR2\n1500 > USR1\n"
	    "1500" SKIPPING "1500 < skip\n1500 > ended\n");
}
END_TEST

START_TEST(test_intake_worker_stopped)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "USR1" },
		{ "3000", "continues" },
		{ "track", "stopped" },
		{ "5000", "USR1" },
		{ "skip", "ended" },
		{ "5000", "HUP" },
		{ "9000", "hang-up" },
		{ NULL, NULL }
	};

	use_encoder_();
	write_list_("abc");
	stops_after = STREAMER_QUERY;
	expect_(steps, 0, START UNTAGGED(0, "a")
	    "500 > USR1\n500" SKIPPING "3000 > continues\n"
	    DECODE(3000, PREFIX "a")
	    UNTAGGED(3000, "b") CODEC(3000, PREFIX "b") NAMED(3000, "b")
	    FED(3000) "3000 < track [   2/3   ] " PREFIX
	    "b e\n3000 > stopped\n5000 > USR1\n5000" SKIPPING
	    "5000 < skip\n5000 > ended\n5000 > HUP\n5000" REREAD
	    "5000 log 5: rereading playlist\n9000 > hang-up\n");
}
END_TEST

START_TEST(test_intake_worker_gone)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "worker ends" },
		{ NULL, NULL }
	};
	const struct script_step	errs[] = {
		{ "0", "connected" },
		{ "500", "worker errs" },
		{ NULL, NULL }
	};
	const struct script_step	stopped[] = {
		{ "0", "stopped" },
		{ "0", "connected" },
		{ "500", "worker ends" },
		{ NULL, NULL }
	};
	const char			error[] = "500 log 3: the worker"
					    " process sent an invalid message"
					    "\n";

	use_("program", "/some/pick", "no");
	pick_ms = 1000;
	expect_(steps, 0, START "0 pick\n500 > worker ends\n");
	expect_(stopped, 0, "0 > stopped\n0 > connected\n"
	    "500 > worker ends\n");
	use_("file", FILE_A, "no");
	use_encoder_();
	stops_after = STREAMER_QUERY;
	expect_(steps, 0, START "0 log 6: " FILE_A
	    ": unable to extract metadata\n500 > worker ends\n");
	use_queries_(NULL, 1000);
	expect_(steps, 0, START "0 query\n500 > worker ends\n");
	ck_assert_int_eq(run_(errs), 1);
	ck_assert_ptr_ne(strstr(script_trace(), error), NULL);
	query_ms = 0;
	expect_(steps, 0, START "0 query\n"
	    CODEC(0, "[unknown]") "0 log 5: streaming: S1 (" FILE_A ")\n"
	    FED(0) "0 < track [] T1 e\n500 > worker ends\n");
}
END_TEST

START_TEST(test_intake_worker_errs)
{
	const struct script_step	steps[] = {
		{ "0", "stopped" },
		{ "0", "connected" },
		{ "500", "worker errs" },
		{ NULL, NULL }
	};

	use_("file", FILE_A, "no");
	use_encoder_();
	ck_assert_int_eq(run_(steps), 1);
	ck_assert_ptr_ne(strstr(script_trace(), "\n500 log 3: the worker"
	    " process sent an invalid message\n"), NULL);
}
END_TEST

START_TEST(test_intake_descriptor_lost)
{
	const struct script_step	steps[] = {
		{ "0", "stopped" },
		{ "0", "connected" },
		{ "500", "descriptor lost" },
		{ NULL, NULL }
	};
	char				expected[256];

	use_("file", FILE_A, "no");
	use_encoder_();
	(void)snprintf(expected, sizeof(expected), "0 > stopped\n"
	    "0 > connected\n500 > descriptor lost\n"
	    "500 log 3: /a: failed to read tags: %s\n", strerror(EMFILE));
	expect_(steps, 1, expected);
}
END_TEST

#define START2		START "0 > 2 connected\n"
#define ENCODE2(ms, n)	#ms " 2 encode " n "\n" #ms " log 6: running" \
			    " command: 2 encoder\n"
#define GETS2(ms, raw)	#ms " 2 encoder gets " raw "\n"
#define FED2(ms)	#ms " 2 encoder input ends\n"
#define EARLY2(f)	" log 4: encoder exited with code 1 before the end" \
			    " of " PREFIX f ".raw: 2 encoder\n"
#define STARTS(ms, mark, pos, f, start) \
			#ms " " mark "< track [" pos "] " PREFIX f " e at " \
			    #start "\n"
#define PLAYS2(ms, pos, f, start) \
			NAMED(ms, f) STARTS(ms, "", pos, f, start) \
			    STARTS(ms, "2 ", pos, f, start)
#define TRACK2(ms, pos, f, start) \
			UNTAGGED(ms, f) DECODE(ms, PREFIX f) \
			    ENCODE(ms, PREFIX f) GETS(ms, "raw") FED(ms) \
			    ENCODE2(ms, PREFIX f) GETS2(ms, "raw") FED2(ms) \
			    PLAYS2(ms, pos, f, start)
#define LASTING2(ms, pos, f, start) \
			UNTAGGED(ms, f) DECODE(ms, PREFIX f) \
			    ENCODE(ms, PREFIX f) GETS(ms, f) \
			    ENCODE2(ms, PREFIX f) GETS2(ms, f) \
			    PLAYS2(ms, pos, f, start)

#define RETURNS2(ms, pos, f, start, s) \
			UNTAGGED(ms, f) DECODE(ms, PREFIX f) \
			    ENCODE(ms, PREFIX f) GETS(ms, f) \
			    ENCODE2(ms, PREFIX f) GETS2(ms, f) #ms BACK(s) \
			    PLAYS2(ms, pos, f, start)

/*
 * All streams start a track at the same time: the first one when all are
 * connected, and the others when the first stream is through.
 */
START_TEST(test_intake_streams)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "700", "2 connected" },
		{ "track 2", "nothing" },
		{ "4000", "2 ended at 4090" },
		{ "4500", "ended at 4060" },
		{ "track 2", "nothing" },
		{ "8000", "ended at 8200" },
		{ "8000", "2 ended at 8100" },
		{ "track 2", "ended at 9000" },
		{ "0", "2 ended at 9000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	expect_(steps, 0, START "700 > 2 connected\n"
	    TRACK2(700, "   1/3   ", "a", 700) "700 > nothing\n"
	    "4000 > 2 ended at 4090\n4500 > ended at 4060\n"
	    RATE(4500, "1", "3.4")
	    TRACK2(4500, "   2/3   ", "b", 4060) "4500 > nothing\n"
	    "8000 > ended at 8200\n8000 > 2 ended at 8100\n"
	    TRACK2(8000, "   3/3   ", "c", 8100)
	    "8000 > ended at 9000\n8000 > 2 ended at 9000\n");
	ck_assert_int_eq(num_requests, 9);
}
END_TEST

#define BACK(s)		" log 4: stream: second: up after " s " seconds\n"
#define UNKNOWN 	"no track has been played to its end yet\n"
#define WAITS		" log 4: stream: second: waiting for the next track: "
#define NOT_FED 	"it gets no raw audio\n"
#define MISSING(name)	" log 4: stream: " name ": not connected; starting" \
			    " without it\n"

START_TEST(test_intake_streams_start)
{
	const struct script_step	never[] = {
		{ "0", "connected" },
		{ "3000", "HUP" },
		{ "10000", "2 connected" },
		{ "12000", "ended at 12000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	fails[] = {
		{ "0", "connected" },
		{ "0", "2 not connected" },
		{ "15000", "2 connected" },
		{ "16000", "ended at 16000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	in_time[] = {
		{ "5000", "2 connected" },
		{ "12999", "connected" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "3000", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	three[] = {
		{ "1000", "3 connected" },
		{ "8000", "2 connected" },
		{ "track 3", "3 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	alone[] = {
		{ "1000", "2 connected" },
		{ "track 2", "2 hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	expect_(never, 0, START "3000 > HUP\n3000" REREAD "8000"
	    MISSING("second") UNTAGGED(8000, "a") CODEC(8000, PREFIX "a")
	    NAMED(8000, "a") FED(8000)
	    STARTS(8000, "", "   1/2   ", "a", 8000)
	    "10000 > 2 connected\n10000" WAITS UNKNOWN
	    "12000 > ended at 12000\n" RATE(12000, "1", "4.0")
	    "12000 log 5: rereading playlist\n" UNTAGGED(12000, "b")
	    CODEC(12000, PREFIX "b") FED(12000) ENCODE2(12000, PREFIX "b")
	    GETS2(12000, "raw") FED2(12000) "12000" BACK("4.0")
	    PLAYS2(12000, "   2/2   ", "b", 12000) "12000 > hang-up\n");
	ck_assert_int_eq(run_(fails), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n8000" MISSING("second")
	    UNTAGGED(8000, "a")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n16000" BACK("16.0")
	    PLAYS2(16000, "   2/2   ", "b", 16000) "16000 > hang-up\n"),
	    NULL);
	expect_(in_time, 0, "5000 > 2 connected\n12999 > connected\n"
	    TRACK2(12999, "   1/2   ", "a", 12999) "12999 > hang-up\n");
	ck_assert_int_eq(finished_status, -1);
	expect_(ends, 0, START "3000 > control ends\n");
	ck_assert_int_eq(finished_status, -1);

	use_streams_(3);
	ck_assert_int_eq(run_(alone), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "1000 > 2 connected\n9000"
	    MISSING(CFG_DEFAULT) "9000" MISSING("third")
	    UNTAGGED(9000, "a")), NULL);
	ck_assert_int_eq(run_(three), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "8000 > 2 connected\n9000"
	    MISSING(CFG_DEFAULT) UNTAGGED(9000, "a")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9000 2 < track [   1/2   ] "
	    PREFIX "a e at 9000\n9000 3 < track [   1/2   ] " PREFIX
	    "a e at 9000\n"), NULL);
}
END_TEST

/* After a skip, the stream that is farthest along decides. */
START_TEST(test_intake_streams_usr1)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "USR1" },
		{ "skip 2", "ended at 1100" },
		{ "1500", "2 ended at 1400" },
		{ "track 2", "nothing" },
		{ "3000", "2 ended at 3300" },
		{ "3500", "USR1" },
		{ "skip", "ended at 4100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	expect_(steps, 0, START2 TRACK2(0, "   1/3   ", "a", 0)
	    "1000 > USR1\n1000" SKIPPING "1000 < skip\n1000 2 < skip\n"
	    "1000 > ended at 1100\n1500 > 2 ended at 1400\n"
	    TRACK2(1500, "   2/3   ", "b", 1400) "1500 > nothing\n"
	    "3000 > 2 ended at 3300\n3500 > USR1\n3500" SKIPPING
	    "3500 < skip\n3500 > ended at 4100\n"
	    TRACK2(3500, "   3/3   ", "c", 4100) "3500 > hang-up\n");
}
END_TEST

START_TEST(test_intake_streams_lost)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "decoder writes" },
		{ "3000", "decoder closes" },
		{ "4000", "ended at 4100" },
		{ "track", "nothing" },
		{ "5000", "2 connected" },
		{ "6000", "decoder closes" },
		{ "7000", "ended at 7100" },
		{ "track 2", "2 hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	is_lasting = 1;
	expect_(steps, 0, START2 LASTING2(0, "   1/3   ", "a", 0)
	    "1000 > 2 lost\n" FED2(1000) "2000 > decoder writes\n"
	    GETS(2000, "a") "3000 > decoder closes\n" FED(3000)
	    "4000 > ended at 4100\n" UNTAGGED(4000, "b")
	    DECODE(4000, PREFIX "b") ENCODE(4000, PREFIX "b")
	    GETS(4000, "b") NAMED(4000, "b")
	    STARTS(4000, "", "   2/3   ", "b", 4100) "4000 > nothing\n"
	    "5000 > 2 connected\n5000" WAITS UNKNOWN
	    "6000 > decoder closes\n" FED(6000) "7000 > ended at 7100\n"
	    RETURNS2(7000, "   3/3   ", "c", 7100, "6.0")
	    "7000 > 2 hang-up\n" FED(7000) FED2(7000));
}
END_TEST

/* One is enough to go on, and nobody knows when the last track ended. */
START_TEST(test_intake_streams_all_lost)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "2000", "2 lost" },
		{ "5000", "sleeps" },
		{ "8000", "2 connected" },
		{ "track 2", "connected" },
		{ "9000", "2 hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	expect_(steps, 0, START2 TRACK2(0, "   1/2   ", "a", 0)
	    "1000 > lost\n2000 > 2 lost\n5000 > sleeps\n"
	    "8000 > 2 connected\n"
	    UNTAGGED(8000, "b") DECODE(8000, PREFIX "b")
	    ENCODE2(8000, PREFIX "b") GETS2(8000, "raw") "8000" BACK("6.0")
	    NAMED(8000, "b") FED2(8000)
	    STARTS(8000, "2 ", "   2/2   ", "b", 8000)
	    "8000 > connected\n8000 log 4: stream: " CFG_DEFAULT
	    ": waiting for the next track: " UNKNOWN "9000 > 2 hang-up\n");
}
END_TEST

START_TEST(test_intake_streams_encoder_ends)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 encoder closes" },
		{ "1000", "decoder writes" },
		{ "1500", "2 ended at 1200" },
		{ "3000", "decoder writes" },
		{ "4000", "decoder closes" },
		{ "5000", "ended at 5100" },
		{ "track 2", "encoder closes" },
		{ "6000", "2 encoder closes" },
		{ "6000", "decoder writes" },
		{ "6500", "ended at 6100" },
		{ "7000", "2 ended at 6200" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	is_lasting = 1;
	encoder_status = 256;
	codec_ms[STREAMER_ENCODER + 1] = 2000;
	expect_(steps, 0, START2 LASTING2(0, "   1/3   ", "a", 0)
	    "1000 > 2 encoder closes\n1000 > decoder writes\n"
	    GETS(1000, "a") "1500 > 2 ended at 1200\n"
	    "2000" EARLY2("a") "3000 > decoder writes\n" GETS(3000, "a")
	    "4000 > decoder closes\n" FED(4000) "5000 > ended at 5100\n"
	    RATE(5000, "1", "5.1") LASTING2(5000, "   2/3   ", "b", 5100)
	    "5000 > encoder closes\n6000 > 2 encoder closes\n"
	    "6000 > decoder writes\n6500 > ended at 6100\n"
	    "6500" EARLY("exited with code 1", "b")
	    "7000 > 2 ended at 6200\n7000" EARLY2("b")
	    LASTING2(7000, "   3/3   ", "c", 6200) "7000 > hang-up\n"
	    FED(7000) FED2(7000));
}
END_TEST

START_TEST(test_intake_streams_one_lags)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "2 encoder stops" },
		{ "1000", "decoder writes" },
		{ "2000", "decoder closes" },
		{ "4000", "ended at 5000" },
		{ "4500", "2 encoder reads" },
		{ "5400", "2 ended at 5200" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	is_lasting = 1;
	codec_ms[STREAMER_ENCODER] = 3000;
	codec_ms[STREAMER_ENCODER + 1] = 5000;
	expect_(steps, 0, START2 "0 > 2 encoder stops\n"
	    UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    ENCODE(0, PREFIX "a") GETS(0, "a") ENCODE2(0, PREFIX "a")
	    PLAYS2(0, "   1/2   ", "a", 0)
	    "1000 > decoder writes\n" GETS(1000, "a")
	    "2000 > decoder closes\n" FED(2000) "4000 > ended at 5000\n"
	    "4500 > 2 encoder reads\n" GETS2(4500, "aa") FED2(4500)
	    "5400 > 2 ended at 5200\n"
	    LASTING2(5400, "   2/2   ", "b", 5000)
	    "5400 > hang-up\n" FED(5400) FED2(5400));
}
END_TEST

/* A track has failed only if no stream can play it. */
START_TEST(test_intake_streams_not_started)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track", "nothing" },
		{ "1000", "ended at 1000" },
		{ NULL, NULL }
	};
	const struct script_step	second[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track 2", "nothing" },
		{ "1000", "2 ended at 1000" },
		{ NULL, NULL }
	};
	const struct script_step	none[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ NULL, NULL }
	};
	char				expected[1024];

	use_streams_(2);
	write_list_("a");
	refuses = STREAMER_ENCODER + 1;
	expect_(steps, 0, START2 UNTAGGED(0, "a") CODEC(0, PREFIX "a")
	    FED(0) "0 2 encode " PREFIX "a\n" NAMED(0, "a")
	    STARTS(0, "", "   1/1   ", "a", 0) "0 > nothing\n"
	    "1000 > ended at 1000\n" RATE(1000, "3", "1.0"));
	refuses = STREAMER_ENCODER;
	expect_(second, 0, START2 UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    "0 encode " PREFIX "a\n" ENCODE2(0, PREFIX "a")
	    GETS2(0, "raw") FED2(0) NAMED(0, "a")
	    STARTS(0, "2 ", "   1/1   ", "a", 0) "0 > nothing\n"
	    "1000 > 2 ended at 1000\n" RATE(1000, "3", "1.0"));
	refuses = -1;
	intake_libc.pipe = pipe_fail_;
	(void)snprintf(expected, sizeof(expected), START2 UNTAGGED(0, "a")
	    DECODE(0, PREFIX "a") "0 log 3: pipe: %s\n0 log 3: pipe: %s\n",
	    strerror(EMFILE), strerror(EMFILE));
	expect_(none, 0, expected);
	num_pipes = 1;
	intake_libc.pipe = pipe_some_;
	(void)snprintf(expected, sizeof(expected), START2 UNTAGGED(0, "a")
	    DECODE(0, PREFIX "a") "0 log 3: pipe: %s\n"
	    ENCODE(0, PREFIX "a") GETS(0, "raw") NAMED(0, "a") FED(0)
	    STARTS(0, "", "   1/1   ", "a", 0) "0 > nothing\n"
	    "1000 > ended at 1000\n" RATE(1000, "3", "1.0"), strerror(EMFILE));
	expect_(steps, 0, expected);
}
END_TEST

/* Only those that had the last track say when the next one starts. */
START_TEST(test_intake_streams_left_out)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track 2", "2 encoder fails" },
		{ "4000", "ended at 4100" },
		{ "4000", "2 ended at 4200" },
		{ "track", "2 encoder works" },
		{ "9000", "ended at 9300" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track 2", "encoder fails" },
		{ "4000", "ended at 4100" },
		{ "4000", "2 ended at 4200" },
		{ "track 2", "encoder works" },
		{ "9000", "2 ended at 9300" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	skip[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4100" },
		{ "4000", "2 ended at 4200" },
		{ "4500", "USR1" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	swapped[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4200" },
		{ "4000", "2 ended at 4100" },
		{ "4500", "USR1" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	*skips[] = { skip, swapped };
	int				i;

	use_streams_(2);
	write_list_("abc");
	expect_(steps, 0, START2 TRACK2(0, "   1/3   ", "a", 0)
	    "0 > 2 encoder fails\n4000 > ended at 4100\n"
	    "4000 > 2 ended at 4200\n" RATE(4000, "1", "4.1")
	    UNTAGGED(4000, "b")
	    CODEC(4000, PREFIX "b") FED(4000) "4000 2 encode " PREFIX "b\n"
	    NAMED(4000, "b") STARTS(4000, "", "   2/3   ", "b", 4100)
	    "4000 > 2 encoder works\n9000 > ended at 9300\n"
	    TRACK2(9000, "   3/3   ", "c", 9300) "9000 > hang-up\n");

	ck_assert_int_eq(run_(first), 0);
	ck_assert_ptr_eq(strstr(script_trace(), "\n4000 < track"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9000 < track [   3/3   ] "
	    PREFIX "c e at 9300\n"), NULL);

	use_queries_(NULL, 1000);
	for (i = 0; i < 2; i++) {
		ck_assert_int_eq(run_(skips[i]), 0);
		ck_assert_ptr_ne(strstr(script_trace(), "\n4500" SKIPPING),
		    NULL);
		ck_assert_ptr_ne(strstr(script_trace(),
		    "< track [   3/3   ] T3 e at 4100\n"), NULL);
	}
}
END_TEST

/* The one that is lost says nothing about the next start. */
START_TEST(test_intake_streams_three)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "3 connected" },
		{ "0", "2 connected" },
		{ "4000", "3 lost" },
		{ "5000", "ended at 5000" },
		{ "5000", "2 ended at 5100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(3);
	write_list_("ab");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n0 < track [   1/2   ] "
	    PREFIX "a e at 0\n0 2 < track [   1/2   ] " PREFIX "a e at 0\n"
	    "0 3 < track [   1/2   ] " PREFIX "a e at 0\n"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n5000 < track [   2/2   ] "
	    PREFIX "b e at 5000\n5000 2 < track [   2/2   ] " PREFIX
	    "b e at 5000\n5000 > hang-up\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_let_go)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "4000", "ended at 4000" },
		{ "track", "nothing" },
		{ "9000", "ended at 9000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	codec_ms[STREAMER_ENCODER + 1] = -1;
	expect_(steps, 0, START2 TRACK2(0, "   1/2   ", "a", 0)
	    "1000 > 2 lost\n4000 > ended at 4000\n" RATE(4000, "1", "4.0")
	    "6000" LET_GO("2 encoder")
	    UNTAGGED(6000, "b") CODEC(6000, PREFIX "b") NAMED(6000, "b")
	    FED(6000) STARTS(6000, "", "   2/2   ", "b", 4000)
	    "6000 > nothing\n9000 > ended at 9000\n");
}
END_TEST

#define LATE(name)	" log 4: stream: " name ": late; going on without it\n"

START_TEST(test_intake_streams_late)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "4050", "2 stuck" },
		{ "7990", "2 ended at 6000" },
		{ "8000", "ended at 8090" },
		{ "track 2", "ended at 9000" },
		{ "9300", "2 ended at 9000" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "2 ended at 4090" },
		{ "4050", "stuck" },
		{ "6000", "2 ended at 6090" },
		{ "8000", "ended at 100" },
		{ "8000", "2 ended at 8090" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	codec_ms[STREAMER_ENCODER + 1] = -1;
	expect_(steps, 0, START2 TRACK2(0, "   1/3   ", "a", 0)
	    "4000 > ended at 4090\n4050 > 2 stuck\n4100 2 < ask\n"
	    "4600" LATE("second") RATE(4600, "1", "4.1")
	    "4600 2 < skip\n" UNTAGGED(4600, "b") DECODE(4600, PREFIX "b")
	    ENCODE(4600, PREFIX "b") GETS(4600, "raw") NAMED(4600, "b")
	    FED(4600) STARTS(4600, "", "   2/3   ", "b", 4090)
	    "7990 > 2 ended at 6000\n8000 > ended at 8090\n"
	    UNTAGGED(8000, "c") CODEC(8000, PREFIX "c") FED(8000)
	    ENCODE2(8000, PREFIX "c") GETS2(8000, "raw") FED2(8000)
	    "8000" BACK("3.4") PLAYS2(8000, "   3/3   ", "c", 8090)
	    "8000 > ended at 9000\n"
	    "9300 > 2 ended at 9000\n"
	    "11300" LET_GO("2 encoder"));

	codec_ms[STREAMER_ENCODER] = -1;
	codec_ms[STREAMER_ENCODER + 1] = 0;
	ck_assert_int_eq(run_(first), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4100 < ask\n4600"
	    LATE(CFG_DEFAULT)), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4600 2 < track [   2/3   ] "
	    PREFIX "b e at 4090\n6000 > 2 ended at 6090\n"), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n6000 2 < track [   3/3   ] "
	    PREFIX "c e at 6090\n8000 > ended at 100\n"
	    "8000 > 2 ended at 8090\n"), NULL);
	ck_assert_ptr_eq(strstr(strstr(script_trace(), " < skip\n") + 1,
	    " < skip\n"), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "still running"), NULL);
}
END_TEST

START_TEST(test_intake_streams_on_time)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5600", "2 ended at 5900" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	then_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "4600", "2 ended at 4590" },
		{ "track 2", "2 ended at 6000" },
		{ "5950", "stuck" },
		{ "end 2", "2 hang-up" },
		{ "6700", "HUP" },
		{ "7000", "ended at 7000" },
		{ NULL, NULL }
	};
	const struct script_step	too_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "4100", "2 stuck" },
		{ "track", "2 on time" },
		{ "8000", "ended at 8000" },
		{ "9000", "2 ended at 9000" },
		{ NULL, NULL }
	};
	const struct script_step	gone[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "4050", "2 stuck" },
		{ "6000", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	invalid[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "4050", "2 stuck" },
		{ "6000", "2 invalid" },
		{ NULL, NULL }
	};
	const struct script_step	empty[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track 2", "ended at -100000" },
		{ "4000", "2 ended at 4000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	expect_(steps, 0, START2 TRACK2(0, "   1/2   ", "a", 0)
	    "4000 > ended at 4090\n5600 > 2 ended at 5900\n"
	    RATE(5600, "1", "5.9")
	    TRACK2(5600, "   2/2   ", "b", 5900) "5600 > hang-up\n");
	expect_(then_late, 0, START2 TRACK2(0, "   1/2   ", "a", 0)
	    "4000 > ended at 4090\n4600 > 2 ended at 4590\n"
	    RATE(4600, "1", "4.1")
	    TRACK2(4600, "   2/2   ", "b", 4090) "4600 > 2 ended at 6000\n"
	    "5950 > stuck\n6000 < ask\n6500" LATE(CFG_DEFAULT) "6500 2 < end\n"
	    "6500 > 2 hang-up\n6700 > HUP\n6700" REREAD
	    "7000 > ended at 7000\n");
	ck_assert_int_eq(finished_status, 0);
	ck_assert_int_eq(run_(too_late), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4100 > 2 stuck\n"
	    "4100 2 < ask\n4600" LATE("second")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4600 < track [   2/2   ] "
	    PREFIX "b e at 4090\n4600 > 2 on time\n8000 > ended at 8000\n"),
	    NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "9000"), NULL);
	write_list_("a");
	ck_assert_int_eq(run_(gone), 0);
	ck_assert_int_eq(finished_status, 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4600" LATE("second")
	    RATE(4600, "1", "4.1") "4600 < end\n6000 > 2 hang-up\n"), NULL);
	ck_assert_ptr_eq(strstr(script_trace(), "still running"), NULL);
	ck_assert_int_eq(run_(invalid), 1);
	ck_assert_ptr_ne(strstr(script_trace(), "\n6000 > 2 invalid\n"
	    "6000 log 3: the stream process sent an invalid message\n"), NULL);
	ck_assert_int_eq(run_(empty), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "e at 0\n"
	    "0 > ended at -100000\n4000 > 2 ended at 4000\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_late_slow_files)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "2 stuck" },
		{ "track 2", "ended at 2500" },
		{ "90000", "2 ended at 2500" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "stuck" },
		{ "0", "2 stuck" },
		{ "90000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("a");
	clock_ms = 600;
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), LATE("second")), NULL);
	ck_assert_int_eq(run_(both), 0);
	ck_assert_ptr_ne(strstr(script_trace(), LATE("second")), NULL);
}
END_TEST

START_TEST(test_intake_streams_late_refresh)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "ended at 4900" },
		{ "4800", "2 stuck" },
		{ "6000", "2 ended at 6000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_queries_("2", 0);
	write_list_("a");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3000 > ended at 4900\n"
	    QUERY(4000) "4000 2 < update T3\n"
	    "4800 > 2 stuck\n4800 2 < ask\n5300" LATE("second")
	    RATE(5300, "1", "4.9")
	    "5300 < end\n"
	    "6000 > 2 ended at 6000\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_refresh)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "9000", "2 stuck" },
		{ "13000", "USR2" },
		{ "18000", "USR2" },
		{ "20000", "2 ended at 9000" },
		{ "20000", "3 connected" },
		{ "23000", "USR2" },
		{ "24000", "ended at 24000" },
		{ NULL, NULL }
	};

	use_streams_(3);
	use_queries_(NULL, 0);
	write_list_("a");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9000 2 < ask\n"
	    "13000 > USR2\n" QUERY(13000)
	    "13000 < update T2\n13000 2 < update T2\n"
	    "17000" LATE("second") "17000 2 < skip\n"
	    "18000 > USR2\n" QUERY(18000) "18000 < update T3\n"
	    "20000 > 2 ended at 9000\n20000 > 3 connected\n20000" WAITS
	    UNKNOWN "20000 log 4: stream: third: waiting for"
	    " the next track: " UNKNOWN
	    "23000 > USR2\n" QUERY(23000) "23000 < update T4\n"
	    "24000 > ended at 24000\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_newest_title)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1050", "2 deaf" },
		{ "2000", "USR2" },
		{ "3000", "USR2" },
		{ "4000", "USR2" },
		{ "5000", "2 listens" },
		{ "6000", "2 deaf" },
		{ "7000", "USR2" },
		{ "8000", "USR2" },
		{ "20000", "2 listens" },
		{ "skip 2", "2 ended at 6000" },
		{ "24000", "ended at 24000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_queries_(NULL, 0);
	write_list_("a");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n1050 > 2 deaf\n"
	    "2000 > USR2\n" QUERY(2000) "2000 < update T2\n"
	    "3000 > USR2\n" QUERY(3000) "3000 < update T3\n"
	    "4000 > USR2\n" QUERY(4000) "4000 < update T4\n"
	    "5000 > 2 listens\n"
	    "5000 2 < update T4\n6000 > 2 deaf\n"
	    "7000 > USR2\n" QUERY(7000) "7000 < update T5\n"
	    "8000 > USR2\n" QUERY(8000) "8000 < update T6\n"
	    "14000" LATE("second") "20000 > 2 listens\n"
	    "20000 2 < skip\n20000 > 2 ended at 6000\n20000" WAITS UNKNOWN
	    "24000 > ended at 24000\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_late_usr1)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "900", "2 stuck" },
		{ "990", "USR1" },
		{ "skip 2", "ended at 1100" },
		{ "3000", "USR1" },
		{ "skip", "ended at 2900" },
		{ "track", "2 ended at 1000" },
		{ "4000", "ended at 4000" },
		{ NULL, NULL }
	};
	const struct script_step	all[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "900", "stuck" },
		{ "900", "2 stuck" },
		{ "990", "USR1" },
		{ "8200", "ended at 1100" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unsent[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "5", "2 stuck" },
		{ "10", "USR1" },
		{ "skip 2", "ended at -100000" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	idle[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "encoder closes" },
		{ "1000", "decoder writes" },
		{ "1500", "ended at 1200" },
		{ "8900", "2 stuck" },
		{ "9100", "USR1" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "2900", "2 stuck" },
		{ "2990", "USR1" },
		{ "9000", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	expect_(steps, 0, START2 TRACK2(0, "   1/3   ", "a", 0)
	    "900 > 2 stuck\n900 2 < ask\n990 > USR1\n990" SKIPPING
	    "990 < skip\n990 2 < skip\n990 > ended at 1100\n"
	    "1400" LATE("second")
	    UNTAGGED(1400, "b") CODEC(1400, PREFIX "b") NAMED(1400, "b")
	    FED(1400) STARTS(1400, "", "   2/3   ", "b", 1100)
	    "3000 > USR1\n3000" SKIPPING "3000 < skip\n"
	    "3000 > ended at 2900\n" UNTAGGED(3000, "c")
	    CODEC(3000, PREFIX "c") NAMED(3000, "c") FED(3000)
	    STARTS(3000, "", "   3/3   ", "c", 2900)
	    "3000 > 2 ended at 1000\n3000" WAITS UNKNOWN
	    "4000 > ended at 4000\n"
	    RATE(4000, "3", "1.1"));

	ck_assert_int_eq(run_(all), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n8200 > ended at 1100\n"
	    "8200" LATE("second")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "b e at 1100\n"), NULL);

	ck_assert_int_eq(run_(unsent), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n100 2 < ask\n600"
	    LATE("second")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "b e at 600\n"), NULL);

	is_lasting = 1;
	encoder_status = 256;
	codec_ms[STREAMER_ENCODER] = 2000;
	ck_assert_int_eq(run_(idle), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "2000" EARLY("exited with code"
	    " 1", "a") "8900 > 2 stuck\n8900 2 < ask\n9100 > USR1\n9100"
	    SKIPPING), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9400" LATE("second")),
	    NULL);

	is_lasting = 0;
	ck_assert_int_eq(run_(lost), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9000 > connected\n9000"
	    LATE("second")), NULL);
}
END_TEST

START_TEST(test_intake_streams_none_left)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3900", "2 stuck" },
		{ "4000", "ended at 4000" },
		{ "track", "nothing" },
		{ "5000", "lost" },
		{ "7000", "2 ended at 4000" },
		{ "track 2", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	back[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3900", "2 stuck" },
		{ "4000", "ended at 4000" },
		{ "track", "nothing" },
		{ "5000", "lost" },
		{ "6000", "2 lost" },
		{ "7000", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n5000 > lost\n"
	    "7000 > 2 ended at 4000\n" UNTAGGED(7000, "c")
	    DECODE(7000, PREFIX "c") ENCODE2(7000, PREFIX "c")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n7000 2 < track [   3/3   ] "
	    PREFIX "c e at 7000\n"), NULL);
	ck_assert_int_eq(run_(back), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n6000 > 2 lost\n"
	    "7000 > connected\n" UNTAGGED(7000, "c")
	    CODEC(7000, PREFIX "c")), NULL);
}
END_TEST

START_TEST(test_intake_streams_late_three)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "4000", "3 ended at 4050" },
		{ "4010", "2 stuck" },
		{ "4300", "ended at 4900" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	two[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "4000", "3 ended at 4050" },
		{ "4010", "stuck" },
		{ "4010", "2 stuck" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(3);
	write_list_("ab");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4000 > 3 ended at 4050\n"
	    "4010 > 2 stuck\n4100 2 < ask\n4300 > ended at 4900\n4600"
	    LATE("second")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4600 < track [   2/2   ] "
	    PREFIX "b e at 4900\n4600 3 < track [   2/2   ] " PREFIX
	    "b e at 4900\n4600 > hang-up\n"), NULL);
	ck_assert_int_eq(run_(two), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n4600" LATE(CFG_DEFAULT)
	    "4600" LATE("second")), NULL);
}
END_TEST

START_TEST(test_intake_streams_lag)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1200", "2 stuck" },
		{ "5000", "decoder writes" },
		{ "10000", "decoder writes" },
		{ "11000", "decoder closes" },
		{ "13000", "ended at 13100" },
		{ "track", "2 ended at 9000" },
		{ "16000", "decoder closes" },
		{ "17000", "ended at 17100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	in_time[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1200", "2 stuck" },
		{ "9150", "2 on time" },
		{ "9150", "2 stuck" },
		{ "17150", "2 ended at 17000" },
		{ "17900", "ended at 17900" },
		{ NULL, NULL }
	};
	const struct script_step	one_left[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "1200", "2 stuck" },
		{ "12000", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	known[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "2 stuck" },
		{ "7000", "ended at 7100" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	is_lasting = 1;
	expect_(steps, 0, START2 LASTING2(0, "   1/3   ", "a", 0)
	    "1200 > 2 stuck\n1200 2 < ask\n5000 > decoder writes\n"
	    GETS(5000, "a") GETS2(5000, "a") "9200" LATE("second")
	    FED2(9200) "9200 2 < skip\n10000 > decoder writes\n"
	    GETS(10000, "a") "11000 > decoder closes\n" FED(11000)
	    "13000 > ended at 13100\n" UNTAGGED(13000, "b")
	    DECODE(13000, PREFIX "b") ENCODE(13000, PREFIX "b")
	    GETS(13000, "b") NAMED(13000, "b")
	    STARTS(13000, "", "   2/3   ", "b", 13100)
	    "13000 > 2 ended at 9000\n13000" WAITS UNKNOWN
	    "16000 > decoder closes\n" FED(16000) "17000 > ended at 17100\n"
	    RETURNS2(17000, "   3/3   ", "c", 17100, "7.8")
	    "17000 > hang-up\n"
	    FED(17000) FED2(17000));

	is_lasting = 0;
	write_list_("a");
	expect_(in_time, 0, START2 TRACK2(0, "   1/1   ", "a", 0)
	    "1200 > 2 stuck\n1200 2 < ask\n9150 > 2 on time\n"
	    "9150 > 2 stuck\n9200 2 < ask\n17150 > 2 ended at 17000\n"
	    "17900 > ended at 17900\n");

	write_list_("ab");
	ck_assert_int_eq(run_(one_left), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n9200" LATE("second")
	    "9200 2 < skip\n12000 > connected\n" UNTAGGED(12000, "b")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "b e at 12000\n"), NULL);

	ck_assert_int_eq(run_(known), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n100 2 < ask\n"
	    "7000 > ended at 7100\n7100" LATE("second")), NULL);
}
END_TEST

START_TEST(test_intake_streams_lag_all)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "800", "ended at 900" },
		{ "800", "2 ended at 900" },
		{ "1200", "2 stuck" },
		{ "2600", "stuck" },
		{ "11500", "USR1" },
		{ "12000", "2 ended at 3000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	last[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "200", "stuck" },
		{ "200", "2 stuck" },
		{ "90000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	expect_(steps, 0, START2 TRACK2(0, "   1/3   ", "a", 0)
	    "800 > ended at 900\n800 > 2 ended at 900\n"
	    RATE(800, "3", "0.9")
	    TRACK2(800, "   2/3   ", "b", 900)
	    "1200 > 2 stuck\n1200 2 < ask\n2600 > stuck\n2600 < ask\n"
	    "9200" LATE("second") "9200 2 < skip\n"
	    "10600" LATE(CFG_DEFAULT) "10600 < skip\n11500 > USR1\n"
	    "11500 log 5: USR1 signal received: no track to skip\n"
	    "12000 > 2 ended at 3000\n" UNTAGGED(12000, "c")
	    DECODE(12000, PREFIX "c") ENCODE2(12000, PREFIX "c")
	    GETS2(12000, "raw") "12000" BACK("2.8") NAMED(12000, "c")
	    FED2(12000) STARTS(12000, "2 ", "   3/3   ", "c", 12000)
	    "12000 > hang-up\n");

	write_list_("a");
	expect_(last, 0, START2 TRACK2(0, "   1/1   ", "a", 0)
	    "200 > stuck\n200 > 2 stuck\n200 < ask\n200 2 < ask\n"
	    "8200" LATE(CFG_DEFAULT) "8200" LATE("second"));
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

START_TEST(test_intake_streams_need)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "decoder writes" },
		{ "1010", "2 stuck" },
		{ "1010", "2 encoder stops" },
		{ "1100", "decoder writes" },
		{ "1100", "decoder writes" },
		{ "3000", "short" },
		{ "4000", "2 ended at 2000" },
		{ "4100", "decoder closes" },
		{ "4100", "2 encoder reads" },
		{ "4200", "ended at 4200" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	not_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "20", "decoder writes" },
		{ "3000", "short" },
		{ "3010", "2 stuck" },
		{ "3599", "short" },
		{ "3600", "2 on time" },
		{ "3601", "short" },
		{ "3610", "2 stuck" },
		{ "4100", "on time" },
		{ "4200", "short" },
		{ "4300", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	not_held_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 stuck" },
		{ "3000", "short" },
		{ "3010", "encoder stops" },
		{ "3010", "2 encoder stops" },
		{ "3020", "decoder writes" },
		{ "3100", "short" },
		{ "3200", "encoder reads" },
		{ "3300", "short" },
		{ "3400", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_much_raw_audio_();
	write_list_("ab");
	is_lasting = 1;
	expect_(steps, 0, START2 LASTING2(0, "   1/2   ", "a", 0)
	    "1000 > decoder writes\n" GETS(1000, "a") GETS2(1000, "a")
	    "1010 > 2 stuck\n1010 > 2 encoder stops\n"
	    "1100 > decoder writes\n1100 > decoder writes\n"
	    GETS(1100, "a") "1100 2 < ask\n3000 > short\n"
	    "3000" LATE("second") FED2(3000) "3000 2 < skip\n"
	    GETS(3000, "a") "4000 > 2 ended at 2000\n4000" WAITS UNKNOWN
	    "4100 > decoder closes\n4100 > 2 encoder reads\n" FED(4100)
	    "4200 > ended at 4200\n" RATE(4200, "7989150", "4.2")
	    RETURNS2(4200, "   2/2   ", "b", 4200, "1.2") "4200 > hang-up\n"
	    FED(4200) FED2(4200));

	ck_assert_int_eq(run_(not_late), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3601 > short\n"
	    "3610 > 2 stuck\n3700 2 < ask\n4100 > on time\n"
	    "4200 > short\n4200" LATE("second")), NULL);

	ck_assert_int_eq(run_(not_held_up), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n3100 > short\n"
	    "3200 > encoder reads\n" GETS(3200, "a") "3300 > short\n"
	    "3300" LATE("second")), NULL);
}
END_TEST

START_TEST(test_intake_streams_need_three)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "10", "2 stuck" },
		{ "110", "stuck" },
		{ "110", "encoder stops" },
		{ "110", "2 encoder stops" },
		{ "120", "decoder writes" },
		{ "599", "3 short" },
		{ "600", "3 short" },
		{ "699", "3 short" },
		{ "700", "3 short" },
		{ "710", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "10", "3 stuck" },
		{ "10", "stuck" },
		{ "10", "encoder stops" },
		{ "10", "3 encoder stops" },
		{ "20", "decoder writes" },
		{ "900", "2 short" },
		{ "910", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(3);
	use_much_raw_audio_();
	write_list_("a");
	is_lasting = 1;
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n599 > 3 short\n"
	    "600 > 3 short\n600" LATE("second")), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "\n699 > 3 short\n"
	    "700 > 3 short\n700" LATE(CFG_DEFAULT)), NULL);

	ck_assert_int_eq(run_(both), 0);
	ck_assert_ptr_ne(strstr(script_trace(), "\n900 > 2 short\n"
	    "900" LATE(CFG_DEFAULT)), NULL);
	ck_assert_ptr_ne(strstr(script_trace(), "900" LATE("third")), NULL);
}
END_TEST

static void
use_bursts_(void)
{
	use_streams_(2);
	write_list_("abcd");
	is_lasting = 1;
	raw_burst = 60;
}

static void
run_through_(const struct script_step *steps)
{
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_int_lt(script_now(), 1000000);
}

static void
expect_part_(const char *expected)
{
	if (NULL == strstr(script_trace(), expected))
		ck_abort_msg("no\n%s\nin\n%s", expected, script_trace());
}

START_TEST(test_intake_streams_refused_messages)
{
	struct script_step		one[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "blocked" },
		{ "20000", "unblocked" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "blocked" },
		{ "0", "2 blocked" },
		{ "20000", "2 unblocked" },
		{ NULL, NULL }
	};
	const struct script_step	for_a_while[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "2 blocked" },
		{ "9500", "2 unblocked" },
		{ "15000", "report" },
		{ "15000", "hang-up" },
		{ NULL, NULL }
	};
	char				refused[128];

	use_streams_(2);
	write_list_("a");
	is_lasting = 1;
	(void)snprintf(refused, sizeof(refused), "log 1: sendmsg: %s\n",
	    strerror(EMFILE));
	ck_assert_int_eq(run_(one), 1);
	expect_part_("9950 log 1: sendmsg: ");
	expect_part_("0 2 < track [   1/1   ] " PREFIX "a");
	one[2].what = "2 blocked";
	one[3].what = "2 unblocked";
	ck_assert_int_eq(run_(one), 1);
	expect_part_(refused);
	expect_part_("9950 log 1: sendmsg: ");
	expect_part_("0 < track [   1/1   ] " PREFIX "a");
	ck_assert_int_eq(run_(for_a_while), 0);
	ck_assert_ptr_eq(strstr(script_trace(), refused), NULL);
	expect_part_("9500 2 < track [   1/1   ] " PREFIX "a");

	write_list_("ab");
	ck_assert_int_eq(run_(both), 1);
	expect_part_("9950 log 1: sendmsg: ");
}
END_TEST

START_TEST(test_intake_streams_shorter)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4000" },
		{ "4000", "2 ended at 6000" },
		{ "track 2", "nothing" },
		{ "9000", "ended at 10500" },
		{ "9000", "2 ended at 10000" },
		{ "track 2", "nothing" },
		{ "14000", "2 ended at 14000" },
		{ "14000", "ended at 14501" },
		{ "15000", "USR1" },
		{ "skip 2", "2 ended at -100000" },
		{ "15000", "ended at 15400" },
		{ "16000", "USR1" },
		{ "skip 2", "2 ended at -100000" },
		{ "16000", "ended at -100000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const char			*starts[] = {
		"\n4000 < track [   2/6   ] " PREFIX "b e at 6000\n",
		"\n9000 < track [   3/6   ] " PREFIX "c e at 10000\n",
		"\n14000 < track [   4/6   ] " PREFIX "d e at 14501\n",
		"\n15000 < track [   5/6   ] " PREFIX "e e at 15400\n",
		"\n16000 < track [   6/6   ] " PREFIX "f e at 16000\n"
	};
	size_t				i;

	use_streams_(2);
	write_list_("abcdef");
	run_through_(steps);
	for (i = 0; i < sizeof(starts) / sizeof(starts[0]); i++)
		expect_part_(starts[i]);
	expect_part_(RATE(4000, "1", "6.0"));
}
END_TEST

static int
count_(const char *part)
{
	const char	*found = script_trace();
	int		 num = 0;

	while (NULL != (found = strstr(found, part))) {
		found += strlen(part);
		num++;
	}

	return (num);
}

static void
expect_nowhere_(const char *part)
{
	if (0 != count_(part))
		ck_abort_msg("%s\nin\n%s", part, script_trace());
}

#define CUT(name)	" log 4: stream: " name ": not done 8 seconds after" \
			    " another one; cutting the rest of its track\n"

START_TEST(test_intake_streams_gone)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "2 hang-up" },
		{ "3000", "decoder closes" },
		{ "4000", "ended at 4100" },
		{ "8000", "decoder closes" },
		{ "9000", "ended at 9100" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "2000", "hang-up" },
		{ "4000", "2 ended at 4100" },
		{ "track 2", "2 ended at 9100" },
		{ NULL, NULL }
	};
	const struct script_step	none_left[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "2000", "2 lost" },
		{ "3000", "2 hang-up" },
		{ "4000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	returns[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "lost" },
		{ "2000", "2 lost" },
		{ "3000", "2 hang-up" },
		{ "9000", "connected" },
		{ "track", "ended at 9500" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	is_lasting = 1;
	expect_(steps, 0, START2 LASTING2(0, "   1/2   ", "a", 0)
	    "1000 > 2 lost\n" FED2(1000) "2000 > 2 hang-up\n"
	    "3000 > decoder closes\n" FED(3000) "4000 > ended at 4100\n"
	    UNTAGGED(4000, "b") DECODE(4000, PREFIX "b")
	    ENCODE(4000, PREFIX "b") GETS(4000, "b") NAMED(4000, "b")
	    STARTS(4000, "", "   2/2   ", "b", 4100)
	    "8000 > decoder closes\n" FED(8000) "9000 > ended at 9100\n");
	ck_assert_int_eq(finished_status, 0);
	run_through_(first);
	expect_part_("\n4000 2 < track [   2/2   ] " PREFIX "b e at 4100\n");
	ck_assert_int_eq(finished_status, 0);

	run_through_(none_left);
	expect_part_("\n3000 > 2 hang-up\n4000 > hang-up\n");
	ck_assert_int_eq(finished_status, -1);
	run_through_(returns);
	expect_part_("\n3000 > 2 hang-up\n9000 > connected\n"
	    UNTAGGED(9000, "b"));
	expect_part_("\n9000 < track [   2/2   ] " PREFIX "b e at 9000\n");
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

START_TEST(test_intake_streams_gone_at_start)
{
	const struct script_step	two[] = {
		{ "0", "connected" },
		{ "0", "2 not connected" },
		{ "5000", "2 hang-up" },
		{ "track", "ended at 6000" },
		{ NULL, NULL }
	};
	const struct script_step	three[] = {
		{ "1000", "connected" },
		{ "5000", "2 hang-up" },
		{ "track", "ended at 10000" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "not connected" },
		{ "5000", "hang-up" },
		{ "30000", "2 connected" },
		{ "track 2", "2 ended at 31000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("a");
	run_through_(two);
	expect_part_("\n5000 > 2 hang-up\n" UNTAGGED(5000, "a"));
	expect_part_("\n5000 < track [   1/1   ] " PREFIX "a e at 5000\n");
	expect_nowhere_("not connected; starting");
	run_through_(first);
	expect_part_("\n30000 > 2 connected\n" UNTAGGED(30000, "a"));
	expect_nowhere_("not connected; starting");

	use_streams_(3);
	run_through_(three);
	expect_part_("\n5000 > 2 hang-up\n9000" MISSING("third")
	    UNTAGGED(9000, "a"));
}
END_TEST

START_TEST(test_intake_streams_rest)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "skip 2", "2 ended at 12600" },
		{ "track 2", "ended at 17000" },
		{ "skip 2", "2 ended at 17010" },
		{ "track 2", "ended at 26000" },
		{ "60000", "2 ended at 60000" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("abc");
	codec_ms[STREAMER_ENCODER + 1] = -1;
	run_through_(steps);
	expect_part_(START2 TRACK2(0, "   1/3   ", "a", 0)
	    "4000 > ended at 4090\n12100" CUT("second") "12100 2 < skip\n"
	    "12100 > 2 ended at 12600\n"
	    TRACK2(12100, "   2/3   ", "b", 12600) "12100 > ended at 17000\n"
	    "25000" CUT("second") "25000 2 < skip\n");
	expect_part_("25000 2 < skip\n25000 > 2 ended at 17010\n"
	    TRACK2(25000, "   3/3   ", "c", 25000) "25000 > ended at 26000\n"
	    "60000 > 2 ended at 60000\n62000" LET_GO("2 encoder"));
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

static const struct {
	const char	*type;
	const char	*filename;
	const char	*once;
	const char	*letters;
	const char	*meanwhile;
	int		 is_cut;
} last_tracks[] = {
	{ "autodetect", LIST, "yes", "ab", "nothing", 1 },
	{ "playlist", LIST, "yes", "ab", "nothing", 1 },
	{ "playlist", LIST, "yes", "a", "nothing", 0 },
	{ "playlist", LIST, "yes", "ab", "HUP", 1 },
	{ "playlist", LIST, "yes", "a", "HUP", 0 },
	{ "playlist", LIST, "no", "a", "nothing", 1 },
	{ "playlist", LIST, "no", "a", "HUP", 1 },
	{ "file", FILE_A, "yes", "", "nothing", 0 },
	{ "file", FILE_A, "no", "", "nothing", 1 },
	{ "program", "/some/pick", "yes", "ab", "nothing", 1 },
	{ "program", "/some/pick", "yes", "ab", "HUP", 1 },
	{ "program", "/some/pick", "yes", "a", "nothing", 0 },
	{ "program", "/some/pick", "no", "ab", "nothing", 1 }
};

#define NUM_LAST_TRACKS	((int)(sizeof(last_tracks) / sizeof(last_tracks[0])))

START_TEST(test_intake_streams_rest_followed)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5000", last_tracks[_i].meanwhile },
		{ "30000", "2 ended at 30000" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};
	const char			*cut;

	use_streams_(2);
	use_(last_tracks[_i].type, last_tracks[_i].filename,
	    last_tracks[_i].once);
	write_list_(last_tracks[_i].letters);
	picks = last_tracks[_i].letters;
	run_through_(steps);
	cut = strstr(script_trace(), "\n12100" CUT("second")
	    "12100 2 < skip\n30000 > 2 ended at 30000\n");
	ck_assert_int_eq(NULL != cut, last_tracks[_i].is_cut);
	ck_assert_int_eq(NULL != strstr(script_trace(), "cutting"),
	    last_tracks[_i].is_cut);
}
END_TEST

START_TEST(test_intake_streams_rest_three)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "4000", "ended at 4090" },
		{ "12050", "2 stuck" },
		{ "skip 3", "3 ended at 12200" },
		{ "track 3", "ended at 13000" },
		{ "13500", "2 ended at 12000" },
		{ "13500", "3 ended at 13000" },
		{ NULL, NULL }
	};

	use_streams_(3);
	write_list_("ab");
	run_through_(steps);
	expect_part_("4000 > ended at 4090\n12050 > 2 stuck\n"
	    "12100" CUT("second") "12100" CUT("third") "12100 2 < skip\n"
	    "12100 3 < skip\n12100 > 3 ended at 12200\n12200 2 < ask\n"
	    "12700" LATE("second") UNTAGGED(12700, "b"));
	expect_part_("b e at 12700\n12700 3 < track [   2/2   ] " PREFIX
	    "b e at 12700\n");
	ck_assert_ptr_eq(strstr(script_trace(), "12700 2 <"), NULL);
}
END_TEST

static void
use_pick_(const char *letters, long ms)
{
	use_("program", "/some/pick", "yes");
	picks = letters;
	pick_ms = ms;
}

START_TEST(test_intake_streams_rest_program)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "12500", "report" },
		{ "skip 2", "2 ended at 12600" },
		{ "track 2", "ended at 17000" },
		{ "60000", "2 ended at 60000" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "12500", "control ends" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_pick_("ab", 700);
	run_through_(steps);
	expect_part_("700 2 < track [pick] " PREFIX "a e at 700\n"
	    "4000 > ended at 4090\n12100 pick\n12500 > report\n"
	    "12500 playlist program /some/pick\n12800" CUT("second")
	    "12800 2 < skip\n12800 > 2 ended at 12600\n"
	    TRACK2(12800, "pick", "b", 12800) "12800 > ended at 17000\n"
	    "25000 pick\n"
	    "25700 log 3: /some/pick: output read error: EOF\n"
	    "60000 > 2 ended at 60000\n");
	ck_assert_int_eq(count_("cutting"), 1);
	ck_assert_int_eq(count_(" pick\n"), 3);
	ck_assert_int_eq(finished_status, 0);

	picks = "ab";
	ck_assert_int_eq(run_(ends), 0);
	expect_part_("12100 pick\n12500 > control ends\n");
	ck_assert_int_eq(count_("cutting"), 0);
	ck_assert_int_eq(finished_status, -1);
}
END_TEST

static const struct {
	const char	*what;
	const char	*when;
	const char	*then;
	const char	*noted;
	const char	*letters;
	int		 num_tracks;
} meanwhiles[] = {
	{ "2 ended at 12400", "12600", "nothing",
	    "2 ended at 12400\n12600 > nothing\n", "ab", 2 },
	{ "2 ended at 12400", "12600", "nothing",
	    "2 ended at 12400\n12600 > nothing\n", "a", 1 },
	{ "2 lost", "12600", "nothing", "2 lost\n12600 > nothing\n", "ab",
	    2 },
	{ "USR1", "skip 2", "2 ended at 12500", "USR1\n12500" SKIPPING
	    "12500 2 < skip\n12500 > 2 ended at 12500\n", "ab", 2 }
};

START_TEST(test_intake_streams_rest_meanwhile)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "12500", meanwhiles[_i].what },
		{ meanwhiles[_i].when, meanwhiles[_i].then },
		{ "13000", "hang-up" },
		{ NULL, NULL }
	};
	char				expected[512];

	use_streams_(2);
	use_pick_(meanwhiles[_i].letters, 700);
	run_through_(steps);
	(void)snprintf(expected, sizeof(expected),
	    "12100 pick\n12500 > %s12800 ", meanwhiles[_i].noted);
	expect_part_(expected);
	if (1 < meanwhiles[_i].num_tracks)
		expect_part_(NAMED(12800, "b"));
	else
		expect_part_("12800 log 3: /some/pick: output read error:"
		    " EOF\n");
	ck_assert_int_eq(count_("cutting"), 0);
	ck_assert_int_eq(count_(" pick\n"), 2);
	ck_assert_int_eq(count_("streaming"), meanwhiles[_i].num_tracks);
}
END_TEST

START_TEST(test_intake_streams_rest_reread)
{
	const struct script_step	added[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5000", "list ab" },
		{ "5000", "HUP" },
		{ "skip 2", "2 ended at 12000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	added_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5000", "HUP" },
		{ "15000", "list ab" },
		{ "20050", "HUP" },
		{ "skip 2", "2 ended at 20000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	added_silently[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5000", "HUP" },
		{ "15000", "list ab" },
		{ "30000", "2 ended at 30000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "5000", "no list" },
		{ "5000", "HUP" },
		{ "30000", "2 ended at 30000" },
		{ "end", "2 hang-up" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_("playlist", LIST, "yes");
	write_list_("a");
	run_through_(added);
	expect_part_("12100 log 5: rereading playlist\n12100" CUT("second")
	    "12100 2 < skip\n12100 > 2 ended at 12000\n"
	    TRACK2(12100, "   2/2   ", "b", 12100));
	ck_assert_int_eq(count_("rereading"), 1);

	write_list_("a");
	run_through_(added_late);
	expect_part_("12100 log 5: rereading playlist\n15000 > list ab\n"
	    "20050 > HUP\n20050" REREAD "20100 log 5: rereading playlist\n"
	    "20100" CUT("second") "20100 2 < skip\n");
	ck_assert_int_eq(count_("rereading"), 2);

	write_list_("a");
	run_through_(added_silently);
	expect_part_("12100 log 5: rereading playlist\n15000 > list ab\n"
	    "30000 > 2 ended at 30000\n");
	expect_part_("30000 2 < track [   2/2   ] " PREFIX "b");
	ck_assert_int_eq(count_("rereading"), 2);

	write_list_("a");
	ck_assert_int_eq(run_(lost), GAVE_UP);
	expect_part_("12100 log 5: rereading playlist\n"
	    "12100 log 3: " LIST ": No such file or directory\n"
	    "30000 > 2 ended at 30000\n");
	ck_assert_int_eq(count_("rereading"), 2);
	ck_assert_int_eq(count_("cutting"), 0);
}
END_TEST

START_TEST(test_intake_streams_rest_query_program)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "10000", "slow" },
		{ "11000", "USR2" },
		{ "skip 2", "2 ended at 12000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	last[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "10000", "slow" },
		{ "11000", "USR2" },
		{ "30000", "2 ended at 30000" },
		{ NULL, NULL }
	};
	const struct script_step	answers_then[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "10000", "fast" },
		{ "11100", "USR2" },
		{ "30000", "2 ended at 30000" },
		{ NULL, NULL }
	};
	const struct script_step	not_started[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "11000", "stopped" },
		{ "11000", "USR2" },
		{ "13000", "continues" },
		{ "skip 2", "2 ended at 12000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_queries_(NULL, 0);
	use_pick_("ab", 700);
	run_through_(steps);
	expect_part_("11000 query\n12100 pick\n12800" CUT("second")
	    "12800 2 < skip\n12800 > 2 ended at 12000\n12800 query\n");
	ck_assert_int_eq(count_("still running"), 0);
	ck_assert_int_eq(count_("update failed"), 0);

	query_ms = 0;
	picks = "a";
	run_through_(last);
	expect_part_("11000 query\n12100 pick\n"
	    "12800 log 3: /some/pick: output read error: EOF\n" QUERY(12800)
	    "17800 2 < update T3\n30000 > 2 ended at 30000\n");
	ck_assert_int_eq(count_(" pick\n"), 2);
	ck_assert_int_eq(count_("update failed"), 0);

	query_ms = 0;
	picks = "a";
	run_through_(answers_then);
	expect_part_("11100 query\n12100 pick\n"
	    "12800 log 3: /some/pick: output read error: EOF\n" QUERY(12800)
	    "13800 2 < update T3\n30000 > 2 ended at 30000\n");

	query_ms = 0;
	picks = "ab";
	run_through_(not_started);
	expect_part_("13000 > continues\n13000 query\n13000 pick\n"
	    "13700" CUT("second") "13700 2 < skip\n");
}
END_TEST

START_TEST(test_intake_streams_rest_query)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4090" },
		{ "10000", "slow" },
		{ "11000", "USR2" },
		{ "skip 2", "2 ended at 12000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_queries_(NULL, 0);
	write_list_("ab");
	run_through_(steps);
	expect_part_("11000 query\n12100" CUT("second") "12100 2 < skip\n"
	    "12100 > 2 ended at 12000\n14100" LET_GO("meta"));
}
END_TEST

#define PLAYS1(ms, mark, pos, f, data, start) \
			#ms " " mark "< track [" pos "] " PREFIX f " " data \
			    " at " #start "\n"

START_TEST(test_intake_kinds)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "track 3", "nothing" },
		{ "4000", "ended at 4000" },
		{ "4000", "2 ended at 6000" },
		{ "4000", "3 ended at 6000" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("fcr");
	write_list_("ab");
	run_through_(steps);
	expect_part_("0 > 3 connected\n" UNTAGGED(0, "a")
	    DECODE(0, PREFIX "a") ENCODE(0, PREFIX "a") GETS(0, "raw") FED(0)
	    "0 3 encode " PREFIX "a\n0 log 6: running command: 3 encoder\n"
	    NAMED(0, "a")
	    PLAYS1(0, "", "   1/2   ", "a", "e", 0)
	    PLAYS1(0, "2 ", "   1/2   ", "a", "a", 0)
	    PLAYS1(0, "3 ", "   1/2   ", "a", "e", 0));
	expect_part_(RATE(4000, "1", "4.0"));
	expect_part_(PLAYS1(4000, "", "   2/2   ", "b", "e", 6000)
	    PLAYS1(4000, "2 ", "   2/2   ", "b", "b", 6000));
}
END_TEST

START_TEST(test_intake_kinds_three_lengths)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "track 3", "nothing" },
		{ "4000", _i ? "ended at 4000" : "ended at 4800" },
		{ "4000", "2 ended at 4400" },
		{ "4000", _i ? "3 ended at 4800" : "3 ended at 4000" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_(_i ? "rcf" : "fcr");
	write_list_("ab");
	run_through_(steps);
	expect_part_(RATE(4000, "1", "4.8"));
	expect_part_(PLAYS1(4000, "", "   2/2   ", "b", "e", 4400)
	    PLAYS1(4000, "2 ", "   2/2   ", "b", "b", 4400)
	    PLAYS1(4000, "3 ", "   2/2   ", "b", "e", 4400));
}
END_TEST

START_TEST(test_intake_kinds_return)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4000" },
		{ "4000", "2 ended at 4000" },
		{ "13000", "2 lost" },
		{ "14000", "2 connected" },
		{ "16000", "ended at 16000" },
		{ "track 2", "2 lost" },
		{ "20000", "ended at 20000" },
		{ "28001", "2 connected" },
		{ "32000", "ended at 32000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const char			*kinds[] = { "fc", "fr", "cr" };

	use_kinds_(kinds[_i]);
	write_list_("abcde");
	run_through_(steps);
	expect_part_("\n14000 > 2 connected\n14000" WAITS NOT_FED
	    "16000 > ended at 16000\n");
	expect_part_("\n16000" BACK("3.0"));
	expect_part_("\n28001 > 2 connected\n28001" WAITS NOT_FED
	    "32000 > ended at 32000\n");
	expect_part_("\n32000" BACK("16.0"));
	expect_nowhere_("2 < track [   4/5   ]");
	ck_assert_int_eq(count_("decode "), 'f' == kinds[_i][0] ? 5 : 0);
}
END_TEST

START_TEST(test_intake_kinds_start_late)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3500", "2 lost" },
		{ "4000", "ended at 4000" },
		{ "12000", "2 connected" },
		{ "20000", "ended at 20000" },
		{ "20000", "2 ended at 20600" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "connected" },
		{ "9000", "2 connected" },
		{ "10000", "USR1" },
		{ "skip 2", "ended at 10000" },
		{ "10000", "2 ended at 10000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	stuck[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 stuck" },
		{ "4000", "ended at 4000" },
		{ "9000", "2 ended at 1000" },
		{ "10000", "hang-up" },
		{ NULL, NULL }
	};
	const char			*kinds[] = { "fc", "fr", "cr" };
	const int			is_copy = 'c' == kinds[_i][1];

	use_kinds_(kinds[_i]);
	write_list_("abc");
	run_through_(steps);
	expect_part_("\n12000 > 2 connected\n12000 ");
	expect_part_("\n12000" BACK("8.5"));
	expect_nowhere_(WAITS);
	if (is_copy)
		expect_part_(PLAYS1(12000, "2 ", "   2/3   ", "b", "b", 4000));
	else
		expect_part_(PLAYS1(12000, "2 ", "   2/3   ", "b", "e", 4000));
	if (is_copy)
		expect_part_(PLAYS1(20000, "2 ", "   3/3   ", "c", "c", 20600));
	else
		expect_part_(PLAYS1(20000, "2 ", "   3/3   ", "c", "e", 20600));

	run_through_(first);
	expect_part_("\n8000" MISSING("second"));
	expect_part_("\n9000" BACK("1.0"));
	expect_part_("< track [   1/3   ] " PREFIX "a ");
	expect_part_("\n9000 2 < track [   1/3   ] ");
	expect_part_("\n10000 2 < skip\n");

	run_through_(stuck);
	expect_part_("\n4000 2 < skip\n");
	expect_part_("\n9000 > 2 ended at 1000\n9000");
	expect_part_("\n9000" BACK("5.0"));
	expect_part_("\n9000 2 < track [   2/3   ] ");
}
END_TEST

START_TEST(test_intake_kinds_start_late_pause)
{
	const struct script_step	again[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "2 connected" },
		{ "3000", "2 lost" },
		{ "4000", "2 connected" },
		{ "20000", "ended at 20000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	next[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "2 connected" },
		{ "3000", "2 lost" },
		{ "4000", "ended at 4000" },
		{ "5000", "2 connected" },
		{ "11000", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_(_i ? "cr" : "fc");
	write_list_("ab");
	run_through_(again);
	expect_part_("\n2000" BACK("1.0"));
	ck_assert_int_eq(count_(" 2 < track "), 3);
	ck_assert_int_eq(count_(WAITS), 1);
	expect_part_("\n8100" WAITS NOT_FED "20000 > ended at 20000\n");
	run_through_(next);
	expect_part_("\n10000" BACK("7.0"));
	expect_part_("\n10000 2 < track [   2/2   ] ");
	expect_nowhere_(WAITS);
}
END_TEST

START_TEST(test_intake_kinds_start_late_through)
{
	const struct script_step	lost[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 ended at 3000" },
		{ "3500", "2 lost" },
		{ "4000", "2 connected" },
		{ "8000", "ended at 8000" },
		{ "track 2", "2 lost" },
		{ "9000", "2 connected" },
		{ "9500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	left_out[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "2000", "2 stuck" },
		{ "3000", "3 ended at 3000" },
		{ "3500", "2 ended at 3000" },
		{ "9000", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_(_i ? "crc" : "fcc");
	write_list_("ab");
	num_streams = 2;
	run_through_(lost);
	expect_part_("\n4000" WAITS NOT_FED "8000 > ended at 8000\n");
	ck_assert_int_eq(count_(" 2 < track [   1/2   ] "), 1);
	expect_part_("\n9000 2 < track [   2/2   ] ");
	num_streams = 3;
	run_through_(left_out);
	expect_part_("\n3000" LATE("second"));
	expect_part_("\n3500" WAITS NOT_FED);
	ck_assert_int_eq(count_(" 2 < track "), 1);
}
END_TEST

START_TEST(test_intake_kinds_start_late_fails)
{
	const struct script_step	no_file[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "1000", "no file a" },
		{ "2000", "2 connected" },
		{ "9000", "ended at 9000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	no_encoder[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "1000", "2 encoder fails" },
		{ "2000", "2 connected" },
		{ "3000", "2 encoder works" },
		{ "9000", "ended at 9000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	crashes[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "2 connected" },
		{ "3000", "2 ended at 3000" },
		{ "20000", "ended at 20000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cc");
	write_list_("ab");
	run_through_(no_file);
	expect_part_("\n2000 log 3: " PREFIX "a.raw: ");
	expect_part_("\n8100" WAITS NOT_FED);
	ck_assert_int_eq(count_(" log 3: "), 1);
	expect_part_("\n9000" BACK("8.0"));
	write_file_(FILE_A, "a", 1);

	use_kinds_("cr");
	run_through_(no_encoder);
	expect_part_("\n2000 2 encode " PREFIX "a\n2000" WAITS
	    "its encoder has failed\n");
	ck_assert_int_eq(count_(WAITS), 1);
	ck_assert_int_eq(count_("2 encode "), 3);
	expect_part_("\n9000" BACK("8.0"));

	encoder_status = 256;
	codec_ms[STREAMER_ENCODER + 1] = 1000;
	run_through_(crashes);
	expect_part_("\n3000 log 4: encoder exited with code 1: " PREFIX
	    "a.raw: 2 encoder\n");
	ck_assert_int_eq(count_("encoder exited"), 1);
	expect_nowhere_(CUT(CFG_DEFAULT));
}
END_TEST

START_TEST(test_intake_kinds_start_late_dropped)
{
	const struct script_step	too_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "stopped" },
		{ "7000", "2 connected" },
		{ "8001", "continues" },
		{ "20000", "ended at 20000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost_again[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "stopped" },
		{ "3000", "2 connected" },
		{ "3500", "2 lost" },
		{ "4000", "continues" },
		{ "5000", "ended at 5000" },
		{ "track", "2 connected" },
		{ "12000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	skipped[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "stopped" },
		{ "3000", "2 connected" },
		{ "3500", "USR1" },
		{ "skip", "ended at 3500" },
		{ "4000", "continues" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	over[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "USR1" },
		{ "2500", "2 connected" },
		{ "3000", "ended at 2100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("ab");
	run_through_(too_late);
	expect_part_("\n8001 2 encode " PREFIX "a\n8001 log 6: running command:"
	    " 2 encoder\n8001" WAITS NOT_FED);
	ck_assert_int_eq(count_(" 2 < track [   1/2   ] "), 1);
	run_through_(lost_again);
	expect_part_("\n11000" BACK("10.0"));
	ck_assert_int_eq(count_(" 2 < track "), 2);
	run_through_(skipped);
	ck_assert_int_eq(count_(" 2 < track [   1/2   ] "), 1);
	expect_part_("\n4000" BACK("3.0"));
	run_through_(over);
	ck_assert_int_eq(count_("2 encode " PREFIX "a"), 1);
	expect_part_("\n3000" BACK("2.0"));
}
END_TEST

START_TEST(test_intake_kinds_late)
{
	const struct script_step	catches_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 stuck" },
		{ "15000", "2 on time" },
		{ "16000", "ended at 16000" },
		{ "16000", "2 ended at 16000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	too_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 stuck" },
		{ "12000", "ended at 12000" },
		{ "13000", "2 ended at 3000" },
		{ "16000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	last[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 stuck" },
		{ "12000", "ended at 12000" },
		{ "19000", "2 ended at 12000" },
		{ NULL, NULL }
	};

	use_kinds_(_i ? "fr" : "fc");
	write_list_("ab");
	run_through_(catches_up);
	expect_nowhere_(LATE("second"));
	expect_nowhere_("2 < skip");
	expect_part_(" 2 < track [   2/2   ] ");

	write_list_("abc");
	run_through_(too_late);
	expect_part_("\n12000 > ended at 12000\n12000" LATE("second"));
	expect_part_("\n12000 2 < skip\n");
	expect_part_("\n13000" BACK("1.0"));

	write_list_("a");
	run_through_(last);
	expect_part_("\n12000 > ended at 12000\n12000" LATE("second"));
	expect_nowhere_("2 < skip");
	expect_part_("\n12000 < end\n19000 > 2 ended at 12000\n");
}
END_TEST

START_TEST(test_intake_kinds_all_late)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "stuck" },
		{ "1000", "2 stuck" },
		{ "60000", "ended at 60000" },
		{ "60000", "2 ended at 60000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("ab");
	run_through_(steps);
	expect_nowhere_("going on without it");
	expect_part_("\n60000 2 < track [   2/2   ] ");
}
END_TEST

START_TEST(test_intake_kinds_late_alone)
{
	const struct script_step	stuck[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "11050", "stuck" },
		{ "16000", "on time" },
		{ "16050", "stuck" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	catches_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "11050", "stuck" },
		{ "60000", "ended at 60000" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("ab");
	run_through_(stuck);
	expect_part_("\n16050 > stuck\n16100 < ask\n24200" LATE(CFG_DEFAULT));
	expect_part_("\n24200 < skip\n");
	expect_part_("\n24200" BACK("23.2"));
	expect_nowhere_(CUT(CFG_DEFAULT));

	write_list_("a");
	run_through_(catches_up);
	expect_nowhere_("going on without it");
	expect_nowhere_("< skip");

	use_pick_("a", 0);
	run_through_(catches_up);
	expect_nowhere_("going on without it");
	ck_assert_int_eq(count_(" pick\n"), 2);
	use_pick_("ab", 0);
	run_through_(stuck);
	expect_part_("\n24200 pick\n24200" LATE(CFG_DEFAULT));
	expect_part_("\n24200 < skip\n");
	ck_assert_int_eq(count_(" pick\n"), 2);
}
END_TEST

START_TEST(test_intake_kinds_slow_start)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "20000", "ended at 20000" },
		{ "20000", "2 ended at 20000" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	use_pick_("a", 0);
	use_queries_(NULL, 9000);
	run_through_(steps);
	expect_part_("\n20000 > 2 ended at 20000\n20000 pick\n");
	ck_assert_int_eq(count_(" pick\n"), 2);
}
END_TEST

START_TEST(test_intake_kinds_late_next_to_another)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "3050", "stuck" },
		{ "20000", "3 ended at 20000" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	away[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "3050", "stuck" },
		{ "60000", "on time" },
		{ "61000", "ended at 61000" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("crr");
	write_list_("ab");
	run_through_(steps);
	expect_part_("\n20000 > 3 ended at 20000\n20000" LATE(CFG_DEFAULT));
	ck_assert_int_eq(count_("going on without it"), 1);

	use_kinds_("cr");
	run_through_(away);
	expect_nowhere_("going on without it");
}
END_TEST

#define HANGS(mark, name) \
			" log 4: stream: " name ": encoder hangs or is too" \
			    " slow: " mark "encoder\n"

START_TEST(test_intake_streams_encoder_hangs)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "5000", "runs dry" },
		{ "5000", "decoder writes" },
		{ "skip 2", "2 ended empty" },
		{ "9000", "recovers" },
		{ "9000", "2 recovers" },
		{ "9000", "2 encoder reads" },
		{ "14000", "decoder closes" },
		{ "15000", "ended at 15000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	each_track[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "5000", "runs dry" },
		{ "skip 2", "2 ended empty" },
		{ "14000", "decoder closes" },
		{ "15000", "ended at 15000" },
		{ "15000", "2 runs dry" },
		{ "15010", "decoder writes" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_much_raw_audio_();
	write_list_("ab");
	is_lasting = 1;
	expect_(steps, 0, START2 LASTING2(0, "   1/2   ", "a", 0)
	    "10 > 2 encoder stops\n10 > 2 runs dry\n"
	    "20 > decoder writes\n" GETS(20, "a")
	    "5000 > runs dry\n5000 > decoder writes\n"
	    "8600" HANGS("2 ", "second") FED2(8600) "8600 2 < skip\n"
	    "8600 > 2 ended empty\n8600" WAITS "its encoder has failed\n"
	    GETS(8600, "a") "9000 > recovers\n9000 > 2 recovers\n"
	    "9000 > 2 encoder reads\n14000 > decoder closes\n" FED(14000)
	    "15000 > ended at 15000\n" RATE(15000, "1677722", "15.0")
	    RETURNS2(15000, "   2/2   ", "b", 15000, "6.4")
	    "15000 > hang-up\n" FED(15000) FED2(15000));

	write_list_("abc");
	run_through_(each_track);
	expect_part_("\n8600" HANGS("2 ", "second"));
	expect_part_("\n23500" HANGS("2 ", "second"));
	ck_assert_int_eq(count_("hangs or is too slow"), 2);
}
END_TEST

START_TEST(test_intake_streams_encoder_slow)
{
	const struct script_step	recovers[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "5000", "runs dry" },
		{ "8450", "2 recovers" },
		{ "8510", "2 runs dry" },
		{ "20000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	less_late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "5000", "runs dry" },
		{ "8450", "2 runs dry" },
		{ "20000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	exactly[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "20", "decoder writes" },
		{ "100", "2 runs dry" },
		{ "101", "runs dry" },
		{ "20000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	not_held_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "30000", "2 encoder reads" },
		{ "30000", "runs dry" },
		{ "60000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_much_raw_audio_();
	write_list_("a");
	is_lasting = 1;
	run_through_(recovers);
	expect_part_("\n17100" HANGS("2 ", "second"));
	ck_assert_int_eq(count_("hangs or is too slow"), 1);
	run_through_(less_late);
	expect_part_("\n17000" HANGS("2 ", "second"));
	ck_assert_int_eq(count_("hangs or is too slow"), 1);
	run_through_(exactly);
	expect_part_("\n8600" HANGS("2 ", "second"));
	run_through_(not_held_up);
	expect_nowhere_("hangs or is too slow");
	expect_nowhere_("2 < skip");
}
END_TEST

START_TEST(test_intake_streams_encoder_or_server)
{
	const struct script_step	server[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "9450", "2 stuck" },
		{ "9950", "runs dry" },
		{ "12000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	encoder[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "9450", "2 stuck" },
		{ "9850", "runs dry" },
		{ "12000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "10", "encoder stops" },
		{ "10", "runs dry" },
		{ "10", "2 encoder stops" },
		{ "10", "2 runs dry" },
		{ "20", "decoder writes" },
		{ "5000", "3 runs dry" },
		{ "12000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_much_raw_audio_();
	write_list_("a");
	is_lasting = 1;
	run_through_(server);
	expect_part_("\n10000" LATE("second"));
	expect_nowhere_("hangs or is too slow");
	run_through_(encoder);
	expect_part_("\n9900" HANGS("2 ", "second"));
	expect_nowhere_("going on without it");

	use_streams_(3);
	run_through_(both);
	expect_part_("\n8600" HANGS("", CFG_DEFAULT));
	expect_part_("\n8600" HANGS("2 ", "second"));
}
END_TEST

START_TEST(test_intake_streams_encoder_hangs_at_end)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "2 runs dry" },
		{ "14000", "decoder closes" },
		{ "15000", "ended at 15000" },
		{ "skip 2", "2 ended empty" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	is_lasting = 1;
	run_through_(steps);
	expect_part_("\n23000" CUT("second"));
	expect_nowhere_("hangs or is too slow");
}
END_TEST

START_TEST(test_intake_streams_server_late_after_end)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "1000", "3 lost" },
		{ "2000", "3 connected" },
		{ "2900", "decoder closes" },
		{ "3000", "ended at 3000" },
		{ "10750", "2 stuck" },
		{ "10850", "lost" },
		{ "skip 2", "2 ended empty" },
		{ "12000", "2 hang-up" },
		{ NULL, NULL }
	};

	use_streams_(3);
	write_list_("ab");
	is_lasting = 1;
	run_through_(steps);
	expect_part_("\n10800 2 < ask\n10850 > lost\n11000" CUT("second"));
	expect_nowhere_("hangs or is too slow");
}
END_TEST

START_TEST(test_intake_kinds_encoder_hangs_alone)
{
	const struct script_step	hangs[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "11050", "runs dry" },
		{ "skip", "ended empty" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	catches_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "11050", "runs dry" },
		{ "60000", "ended at 60000" },
		{ NULL, NULL }
	};

	use_kinds_(_i ? "fc" : "rc");
	is_lasting = _i;
	write_list_("ab");
	run_through_(hangs);
	expect_part_("\n27200" HANGS("", CFG_DEFAULT));
	expect_part_("\n27200 < skip\n");
	expect_nowhere_(CUT(CFG_DEFAULT));
	expect_part_("\n27200 2 < track [   2/2   ] ");

	write_list_("a");
	run_through_(catches_up);
	expect_nowhere_("hangs or is too slow");
	expect_nowhere_("< skip");

	use_pick_("a", 0);
	run_through_(catches_up);
	expect_nowhere_("hangs or is too slow");
	ck_assert_int_eq(count_(" pick\n"), 2);
	use_pick_("ab", 0);
	run_through_(hangs);
	expect_part_("\n27200 pick\n27200" HANGS("", CFG_DEFAULT));
}
END_TEST

START_TEST(test_intake_kinds_no_encoder_hangs)
{
	const struct script_step	copy[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "8001", "2 connected" },
		{ "11050", "runs dry" },
		{ "60000", "ended at 60000" },
		{ "60000", "2 ended at 60000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("ab");
	run_through_(copy);
	expect_nowhere_("hangs or is too slow");
	expect_nowhere_("< skip");
	expect_part_("\n60000 2 < track [   2/2   ] ");
}
END_TEST

START_TEST(test_intake_kinds_no_decoder)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "1500", "decoder writes" },
		{ "2000", "2 connected" },
		{ "8000", "ended at 8000" },
		{ "track 2", "2 lost" },
		{ "12000", "ended at 12000" },
		{ "14000", "2 connected" },
		{ "16000", "ended at 16000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cf");
	write_list_("abcd");
	is_lasting = 1;
	run_through_(steps);
	expect_part_("\n1500 > decoder writes\n1500 nobody reads from the"
	    " decoder\n2000 > 2 connected\n2000" WAITS UNKNOWN
	    "8000 > ended at 8000\n");
	expect_part_("\n8000" BACK("7.0"));
	expect_part_("\n14000 > 2 connected\n14000" WAITS UNKNOWN
	    "16000 > ended at 16000\n");
	expect_part_("\n16000" BACK("8.0"));
	expect_nowhere_("decode " PREFIX "c");
	ck_assert_int_eq(count_("decode "), 3);
}
END_TEST

START_TEST(test_intake_kinds_encoder_fails)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "2000", "2 ended at 2000" },
		{ "10500", "ended at 10500" },
		{ "track 2", "nothing" },
		{ "12000", "2 ended at 12000" },
		{ "12300", "ended at 12300" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	no_time[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "track 2", "2 ended at -100000" },
		{ "10500", "ended at 10500" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("abc");
	encoder_status = 256;
	run_through_(steps);
	expect_part_("\n2000 > 2 ended at 2000\n2000 log 4: encoder exited with"
	    " code 1: " PREFIX "a.raw: 2 encoder\n10500 > ended at 10500\n");
	expect_part_("< track [   2/3   ] " PREFIX "b b at 10500\n");
	expect_part_("< track [   3/3   ] " PREFIX "c c at 12300\n");

	encoder_status = 0;
	run_through_(steps);
	expect_part_("\n2000 > 2 ended at 2000\n10000" CUT(CFG_DEFAULT));
	run_through_(no_time);
	expect_nowhere_(CUT(CFG_DEFAULT));
	expect_part_("< track [   2/3   ] " PREFIX "b b at 10500\n");
}
END_TEST

START_TEST(test_intake_kinds_encoder_fails_once)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "2000", "2 ended at 2000" },
		{ "2500", "encoders recover" },
		{ "3000", "ended at 3000" },
		{ "5000", "2 ended at 5000" },
		{ "skip", "ended at 13100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("abc");
	encoder_status = 256;
	run_through_(steps);
	ck_assert_int_eq(count_(" log 4: encoder exited with code 1: "), 1);
	expect_part_("< track [   2/3   ] " PREFIX "b b at 3000\n");
	expect_part_("5000 > 2 ended at 5000\n13000" CUT(CFG_DEFAULT));
	expect_part_("< track [   3/3   ] " PREFIX "c c at 13100\n");
}
END_TEST

START_TEST(test_intake_kinds_encoder_fails_meanwhile)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "21000", "USR2" },
		{ "24000", "2 ended at 24000" },
		{ "40000", "ended at 40000" },
		{ "62000", "hang-up" },
		{ NULL, NULL }
	};

	use_kinds_("cr");
	write_list_("ab");
	use_queries_(NULL, 20000);
	encoder_status = 256;
	codec_ms[STREAMER_ENCODER + 1] = 3400;
	run_through_(steps);
	expect_part_("\n24000 log 4: encoder exited with code 1: " PREFIX "a");
	expect_nowhere_(CUT(CFG_DEFAULT));
}
END_TEST

START_TEST(test_intake_kinds_start)
{
	const struct script_step	skipped[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "500", "USR1" },
		{ "1000", "continues" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "ended at 4000" },
		{ "4500", "2 stuck" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	errs[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "500", "worker errs" },
		{ NULL, NULL }
	};

	use_kinds_("rr");
	write_list_("ab");
	stops_after = STREAMER_QUERY;
	run_through_(skipped);
	ck_assert_int_eq(count_("encode " PREFIX "a"), 1);
	ck_assert_int_eq(count_("encode " PREFIX "b"), 2);
	run_through_(late);
	expect_part_(LATE("second"));
	ck_assert_int_eq(count_("encode " PREFIX "a"), 2);
	ck_assert_int_eq(count_("encode " PREFIX "b"), 1);
	refuses = STREAMER_ENCODER;
	is_silent = 1;
	ck_assert_int_eq(run_(errs), 1);
	ck_assert_int_eq(count_("encode "), 1);
}
END_TEST

START_TEST(test_intake_streams_rest_encoder_ends)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 encoder closes" },
		{ "1000", "decoder writes" },
		{ "3000", "decoder closes" },
		{ "4000", "ended at 4090" },
		{ "skip 2", "2 ended at 2000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("ab");
	is_lasting = 1;
	encoder_status = 256;
	codec_ms[STREAMER_ENCODER + 1] = 2000;
	run_through_(steps);
	expect_part_("4000 > ended at 4090\n12100" EARLY2("a")
	    "12100" CUT("second") "12100 2 < skip\n12100 > 2 ended at 2000\n"
	    UNTAGGED(12100, "b"));
}
END_TEST

START_TEST(test_intake_streams_byte_rate)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "29000", "decoder closes" },
		{ "30000", "2 ended at 30040" },
		{ "30000", "ended at 30000" },
		{ "59000", "decoder closes" },
		{ "60000", "ended at 60000" },
		{ "60000", "2 ended at 60000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	run_through_(steps);
	expect_part_("\n30000 > ended at 30000\n" RATE(30000, "2", "30.0")
	    "30000 log 6: ");
	expect_part_("\n60000 > 2 ended at 60000\n60000 log 6: ");
}
END_TEST

START_TEST(test_intake_streams_byte_rate_changes)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "900", "decoder closes" },
		{ "1000", "ended at 1000" },
		{ "1000", "2 ended at 1000" },
		{ "3900", "decoder closes" },
		{ "4000", "ended at 4000" },
		{ "4000", "2 ended at 4000" },
		{ "4400", "decoder closes" },
		{ "4500", "ended at 4500" },
		{ "4500", "2 ended at 4500" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	run_through_(steps);
	expect_part_("\n1000 > 2 ended at 1000\n" RATE(1000, "60", "1.0")
	    "1000 log 6: ");
	expect_part_("\n4000 > 2 ended at 4000\n" RATE(4000, "20", "3.0")
	    "4000 log 6: ");
	expect_part_("\n4500 > 2 ended at 4500\n4500 log 6: ");
}
END_TEST

START_TEST(test_intake_streams_byte_rate_mixed)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "29000", "decoder closes" },
		{ "30000", "ended at 30000" },
		{ "30000", "2 ended at 30000" },
		{ "40000", "short" },
		{ "49000", "decoder closes" },
		{ "50000", "ended at 50000" },
		{ "50000", "2 ended at 50000" },
		{ "79000", "decoder closes" },
		{ "80000", "ended at 80000" },
		{ "80000", "2 ended at 80000" },
		{ "80100", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	run_through_(steps);
	expect_part_("\n50000 > 2 ended at 50000\n50000 log 4: " PREFIX
	    "b.raw: decoder output has another byte rate than in other tracks;"
	    " streams that drop out wait for the next track\n50000 log 6: ");
	expect_part_("\n80000 > 2 ended at 80000\n80000 log 6: ");
	ck_assert_int_eq(streams[0].num_read, 60);
}
END_TEST

START_TEST(test_intake_streams_byte_rate_not_told)
{
	const struct script_step	skipped[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "900", "decoder closes" },
		{ "1000", "ended at 1000" },
		{ "1000", "USR1" },
		{ "1100", "2 ended at 1100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	early[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "ended at 1000" },
		{ "1000", "2 lost" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	run_through_(skipped);
	ck_assert_ptr_eq(strstr(script_trace(), "decoder output"), NULL);
	run_through_(early);
	ck_assert_ptr_eq(strstr(script_trace(), "decoder output"), NULL);
}
END_TEST

#define MEASURED	{ "0", "connected" }, { "0", "2 connected" }, \
			    { "29000", "decoder closes" }, \
			    { "30000", "ended at 30000" }, \
			    { "30000", "2 ended at 30000" }

/* num is in bytes. A track has 2 bytes a second. */
static void
expect_read_(const struct script_step *steps, size_t i, int num)
{
	raw_burst = 60;
	run_through_(steps);
	ck_assert_msg(num == streams[i].num_read, "%d instead of %d bytes",
	    streams[i].num_read, num);
}

START_TEST(test_intake_streams_lead)
{
	const struct script_step	before[] = {
		MEASURED,
		{ "30450", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	after[] = {
		MEASURED,
		{ "30550", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unknown[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "100", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	expect_read_(unknown, 0, 60);
	expect_read_(before, 0, 20);
	expect_read_(before, 1, 20);
	expect_read_(after, 0, 21);
	expect_read_(after, 1, 21);
}
END_TEST

START_TEST(test_intake_streams_lead_start)
{
	const struct script_step	early[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "29000", "decoder closes" },
		{ "30000", "ended at 45000" },
		{ "30000", "2 ended at 45000" },
		{ "34950", "nothing" },
		{ "34960", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	later[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "29000", "decoder closes" },
		{ "30000", "ended at 45000" },
		{ "30000", "2 ended at 45000" },
		{ "37050", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "100", "continues" },
		{ "29000", "decoder closes" },
		{ "30100", "ended at 30100" },
		{ "30100", "2 ended at 30100" },
		{ "35100", "continues" },
		{ "35150", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unknown[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "100", "continues" },
		{ "29000", "decoder closes" },
		{ "30100", "ended at 30100" },
		{ "30100", "2 ended at 30100" },
		{ "30200", "continues" },
		{ "31000", "lost" },
		{ "31000", "2 lost" },
		{ "40000", "connected" },
		{ "45000", "continues" },
		{ "45050", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	expect_read_(early, 0, 0);
	expect_read_(later, 0, 2);
	stops_after = STREAMER_DECODER;
	expect_read_(late, 0, 30);
	expect_read_(unknown, 0, 20);
}
END_TEST

START_TEST(test_intake_streams_lead_reach)
{
	const struct script_step	within[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "7900", "decoder closes" },
		{ "8000", "burst 400" },
		{ "8000", "ended at 8000" },
		{ "8000", "2 ended at 8000" },
		{ "14050", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	beyond[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "7900", "decoder closes" },
		{ "8000", "burst 400" },
		{ "8000", "ended at 8000" },
		{ "8000", "2 ended at 8000" },
		{ "14150", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	expect_read_(within, 0, 120);
	expect_read_(beyond, 0, 400);
}
END_TEST

START_TEST(test_intake_streams_lead_short)
{
	const struct script_step	once[] = {
		MEASURED,
		{ "30550", "short" },
		{ "30580", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	soon[] = {
		MEASURED,
		{ "30550", "short for 999" },
		{ "30580", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	later[] = {
		MEASURED,
		{ "30550", "short for 1000" },
		{ "30580", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	twice[] = {
		MEASURED,
		{ "30550", "2 short" },
		{ "30750", "short" },
		{ "30780", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	next[] = {
		MEASURED,
		{ "30550", "short" },
		{ "59000", "decoder closes" },
		{ "60000", "ended at 60000" },
		{ "60000", "2 ended at 60000" },
		{ "60050", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	expect_read_(once, 0, 41);
	expect_read_(once, 1, 41);
	expect_read_(soon, 0, 41);
	expect_read_(later, 0, 21);
	expect_read_(twice, 0, 60);
	expect_read_(next, 0, 20);
}
END_TEST

START_TEST(test_intake_streams_lead_short_in_vain)
{
	const struct script_step	slow_decoder[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "29000", "decoder closes" },
		{ "30000", "burst 19" },
		{ "30000", "ended at 30000" },
		{ "30000", "2 ended at 30000" },
		{ "30550", "short" },
		{ "30560", "decoder writes" },
		{ "30560", "decoder writes" },
		{ "30560", "decoder writes" },
		{ "30580", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	slow_encoder[] = {
		MEASURED,
		{ "30100", "encoder stops" },
		{ "30650", "short" },
		{ "30680", "hang-up" },
		{ NULL, NULL }
	};

	use_bursts_();
	expect_read_(slow_decoder, 0, 21);
	expect_read_(slow_encoder, 0, 20);
	expect_read_(slow_encoder, 1, 21);
}
END_TEST

/*
 * The first track sets the rate: 20,160 bytes a second, which is two letters.
 */
static void
use_steps_of_(const char *kinds)
{
	use_kinds_(kinds);
	write_list_("abcd");
	is_lasting = 1;
	raw_burst = 60;
	hides_raw_audio = 1;
	relay_libc.read = read_step_;
	relay_libc.write = write_much_;
}

static void
use_steps_(void)
{
	use_steps_of_("ff");
}

static void
run_steps_(int num, const struct script_step *steps)
{
	raw_burst = num;
	run_through_(steps);
}

#define TOLD		{ "0", "connected" }, { "0", "2 connected" }, \
			    { "29000", "decoder closes" }, \
			    { "29000", "burst 200" }, \
			    { "30000", "ended at 30000" }, \
			    { "30000", "2 ended at 30000" }
#define JOINS2(ms, pos, f, s, start) \
			ENCODE2(ms, PREFIX f) #ms BACK(s) \
			    STARTS(ms, "2 ", pos, f, start)

START_TEST(test_intake_streams_rest_join)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "29000", "decoder closes" },
		{ "29000", "burst 20" },
		{ "30000", "ended at 30000" },
		{ "30000", "2 ended at 30000" },
		{ "30000", "3 ended at 30000" },
		{ "31500", "3 lost" },
		{ "32000", "stopped" },
		{ "32000", "3 connected" },
		{ "33900", "decoder closes" },
		{ "34000", "ended at 34000" },
		{ "45000", "continues" },
		{ "skip 2", "2 ended at 45000" },
		{ "track 3", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "29000", "decoder closes" },
		{ "29000", "burst 20" },
		{ "30000", "ended at 30000" },
		{ "30000", "2 ended at 30000" },
		{ "30000", "3 ended at 30000" },
		{ "31500", "3 lost" },
		{ "32000", "stopped" },
		{ "32000", "3 connected" },
		{ "33900", "decoder closes" },
		{ "34000", "ended at 34000" },
		{ "44000", "control ends" },
		{ NULL, NULL }
	};

	use_bursts_();
	use_streams_(3);
	use_pick_("abc", 700);
	run_through_(steps);
	expect_part_("45000 > continues\n45000 3 encode " PREFIX "b\n"
	    "45000 log 6: running command: 3 encoder\n"
	    "45000 3 encoder input ends\n45000 pick\n"
	    "45700" CUT("second") "45700 2 < skip\n");
	ck_assert_int_eq(count_(" pick\n"), 3);

	picks = "abc";
	raw_burst = 60;
	run_through_(ends);
	expect_part_("34000 > ended at 34000\n44000 > control ends\n");
	ck_assert_int_eq(count_(" pick\n"), 2);
}
END_TEST

START_TEST(test_intake_streams_join)
{
	const struct script_step	lost[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		TOLD,
		{ "33050", "2 stuck" },
		{ "43300", "2 ended at 33000" },
		{ "44000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		TOLD,
		{ "33000", "lost" },
		{ "35200", "connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, lost);
	expect_part_("\n35200 > 2 connected\n"
	    JOINS2(35200, "   2/4   ", "b", "2.2", 35000));
	ck_assert_int_eq(count_(" 2 < track "), 3);
	run_steps_(60, late);
	expect_part_("\n41100" LATE("second"));
	expect_part_("\n43300 > 2 ended at 33000\n"
	    JOINS2(43300, "   2/4   ", "b", "2.2", 43000));
	run_steps_(60, first);
	expect_part_("\n35200 log 4: stream: " CFG_DEFAULT
	    ": up after 2.2 seconds\n"
	    STARTS(35200, "", "   2/4   ", "b", 35000));
}
END_TEST

/* As with MP3 at 8 kHz: a step lasts 0.6 s, and the rate is slightly off. */
START_TEST(test_intake_streams_join_where)
{
	const long			at = 29000 + 80 * _i;
	char				when[16], expected[128];
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "15000", "decoder closes" },
		{ "15000", "burst 200" },
		{ "15100", "ended at 15192" },
		{ "15100", "2 ended at 15192" },
		{ "20000", "2 lost" },
		{ when, "2 connected" },
		{ "46000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	(void)snprintf(when, sizeof(when), "%ld", 15192 + at);
	run_steps_(24, steps);
	(void)snprintf(expected, sizeof(expected), "%s 2 < track [   2/4   ] "
	    PREFIX "b e at %ld\n", when, 15192 + at / 633 * 633);
	expect_part_(expected);
}
END_TEST

START_TEST(test_intake_streams_join_pause)
{
	const struct script_step	steps[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "36000", "2 lost" },
		{ "36500", "2 connected" },
		{ "43500", "2 lost" },
		{ "52000", "2 connected" },
		{ "52500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	next[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "36000", "2 lost" },
		{ "36500", "2 connected" },
		{ "37000", "ended at 37000" },
		{ "37500", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, steps);
	expect_part_("\n43200" BACK("7.2"));
	expect_part_("\n52000" BACK("8.5"));
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 4);
	run_steps_(60, next);
	expect_part_("\n37000" BACK("1.0"));
	expect_part_(STARTS(37000, "2 ", "   3/4   ", "c", 37000));
}
END_TEST

START_TEST(test_intake_streams_join_unknown)
{
	const struct script_step	unknown[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "2 lost" },
		{ "2000", "2 connected" },
		{ "9000", "ended at 9000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	never[] = {
		{ "0", "connected" },
		{ "10000", "2 connected" },
		{ "11000", "ended at 11000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, unknown);
	expect_part_("\n2000 > 2 connected\n2000" WAITS UNKNOWN);
	ck_assert_int_eq(count_(WAITS), 1);
	expect_part_("\n9000" BACK("8.0"));
	run_steps_(60, never);
	expect_part_("\n8000" MISSING("second"));
	expect_part_("\n10000" WAITS UNKNOWN);
	expect_part_("\n11000" BACK("3.0"));
}
END_TEST

START_TEST(test_intake_streams_join_reach)
{
	const struct script_step	within[] = {
		TOLD,
		{ "80000", "2 lost" },
		{ "90000", "2 connected" },
		{ "90500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	beyond[] = {
		TOLD,
		{ "80000", "2 lost" },
		{ "90001", "2 connected" },
		{ "90500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	meanwhile[] = {
		TOLD,
		{ "80000", "2 lost" },
		{ "89000", "stopped" },
		{ "89900", "2 connected" },
		{ "91000", "continues" },
		{ "91500", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, within);
	expect_part_("\n90000" BACK("10.0"));
	expect_nowhere_(WAITS);
	run_steps_(60, beyond);
	expect_part_("\n90001 > 2 connected\n90001" WAITS "this one has played"
	    " for more than twice as long as any before\n");
	expect_nowhere_("2 encode " PREFIX "b\n90001");
	run_steps_(60, meanwhile);
	expect_part_(FED2(91000));
	expect_part_("\n91000" WAITS "this one has played for more");
	expect_nowhere_(" log 4: stream: second: back");
	expect_nowhere_("encoder exited");
}
END_TEST

START_TEST(test_intake_streams_join_other_rates)
{
	const struct script_step	mixed[] = {
		TOLD,
		{ "29000", "burst 60" },
		{ "40000", "short" },
		{ "49000", "decoder closes" },
		{ "50000", "ended at 50000" },
		{ "50000", "2 ended at 50000" },
		{ "51000", "2 lost" },
		{ "52000", "2 connected" },
		{ "52500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	most[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "50", "decoder closes" },
		{ "50", "burst 200" },
		{ "105", "ended at 105" },
		{ "105", "2 ended at 105" },
		{ "110", "2 lost" },
		{ "120", "2 connected" },
		{ "200", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	video[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "50", "decoder closes" },
		{ "50", "burst 200" },
		{ "104", "ended at 104" },
		{ "104", "2 ended at 104" },
		{ "110", "2 lost" },
		{ "120", "2 connected" },
		{ "200", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, mixed);
	expect_part_("\n52000" WAITS "tracks have different byte rates\n");
	run_steps_(64, most);
	expect_part_(RATE(105, "6144000", "0.1"));
	expect_part_("\n120" BACK("0.0"));
	run_steps_(64, video);
	expect_part_("\n120" WAITS "this one has more data than any audio\n");
	expect_nowhere_(" log 4: stream: second: back");
}
END_TEST

START_TEST(test_intake_streams_join_fails)
{
	const struct script_step	encoder[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "33000", "2 encoder fails" },
		{ "35200", "2 connected" },
		{ "50000", "2 encoder works" },
		{ "59000", "decoder closes" },
		{ "60000", "ended at 60000" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	pipe_fails[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "50000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	crashes[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "35500", "2 encoder closes" },
		{ "35600", "2 ended at 35600" },
		{ "50000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	had_all[] = {
		TOLD,
		{ "29000", "burst 40" },
		{ "35000", "decoder closes" },
		{ "41000", "2 lost" },
		{ "42000", "2 encoder stops" },
		{ "43000", "2 connected" },
		{ "43500", "2 encoder closes" },
		{ "43500", "2 encoder reads" },
		{ "44000", "2 ended at 44000" },
		{ "44500", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, encoder);
	expect_part_("\n35200 2 encode " PREFIX "b\n35200" WAITS
	    "its encoder has failed\n");
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 2);
	ck_assert_int_eq(count_(WAITS), 1);
	expect_part_("\n60000" BACK("27.0"));

	intake_libc.pipe = pipe_some_;
	num_pipes = 4;
	run_steps_(60, pipe_fails);
	intake_libc.pipe = saved_libc.pipe;
	expect_part_("\n35200 > 2 connected\n35200 log 3: pipe: ");
	expect_part_(WAITS "its encoder has failed\n");
	ck_assert_int_eq(count_(" log 3: "), 1);

	run_steps_(60, crashes);
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 2);
	expect_nowhere_(WAITS);
	run_steps_(60, had_all);
	expect_part_("\n43000" BACK("2.0"));
	expect_part_("\n44000 log 4: encoder exited with code 0 before the end"
	    " of " PREFIX "b.raw: 2 encoder\n");
}
END_TEST

START_TEST(test_intake_streams_join_dropped)
{
	const struct script_step	skipped[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "35200", "2 connected" },
		{ "36000", "USR1" },
		{ "skip", "ended at 36100" },
		{ "38000", "continues" },
		{ "track 2", "nothing" },
		{ "39000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	control_ends[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "35200", "2 connected" },
		{ "36000", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	too_late[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "36000", "USR1" },
		{ "36200", "2 connected" },
		{ "36400", "ended at 36100" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	lost_again[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "35200", "2 connected" },
		{ "36000", "2 lost" },
		{ "37000", "continues" },
		{ "38000", "2 connected" },
		{ "44000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, skipped);
	expect_part_("\n38000 > continues\n38000 2 encode " PREFIX "b\n");
	expect_part_(FED2(38000));
	expect_part_(STARTS(38000, "", "   3/4   ", "c", 36100));
	expect_part_(STARTS(38000, "2 ", "   3/4   ", "c", 36100));
	ck_assert_int_eq(count_(" 2 < track "), 3);
	ck_assert_int_eq(count_("up after"), 1);
	run_steps_(60, control_ends);
	ck_assert_int_eq(count_(" 2 < track "), 2);
	run_steps_(60, too_late);
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 1);
	expect_part_("\n36400" BACK("3.4"));
	run_steps_(60, lost_again);
	expect_part_("\n43200" BACK("10.2"));
}
END_TEST

START_TEST(test_intake_streams_join_gone)
{
	const struct script_step	steps[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "decoder writes" },
		{ "38000", "2 hang-up" },
		{ "38100", "decoder writes" },
		{ "60000", "ended at 60000" },
		{ "track", "ended at 61000" },
		{ "track", "ended at 62000" },
		{ NULL, NULL }
	};

	use_steps_of_("cf");
	run_steps_(60, steps);
	expect_part_("\n34000 > decoder writes\n38000 > 2 hang-up\n"
	    "38100 > decoder writes\n38100 nobody reads from the decoder\n");
	ck_assert_int_eq(count_("decode " PREFIX), 2);
	ck_assert_int_eq(count_(" < track "), 2 + 4);
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

START_TEST(test_intake_streams_join_query)
{
	const struct script_step	runs[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35000", "slow" },
		{ "35000", "USR2" },
		{ "36000", "2 connected" },
		{ "update 2", "nothing" },
		{ "41000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	waits[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "36000", "2 connected" },
		{ "36500", "USR2" },
		{ "37000", "continues" },
		{ "update 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	control_ends[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "36000", "2 connected" },
		{ "36500", "USR2" },
		{ "37000", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	newest[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35000", "USR2" },
		{ "36000", "2 connected" },
		{ "36500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	ends[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "36000", "2 connected" },
		{ "36500", "USR2" },
		{ "36600", "ended at 36700" },
		{ "37000", "continues" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	use_queries_(NULL, 0);
	run_steps_(60, runs);
	expect_part_("\n36000 log 4: stream: second: up after 3.0 seconds\n"
	    "36000 2 < track [   2/4   ] T2 e at 36000\n");
	expect_part_("\n40000 2 < update T3\n");
	query_ms = 0;
	run_steps_(60, waits);
	expect_part_("\n37000 2 < track [   2/4   ] T2 e at 37000\n");
	expect_part_("\n37000 2 < update T3\n");
	run_steps_(60, control_ends);
	ck_assert_int_eq(count_(" query\n"), 2);
	run_steps_(60, newest);
	expect_part_("\n35000 < update T3\n");
	expect_part_("\n36000 2 < track [   2/4   ] T3 e at 36000\n");
	run_steps_(60, ends);
	expect_part_("\n37000 2 < track [   3/4   ] T3 e at 36700\n");
}
END_TEST

START_TEST(test_intake_streams_join_rest)
{
	const struct script_step	enough[] = {
		TOLD,
		{ "29000", "burst 40" },
		{ "35000", "decoder closes" },
		{ "36000", "2 lost" },
		{ "48900", "2 connected" },
		{ "49500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	too_little[] = {
		TOLD,
		{ "29000", "burst 40" },
		{ "35000", "decoder closes" },
		{ "36000", "2 lost" },
		{ "49000", "2 connected" },
		{ "49500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	unread[] = {
		TOLD,
		{ "31000", "encoder closes" },
		{ "31000", "2 encoder closes" },
		{ "33000", "2 lost" },
		{ "35000", "2 connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, enough);
	expect_part_("\n48900" BACK("12.9"));
	run_steps_(60, too_little);
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 1);
	expect_nowhere_(WAITS);
	run_steps_(60, unread);
	ck_assert_int_eq(count_("2 encode " PREFIX "b\n"), 1);
	expect_part_("\n35000" WAITS "no decoder is running\n");
}
END_TEST

START_TEST(test_intake_streams_join_alone)
{
	const struct script_step	lost[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		TOLD,
		{ "33050", "2 stuck" },
		{ "43300", "2 ended at 33000" },
		{ "44000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	start[] = {
		TOLD,
		{ "59000", "2 lost" },
		{ "59000", "decoder closes" },
		{ "60000", "ended at 60000" },
		{ "63000", "2 connected" },
		{ "64000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	both[] = {
		{ "0", "3 connected" },
		TOLD,
		{ "30000", "3 ended at 30000" },
		{ "33000", "2 lost" },
		{ "33000", "3 lost" },
		{ "35200", "2 connected" },
		{ "38200", "3 connected" },
		{ "39000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_of_("cf");
	run_steps_(60, lost);
	expect_part_("\n35200 > 2 connected\n"
	    JOINS2(35200, "   2/4   ", "b", "2.2", 35000));
	run_steps_(60, late);
	expect_part_("\n43300 > 2 ended at 33000\n"
	    JOINS2(43300, "   2/4   ", "b", "2.2", 43000));
	run_steps_(60, start);
	expect_part_("\n60000 decode " PREFIX "c\n");
	expect_part_("\n63000 > 2 connected\n"
	    JOINS2(63000, "   3/4   ", "c", "4.0", 63000));
	expect_nowhere_(WAITS);

	use_steps_of_("cff");
	run_steps_(60, both);
	expect_part_("\n35200 > 2 connected\n"
	    JOINS2(35200, "   2/4   ", "b", "2.2", 35000));
	expect_part_("\n38200 log 4: stream: third: up after 5.2 seconds\n");
	ck_assert_int_eq(count_("decode "), 2);
}
END_TEST

START_TEST(test_intake_streams_join_alone_first)
{
	const struct script_step	steps[] = {
		TOLD,
		{ "33000", "lost" },
		{ "35200", "connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_of_("fc");
	run_steps_(60, steps);
	expect_part_("\n35200 log 4: stream: " CFG_DEFAULT
	    ": up after 2.2 seconds\n"
	    STARTS(35200, "", "   2/4   ", "b", 35000));
}
END_TEST

START_TEST(test_intake_streams_join_alone_not)
{
	const struct script_step	too_long[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "89900", "decoder writes" },
		{ "90200", "decoder writes" },
		{ "91000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	crashes[] = {
		TOLD,
		{ "33000", "2 encoder closes" },
		{ "34000", "decoder writes" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	fails[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "33000", "2 encoder fails" },
		{ "34000", "decoder writes" },
		{ "35200", "2 connected" },
		{ "35300", "decoder writes" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_of_("cf");
	run_steps_(60, too_long);
	expect_part_("\n89900 > decoder writes\n90200 > decoder writes\n"
	    "90200 nobody reads from the decoder\n");
	run_steps_(60, crashes);
	expect_part_("\n34000 > decoder writes\n34000 nobody reads from the"
	    " decoder\n");
	run_steps_(60, fails);
	expect_part_("\n34000 > decoder writes\n35200 > 2 connected\n");
	expect_part_("\n35200" WAITS "its encoder has failed\n35300 > decoder"
	    " writes\n35300 nobody reads from the decoder\n");
}
END_TEST

START_TEST(test_intake_streams_join_ends)
{
	const struct script_step	both[] = {
		TOLD,
		{ "29000", "burst 100" },
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "79000", "decoder closes" },
		{ "80000", "2 ended at 79900" },
		{ "80000", "ended at 80200" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	alone[] = {
		TOLD,
		{ "29000", "burst 100" },
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "36000", "lost" },
		{ "79000", "decoder closes" },
		{ "80000", "2 ended at 79900" },
		{ "track 2", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	two[] = {
		{ "0", "3 connected" },
		TOLD,
		{ "29000", "burst 100" },
		{ "30000", "3 ended at 30000" },
		{ "33000", "2 lost" },
		{ "33000", "3 lost" },
		{ "35200", "2 connected" },
		{ "35200", "3 connected" },
		{ "36000", "lost" },
		{ "79000", "decoder closes" },
		{ "80000", "3 ended at 80100" },
		{ "80000", "2 ended at 79900" },
		{ "track 3", "3 hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, both);
	expect_part_("\n80000 2 < track [   3/4   ] " PREFIX
	    "c e at 80200\n");
	ck_assert_int_eq(count_("decoder output: "), 2);
	run_steps_(60, alone);
	expect_part_("\n80000 2 < track [   3/4   ] " PREFIX
	    "c e at 79900\n");
	ck_assert_int_eq(count_("decoder output: "), 1);
	use_streams_(3);
	run_steps_(60, two);
	expect_part_("\n80000 2 < track [   3/4   ] " PREFIX
	    "c e at 79900\n");
	ck_assert_int_eq(count_("decoder output: "), 1);
}
END_TEST

START_TEST(test_intake_streams_join_next_track)
{
	const struct script_step	fails[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "33000", "2 encoder fails" },
		{ "35200", "2 connected" },
		{ "50000", "2 encoder works" },
		{ "60000", "ended at 60000" },
		{ "61000", "2 lost" },
		{ "62000", "2 connected" },
		{ "63000", "2 lost" },
		{ "63000", "2 encoder fails" },
		{ "71000", "2 connected" },
		{ "71500", "2 encoder works" },
		{ "71500", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	whole[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "35200", "2 connected" },
		{ "40000", "burst 100" },
		{ "40000", "ended at 40000" },
		{ "40000", "2 ended at 40000" },
		{ "45000", "lost" },
		{ "89000", "decoder closes" },
		{ "90100", "2 ended at 90100" },
		{ "track 2", "2 hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, fails);
	expect_part_("\n35200" WAITS "its encoder has failed\n");
	expect_part_("\n62000" BACK("1.0"));
	expect_part_("\n71000" WAITS "its encoder has failed\n");
	run_steps_(60, whole);
	expect_part_(RATE(90100, "20120", "50.1"));
}
END_TEST

START_TEST(test_intake_streams_join_tags)
{
	const struct script_step	waits[] = {
		TOLD,
		{ "33000", "2 lost" },
		{ "34000", "stopped" },
		{ "36000", "2 connected" },
		{ "36500", "ended at 36500" },
		{ "38000", "continues" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	run_steps_(60, waits);
	ck_assert_int_eq(num_tags, 3);
	expect_part_("\n38000 2 encode ");
	expect_part_("\n" UNTAGGED(38000, "c"));
}
END_TEST

START_TEST(test_intake_streams_join_both)
{
	const struct script_step	steps[] = {
		{ "0", "3 connected" },
		TOLD,
		{ "30000", "3 ended at 30000" },
		{ "33000", "2 lost" },
		{ "33000", "3 lost" },
		{ "35200", "3 connected" },
		{ "35200", "2 connected" },
		{ "36000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	stopped[] = {
		{ "0", "3 connected" },
		TOLD,
		{ "30000", "3 ended at 30000" },
		{ "33000", "2 lost" },
		{ "33000", "3 lost" },
		{ "34000", "stopped" },
		{ "35200", "3 connected" },
		{ "35300", "2 connected" },
		{ "38000", "continues" },
		{ "39000", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	use_streams_(3);
	run_steps_(60, steps);
	expect_part_("\n35200" BACK("2.2"));
	expect_part_("\n35200 log 4: stream: third: up after 2.2 seconds");
	expect_part_(STARTS(35200, "2 ", "   2/4   ", "b", 35000));
	expect_part_(STARTS(35200, "3 ", "   2/4   ", "b", 35000));
	run_steps_(60, stopped);
	expect_part_(STARTS(38000, "2 ", "   2/4   ", "b", 38000));
	expect_part_(STARTS(38000, "3 ", "   2/4   ", "b", 38000));
}
END_TEST

START_TEST(test_intake_streams_join_at_start)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "continues" },
		{ "28000", "2 lost" },
		{ "29000", "decoder closes" },
		{ "29000", "burst 200" },
		{ "30000", "ended at 30000" },
		{ "31000", "2 connected" },
		{ "32000", "continues" },
		{ "track 2", "hang-up" },
		{ NULL, NULL }
	};

	use_steps_();
	stops_after = STREAMER_DECODER;
	run_steps_(60, steps);
	expect_part_("\n32000 < track [   2/4   ] " PREFIX "b e at 30000\n");
	expect_part_("\n32000 2 < track [   2/4   ] " PREFIX
	    "b e at 31999\n");
}
END_TEST

static void
use_stdin_decoder_(void)
{
	cfg_decoder_list_t	decoders = cfg_get_decoders();

	ck_assert_int_eq(cfg_decoder_set_program(cfg_decoder_list_get(decoders,
	    "live"), decoders, "cat", NULL), 0);
}

static void
use_live_(const char *kinds)
{
	size_t	i;

	use_stdin_decoder_();
	use_("stdin", "ignored", "no");
	use_kinds_(kinds);
	is_live = is_lasting = 1;
	for (i = 0; i < NUM_PROGRAMS; i++)
		codec_ms[i] = -1;
}

#define LISTENS 	DECODE(0, "-") "0 log 5: streaming: standard input\n"
#define ENCODE_LIVE(ms, mark, title) \
			#ms " " mark "encode " title "\n" #ms " log 6: running" \
			    " command: " mark "encoder\n"
#define TOO_EARLY	" before the end of standard input: decoder\n"

#define BEHIND(name)	" log 4: stream: " name ": too far behind the input\n"

START_TEST(test_intake_live)
{
	const struct script_step	one[] = {
		{ "500", "connected" },
		{ "1000", "decoder writes" },
		{ "2000", "input ends" },
		{ "2000", "decoder ends" },
		{ "2050", "encoder ends" },
		{ "2100", "ended empty" },
		{ NULL, NULL }
	};
	const struct script_step	two[] = {
		{ "0", "connected" },
		{ "9000", "2 connected" },
		{ "10000", "input ends" },
		{ "10000", "decoder ends" },
		{ "10000", "encoder ends" },
		{ "10000", "2 encoder ends" },
		{ "10100", "2 ended empty" },
		{ "12000", "ended empty" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		{ "0", "not connected" },
		{ "1000", "decoder writes" },
		{ "5000", "connected" },
		{ "track", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	never_connected[] = {
		{ "1000", "decoder writes" },
		{ "20000", "decoder writes" },
		{ "30000", "input ends" },
		{ "30000", "decoder ends" },
		{ NULL, NULL }
	};

	use_live_("f");
	expect_(one, 0, LISTENS "500 > connected\n"
	    ENCODE_LIVE(500, "", "-") "500 encoder gets a\n"
	    "500 < live - e\n1000 > decoder writes\n1000 encoder gets a\n"
	    "2000 > input ends\n2000 > decoder ends\n"
	    "2000 encoder input ends\n2050 > encoder ends\n"
	    "2100 > ended empty\n");
	ck_assert_int_eq(finished_status, 0);

	expect_(late, 0, "0 > not connected\n" LISTENS "1000 > decoder writes\n"
	    "5000 > connected\n" ENCODE_LIVE(5000, "", "-") UP(5000, "5.0")
	    "5000 encoder gets aa\n5000 < live - e\n5000 > hang-up\n"
	    "5000 encoder input ends\n");

	expect_(never_connected, 0, LISTENS "1000 > decoder writes\n"
	    "20000 > decoder writes\n30000 > input ends\n"
	    "30000 > decoder ends\n");
	ck_assert_int_eq(finished_status, 0);

	use_live_("ff");
	hides_raw_audio = 1;
	expect_(two, 0, START LISTENS ENCODE_LIVE(0, "", "-") "0 < live - e\n9000 > 2 connected\n"
	    ENCODE_LIVE(9000, "2 ", "-") "9000 2 < live - e\n"
	    "10000 > input ends\n10000 > decoder ends\n"
	    "10000 > encoder ends\n10000 > 2 encoder ends\n"
	    "10000 encoder input ends\n10000 2 encoder input ends\n"
	    "10100 > 2 ended empty\n12000 > ended empty\n");
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

START_TEST(test_intake_stdin_copied)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "track", "ended" },
		{ NULL, NULL }
	};

	use_stdin_decoder_();
	use_("stdin", "ignored", "no");
	expect_(steps, 0, START "0 log 5: streaming: standard input\n"
	    "0 < track [] - s\n0 > ended\n");
}
END_TEST

START_TEST(test_intake_live_returns)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 lost" },
		{ "5200", "2 connected" },
		{ "6000", "2 lost" },
		{ "6500", "2 connected" },
		{ "41000", "lost" },
		{ "41000", "2 lost" },
		{ "42000", "decoder writes" },
		{ "50000", "connected" },
		{ "50500", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("ff");
	hides_raw_audio = 1;
	relay_libc.read = read_step_;
	relay_libc.write = write_much_;
	run_steps_(60, steps);
	expect_part_("\n5200 > 2 connected\n" ENCODE_LIVE(5200, "2 ", "-")
	    "5200" BACK("2.2") "5200 2 < live - e\n");
	expect_part_("\n13200" BACK("7.2"));
	expect_part_("\n41000 2 encoder input ends\n42000 > decoder writes\n"
	    "50000 > connected\n");
	expect_part_("\n50000 log 4: stream: " CFG_DEFAULT
	    ": up after 9.0 seconds\n50000 < live - e\n");
	ck_assert_int_eq(count_("up after"), 3);
	/* The first 4 KiB, and the last step. */
	ck_assert_int_eq(streams[0].num_read, 2);
}
END_TEST

START_TEST(test_intake_live_stuck)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "3050", "stuck" },
		{ "15000", "decoder writes" },
		{ "16000", "ended empty" },
		{ "17000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	next_to_waiting[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 lost" },
		{ "3000", "2 connected" },
		{ "3500", "2 lost" },
		{ "4000", "2 connected" },
		{ "4050", "stuck" },
		{ "9000", "2 lost" },
		{ "9500", "2 connected" },
		{ "18000", "2 stuck" },
		{ "26500", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("f");
	hides_raw_audio = 1;
	run_through_(steps);
	expect_part_("\n11100" BEHIND(CFG_DEFAULT) "11100 encoder input ends\n"
	    "11100 < skip\n15000 > decoder writes\n16000 > ended empty\n"
	    ENCODE_LIVE(16000, "", "-") "16000 log 4: stream: " CFG_DEFAULT
	    ": up after 4.9 seconds\n16000 < live - e\n");

	use_live_("ff");
	run_through_(next_to_waiting);
	expect_nowhere_("cutting the rest");
	ck_assert_int_eq(count_("too far behind the input"), 2);
}
END_TEST

START_TEST(test_intake_live_full)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "encoder stops" },
		{ "20", "decoder writes 831" },
		{ "30", "decoder writes 1" },
		{ "40", "decoder writes 1" },
		{ "50", "hang-up" },
		{ NULL, NULL }
	};

	/* 832 steps are less than 8 MiB, and 833 are more. */
	use_live_("ff");
	hides_raw_audio = 1;
	relay_libc.read = read_step_;
	relay_libc.write = write_much_;
	run_through_(steps);
	expect_part_("\n30 > decoder writes 1\n40 > decoder writes 1\n40"
	    BEHIND(CFG_DEFAULT) "40 encoder input ends\n40 < skip\n");
	ck_assert_int_eq(count_("too far behind the input"), 1);
}
END_TEST

#define FAILS2(how)	" log 4: encoder " how " before the end of standard" \
			    " input: 2 encoder\n"
#define NONE_WORKS	" log 3: no encoder works; giving up\n"

START_TEST(test_intake_live_encoder_fails)
{
	const struct script_step	crashes[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "5000", "2 ended empty" },
		{ "5500", "2 encoder ends" },
		{ "6000", "2 encoder ends" },
		{ "6000", "2 ended empty" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	stops_writing[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "5000", "2 ended empty" },
		{ "8000", "2 ended empty" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	not_started[] = {
		{ "0", "2 encoder fails" },
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "20000", "2 encoder works" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	next_to_short[] = {
		{ "0", "2 encoder fails" },
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "10", "runs dry" },
		{ "30000", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("ff");
	hides_raw_audio = 1;
	encoder_status = system("exit 3");
	run_through_(crashes);
	expect_part_("\n5500 > 2 encoder ends\n5500" FAILS2("exited with code 3"));
	expect_part_("\n5500 2 encode -\n");
	expect_part_("\n6000" FAILS2("exited with code 3"));
	expect_part_("\n5500" BACK("0.5"));
	expect_part_("\n13500" BACK("7.5"));
	ck_assert_int_eq(count_(" 2 encode -\n"), 3);
	ck_assert_int_eq(count_(" encode -\n"), 1 + 3);

	encoder_status = system("kill -9 $$");
	run_through_(crashes);
	expect_part_("\n5500" FAILS2("ended by signal 9"));

	run_through_(stops_writing);
	expect_part_("\n7000" FAILS2("stopped writing"));
	expect_part_("\n7000 2 encode -\n");
	expect_part_("\n10000" FAILS2("stopped writing"));
	expect_part_("\n15000 2 encode -\n");
	ck_assert_int_eq(count_("stopped writing"), 2);

	run_through_(not_started);
	expect_nowhere_("waiting for the next track");
	expect_part_("\n0 2 encode -\n");
	expect_part_("\n100 2 encode -\n");
	expect_part_("\n8100 2 encode -\n");
	expect_part_("\n16100 2 encode -\n");
	expect_part_("\n24100" BACK("24.0"));
	ck_assert_int_eq(count_(" 2 encode -\n"), 5);

	run_through_(next_to_short);
	expect_nowhere_(" log 4: stream: " CFG_DEFAULT);
	expect_nowhere_(" < skip");
}
END_TEST

START_TEST(test_intake_live_no_encoder_works)
{
	const struct script_step	never[] = {
		{ "0", "encoder fails" },
		{ "0", "connected" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	after_a_while[] = {
		{ "0", "connected" },
		{ "50000", "encoder fails" },
		{ "50000", "encoder ends" },
		{ "50000", "ended empty" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	in_time[] = {
		{ "0", "encoder fails" },
		{ "0", "connected" },
		{ "8000", "encoder works" },
		{ "20000", "stuck" },
		{ "40000", "ended, played" },
		{ "41000", "encoder ends" },
		{ "41000", "ended empty" },
		{ "45000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	then_away[] = {
		{ "0", "connected" },
		{ "5000", "encoder ends" },
		{ "5000", "ended empty" },
		{ "track", "lost" },
		{ "60000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	at_once[] = {
		{ "0", "connected" },
		{ "track", "encoder ends" },
		{ "0", "ended empty" },
		{ "track", "encoder ends" },
		{ "0", "ended empty" },
		{ "track", "encoder ends" },
		{ "0", "ended empty" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("f");
	hides_raw_audio = 1;
	ck_assert_int_eq(run_(never), GAVE_UP);
	expect_part_("\n10100" NONE_WORKS GOODBYE(10100));
	ck_assert_int_eq(count_(" encode -\n"), 3);
	refuses = -1;
	ck_assert_int_eq(run_(after_a_while), GAVE_UP);
	expect_part_("\n60000" NONE_WORKS GOODBYE(60000));
	refuses = -1;
	ck_assert_int_eq(run_(at_once), GAVE_UP);
	expect_part_("\n10000" NONE_WORKS GOODBYE(10000));
	refuses = -1;
	run_through_(in_time);
	expect_nowhere_(NONE_WORKS);
	run_through_(then_away);
	expect_nowhere_(NONE_WORKS);
}
END_TEST

START_TEST(test_intake_live_encoders_write_nothing)
{
	const struct script_step	one[] = {
		{ "0", "connected" },
		{ "3000", "encoder ends" },
		{ "3000", "ended empty" },
		{ "6000", "encoder ends" },
		{ "6000", "ended empty" },
		{ "14000", "encoder ends" },
		{ "14000", "ended empty" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	last_one_runs[] = {
		{ "0", "connected" },
		{ "3000", "encoder ends" },
		{ "3000", "ended empty" },
		{ "6000", "encoder ends" },
		{ "6000", "ended empty" },
		{ "60000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	last_one_starts_late[] = {
		{ "0", "connected" },
		{ "3000", "encoder ends" },
		{ "3000", "ended empty" },
		{ "6000", "encoder ends" },
		{ "6000", "ended empty" },
		{ "11050", "stopped" },
		{ "16000", "continues" },
		{ "60000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	one_has_played[] = {
		{ "0", "connected" },
		{ "3000", "encoder ends" },
		{ "3000", "ended empty" },
		{ "6000", "encoder ends" },
		{ "6000", "ended empty" },
		{ "13000", "encoder ends" },
		{ "13000", "ended, played" },
		{ "18000", "encoder ends" },
		{ "18000", "ended empty" },
		{ "22000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	two[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "encoder ends" },
		{ "3000", "ended empty" },
		{ "4000", "2 encoder ends" },
		{ "4000", "2 ended empty" },
		{ "6000", "encoder ends" },
		{ "6000", "ended empty" },
		{ "7000", "2 encoder ends" },
		{ "7000", "2 ended empty" },
		{ "14000", "encoder ends" },
		{ "14000", "ended empty" },
		{ "15000", "2 encoder ends" },
		{ "15000", "2 ended empty" },
		{ "end 2", "hang-up" },
		{ "0", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	other_plays[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 encoder ends" },
		{ "3000", "2 ended empty" },
		{ "6000", "2 encoder ends" },
		{ "6000", "2 ended empty" },
		{ "14000", "2 encoder ends" },
		{ "14000", "2 ended empty" },
		{ "30000", "hang-up" },
		{ "30000", "2 hang-up" },
		{ NULL, NULL }
	};

	use_live_("f");
	hides_raw_audio = 1;
	encoder_status = system("exit 3");
	ck_assert_int_eq(run_(one), GAVE_UP);
	expect_part_("\n14000" NONE_WORKS "14000 encoder input ends\n"
	    GOODBYE(14000));
	ck_assert_int_eq(count_("encoder exited with code 3"), 3);
	ck_assert_int_eq(count_(NONE_WORKS), 1);
	run_through_(last_one_runs);
	expect_nowhere_(NONE_WORKS);
	run_through_(last_one_starts_late);
	expect_part_("\n16000 > continues\n16000 encode -\n");
	expect_nowhere_(NONE_WORKS);
	run_through_(one_has_played);
	expect_nowhere_(NONE_WORKS);

	use_live_("ff");
	ck_assert_int_eq(run_(two), GAVE_UP);
	expect_part_("\n15000" NONE_WORKS "15000 2 encoder input ends\n"
	    "15000 < end\n15000 2 < end\n");
	ck_assert_int_eq(count_(NONE_WORKS), 1);
	run_through_(other_plays);
	expect_nowhere_(NONE_WORKS);
}
END_TEST

START_TEST(test_intake_live_fails_then_full)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "encoder ends" },
		{ "1000", "ended empty" },
		{ "5000", "encoder ends" },
		{ "5000", "ended empty" },
		{ "10000", "encoder stops" },
		{ "10000", "decoder writes 831" },
		{ "10100", "decoder writes 1" },
		{ "10200", "decoder writes 1" },
		{ "12000", "ended empty" },
		{ "12000", "encoder reads" },
		{ "20000", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("f");
	hides_raw_audio = 1;
	relay_libc.read = read_step_;
	relay_libc.write = write_much_;
	run_through_(steps);
	ck_assert_int_eq(count_("too far behind the input"), 1);
	expect_nowhere_(NONE_WORKS);
}
END_TEST

START_TEST(test_intake_live_no_encoder_works_for_two)
{
	const struct script_step	apart[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "encoder ends" },
		{ "1000", "ended empty" },
		{ "1000", "encoder fails" },
		{ "6000", "2 ended empty" },
		{ "end 2", "hang-up" },
		{ "0", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	other_away[] = {
		{ "0", "encoder fails" },
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 lost" },
		{ "60000", "hang-up" },
		{ "60000", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	other_gone[] = {
		{ "0", "encoder fails" },
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 lost" },
		{ "60000", "2 hang-up" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("ff");
	hides_raw_audio = 1;
	intake_libc.pipe = pipe_some_;
	num_pipes = 2;
	ck_assert_int_eq(run_(apart), GAVE_UP);
	expect_part_("\n1000 log 3: pipe: ");
	expect_part_("\n9000 log 3: pipe: ");
	expect_part_("\n16000" NONE_WORKS "16000 < end\n16000 2 < end\n");
	intake_libc.pipe = saved_libc.pipe;
	run_through_(other_away);
	expect_nowhere_(NONE_WORKS);
	refuses = -1;
	ck_assert_int_eq(run_(other_gone), GAVE_UP);
	expect_part_("\n60000 > 2 hang-up\n60000" NONE_WORKS "60000 < end\n");
}
END_TEST

START_TEST(test_intake_live_gone)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "3000", "2 lost" },
		{ "8000", "2 hang-up" },
		{ "9000", "decoder writes" },
		{ "60000", "input ends" },
		{ "60000", "decoder ends" },
		{ "60000", "encoder ends" },
		{ "60100", "ended empty" },
		{ NULL, NULL }
	};

	use_live_("ff");
	run_through_(steps);
	expect_part_("\n8000 > 2 hang-up\n9000 > decoder writes\n"
	    "9000 encoder gets a\n");
	ck_assert_int_eq(count_(" 2 encode -\n"), 1);
	ck_assert_int_eq(finished_status, 0);
}
END_TEST

START_TEST(test_intake_live_ends_too_early)
{
	const struct script_step	goes_on[] = {
		{ "0", "connected" },
		{ "1000", "input" },
		{ "1000", "decoder ends" },
		{ "1000", "encoder ends" },
		{ "1200", "ended empty" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	is_silent_then[] = {
		{ "1000", "decoder ends" },
		{ "2900", "input" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	never_ends[] = {
		{ "1000", "decoder ends" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	still_runs[] = {
		{ "1000", "decoder closes" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	in_time[] = {
		{ "1000", "decoder ends" },
		{ "2900", "input ends" },
		{ NULL, NULL }
	};
	char				expected[1024];

	use_live_("f");
	hides_raw_audio = 1;
	expect_(goes_on, GAVE_UP, START LISTENS ENCODE_LIVE(0, "", "-")
	    "0 < live - e\n1000 > input\n1000 > decoder ends\n"
	    "1000 > encoder ends\n1000 encoder input ends\n"
	    "1200 > ended empty\n1200 log 3: decoder exited with code 0"
	    TOO_EARLY GOODBYE(1200));

	decoder_status = system("exit 3");
	expect_(is_silent_then, GAVE_UP, LISTENS "1000 > decoder ends\n"
	    "2900 > input\n2900 log 3: decoder exited with code 3" TOO_EARLY
	    GOODBYE(2900));
	decoder_status = system("kill -9 $$");
	expect_(never_ends, GAVE_UP, LISTENS "1000 > decoder ends\n"
	    "3000 log 3: decoder ended by signal 9" TOO_EARLY GOODBYE(3000));
	expect_(still_runs, GAVE_UP, LISTENS "1000 > decoder closes\n3000"
	    LET_GO("decoder") "5000 log 3: decoder stopped writing" TOO_EARLY
	    GOODBYE(5000));
	poll_error = EINTR;
	num_stdin_errors = 1;
	expect_(in_time, 0, LISTENS "1000 > decoder ends\n"
	    "2900 > input ends\n");
	ck_assert_int_eq(num_stdin_errors, 0);
	ck_assert_int_eq(finished_status, 0);

	poll_error = EINVAL;
	num_stdin_errors = 1;
	(void)snprintf(expected, sizeof(expected), LISTENS
	    "1000 > decoder ends\n1000 log 3: poll: %s\n"
	    "1000 log 3: decoder ended by signal 9" TOO_EARLY GOODBYE(1000),
	    strerror(EMFILE));
	expect_(never_ends, GAVE_UP, expected);
}
END_TEST

START_TEST(test_intake_live_fails)
{
	const struct script_step	refused[] = {
		{ "0", "connected" },
		{ "end", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	worker_ends[] = {
		{ "0", "stopped" },
		{ "500", "worker ends" },
		{ NULL, NULL }
	};
	const struct script_step	ends_meanwhile[] = {
		{ "1000", "decoder closes" },
		{ "1500", "worker ends" },
		{ NULL, NULL }
	};
	const struct script_step	no_input[] = {
		{ "0", "hang-up" },
		{ NULL, NULL }
	};
	char				expected[256];

	use_live_("f");
	refuses = STREAMER_DECODER;
	expect_(refused, GAVE_UP, START "0 decode -\n" GOODBYE(0));
	refuses = -1;
	stops_after = STREAMER_DECODER;
	run_through_(worker_ends);
	stops_after = -1;
	expect_(ends_meanwhile, 0, LISTENS "1000 > decoder closes\n"
	    "1500 > worker ends\n");

	loses_stdin = 1;
	(void)snprintf(expected, sizeof(expected),
	    "0 log 3: standard input: %s\n" GOODBYE(0), strerror(EBADF));
	expect_(no_input, GAVE_UP, expected);
}
END_TEST

START_TEST(test_intake_live_metadata)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "500", "decoder writes" },
		{ "3000", "2 connected" },
		{ "4000", "USR2" },
		{ "6000", "2 lost" },
		{ "7000", "2 connected" },
		{ "7500", "input ends" },
		{ "7500", "decoder ends" },
		{ "7500", "encoder ends" },
		{ "7500", "2 encoder ends" },
		{ "7600", "ended empty" },
		{ "7600", "2 ended empty" },
		{ NULL, NULL }
	};
	const struct script_step	hangs[] = {
		{ "0", "connected" },
		{ "500", "decoder writes" },
		{ "2000", "input ends" },
		{ "2000", "decoder ends" },
		{ NULL, NULL }
	};
	const struct script_step	refreshed[] = {
		{ "0", "connected" },
		{ "4500", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("ff");
	use_queries_(NULL, 1000);
	hides_raw_audio = 1;
	expect_(steps, 0, START DECODE(0, "-") "0 query\n"
	    "500 > decoder writes\n1000 log 5: streaming: S1 (stdin)\n"
	    ENCODE_LIVE(1100, "", "[unknown]") "1100 < live T1 e\n"
	    "3000 > 2 connected\n" ENCODE_LIVE(3000, "2 ", "[unknown]")
	    "3000 2 < live T1 e\n4000 > USR2\n"
	    "4000 log 6: running metadata program: meta\n4000 query\n"
	    "5000 < update T2\n5000 2 < update T2\n6000 > 2 lost\n"
	    "6000 2 encoder input ends\n7000 > 2 connected\n"
	    ENCODE_LIVE(7000, "2 ", "[unknown]") "7000" BACK("1.0")
	    "7000 2 < live T2 e\n7500 > input ends\n7500 > decoder ends\n"
	    "7500 > encoder ends\n7500 > 2 encoder ends\n"
	    "7500 encoder input ends\n7500 2 encoder input ends\n"
	    "7600 > ended empty\n"
	    "7600 > 2 ended empty\n");

	use_live_("f");
	query_ms = 60000;
	expect_(hangs, 0, START DECODE(0, "-") "0 query\n"
	    "500 > decoder writes\n2000 > input ends\n"
	    "2000 > decoder ends\n4000" LET_GO("meta"));

	use_queries_("2", 0);
	run_through_(refreshed);
	expect_part_("\n100 < live T1 e\n");
	expect_part_("\n2000 < update T2\n");
	expect_part_("\n4000 < update T3\n");

	failed_query = 1;
	run_through_(refreshed);
	expect_part_("\n0 log 3: meta: exited with error code 3\n"
	    "0 log 5: streaming: standard input\n"
	    ENCODE_LIVE(100, "", "-") "100 < live - e\n");
	expect_part_("\n2000 < update T2\n");
}
END_TEST

START_TEST(test_intake_live_signals)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "1000", "USR1" },
		{ "2000", "HUP" },
		{ "3000", "USR2" },
		{ "4000", "decoder writes" },
		{ "4500", "hang-up" },
		{ NULL, NULL }
	};

	use_live_("f");
	expect_(steps, 0, START LISTENS ENCODE_LIVE(0, "", "-")
	    "0 encoder gets a\n0 < live - e\n1000 > USR1\n1000" NO_TRACK
	    "2000 > HUP\n2000" REREAD "3000 > USR2\n4000 > decoder writes\n"
	    "4000 encoder gets a\n4500 > hang-up\n4500 encoder input ends\n");
}
END_TEST

START_TEST(test_intake_streams_cut_off)
{
	const struct script_step	skip[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "500", "USR1" },
		{ "1000", "continues" },
		{ NULL, NULL }
	};
	const struct script_step	gone[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "500", "worker ends" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("a");
	stops_after = STREAMER_DECODER;
	expect_(skip, 0, START2 UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    "500 > USR1\n500" SKIPPING "1000 > continues\n"
	    "1000 encode " PREFIX "a\n" GETS(1000, "raw") FED(1000)
	    "1000 log 6: running command: encoder\n");
	expect_(gone, 0, START2 UNTAGGED(0, "a") DECODE(0, PREFIX "a")
	    "500 > worker ends\n");
	stops_after = STREAMER_ENCODER;
	expect_(skip, 0, START2 UNTAGGED(0, "a") CODEC(0, PREFIX "a") FED(0)
	    "500 > USR1\n500" SKIPPING "1000 > continues\n"
	    "1000 2 encode " PREFIX "a\n" GETS2(1000, "raw") FED2(1000)
	    "1000 log 6: running command: 2 encoder\n");
	expect_(gone, 0, START2 UNTAGGED(0, "a") CODEC(0, PREFIX "a") FED(0)
	    "500 > worker ends\n");
}
END_TEST

START_TEST(test_intake_streams_usr2)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1000", "USR2" },
		{ "update 2", "2 ended at 1500" },
		{ "1800", "ended at 1600" },
		{ NULL, NULL }
	};

	use_streams_(2);
	use_queries_(NULL, 0);
	write_list_("a");
	expect_(steps, 0, START2 "0 query\n" CODEC(0, "[unknown]") FED(0)
	    ENCODE2(0, "[unknown]") GETS2(0, "raw") FED2(0)
	    "0 log 5: streaming: S1 (" PREFIX "a.raw)\n"
	    "0 < track [   1/1   ] T1 e at 0\n"
	    "0 2 < track [   1/1   ] T1 e at 0\n1000 > USR2\n" QUERY(1000)
	    "1000 < update T2\n1000 2 < update T2\n"
	    "1000 > 2 ended at 1500\n1800 > ended at 1600\n"
	    RATE(1800, "2", "1.5"));
}
END_TEST

#define NOTHING2	START2 "0 log 4: " LIST ": playlist empty\n" \
			    "0 log 3: " LIST ": nothing to stream; giving up" \
			    "\n0 < end\n0 2 < end\n"

START_TEST(test_intake_streams_give_up)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "end 2", "2 hang-up" },
		{ "2000", "hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	first[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "end 2", "hang-up" },
		{ "2000", "2 hang-up" },
		{ NULL, NULL }
	};
	const struct script_step	asked[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "end 2", "control ends" },
		{ NULL, NULL }
	};
	const struct script_step	late[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "4000", "2 ended at 4050" },
		{ "4010", "stuck" },
		{ "4200", "no list" },
		{ "4200", "HUP" },
		{ "end 2", "2 hang-up" },
		{ "6000", "hang-up" },
		{ NULL, NULL }
	};

	use_streams_(2);
	write_list_("");
	expect_(steps, GAVE_UP, NOTHING2 "0 > 2 hang-up\n2000 > hang-up\n");
	expect_(first, GAVE_UP, NOTHING2 "0 > hang-up\n2000 > 2 hang-up\n");
	expect_(asked, GAVE_UP, NOTHING2 "0 > control ends\n");
	write_list_("ab");
	ck_assert_int_eq(run_(late), GAVE_UP);
	ck_assert_ptr_ne(strstr(script_trace(), "No such file or directory\n"
	    "4600 < end\n4600 2 < end\n4600 > 2 hang-up\n"
	    "6000 > hang-up\n"), NULL);
}
END_TEST

START_TEST(test_intake_streams_end_unread)
{
	const struct script_step	steps[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "0", "3 connected" },
		{ "1050", "2 deaf" },
		{ "11950", "3 stuck" },
		{ "12000", "ended at 12000" },
		{ "15000", "3 ended at 15000" },
		{ NULL, NULL }
	};
	const struct script_step	gives_up[] = {
		{ "0", "connected" },
		{ "0", "2 connected" },
		{ "1050", "2 deaf" },
		{ "11000", "no list" },
		{ "11000", "HUP" },
		{ "12000", "ended at 12000" },
		{ "end", "hang-up" },
		{ "15000", "2 hang-up" },
		{ NULL, NULL }
	};

	use_streams_(3);
	write_list_("a");
	ck_assert_int_eq(run_(steps), 0);
	ck_assert_uint_eq(most_waiting, 2);
	ck_assert_ptr_ne(strstr(script_trace(), "\n12000 3 < ask\n"
	    "12500" LATE("third") "12500 < end\n"
	    "15000 > 3 ended at 15000\n"), NULL);

	use_streams_(2);
	ck_assert_int_eq(run_(gives_up), GAVE_UP);
	ck_assert_uint_eq(most_waiting, 2);
	ck_assert_ptr_ne(strstr(script_trace(), "No such file or directory\n"
	    "12000 < end\n12000 > hang-up\n15000 > 2 hang-up\n"), NULL);
}
END_TEST

/*
 * A model of the stream processes, which notes what must not happen in any
 * order of events.
 */
static struct {
	struct {
		int	 is_connected;
		int	 must_play;	/* the track of the last decoder */
		int	 has_input;
		int	 has_answered;
		int	 is_busy;
		long	 busy_since;
		long	 free_since;
		long	 through_at;
		int	 is_left_out;
		long	 blocks_since;
		long	 hangs_since;
		long	 goes_on_at;
		int	 must_skip;
		long	 skip_at;
		int	 has_crashed;
		int	 num_before;	/* what the encoder got before that */
		int	 is_early;	/* its end is worth a warning */
		int	 last_title;
		int	 is_away;
		long	 could_join_since;
		int	 num_encoders;
		int	 has_joined;
		long	 joined_at;
		long	 may_join_at;
		int	 has_played_all;
		int	 has_logged_return;
		int	 has_gone;
	}		 streams[NUM_STREAMS];
	char		 letter;	/* of the last decoder */
	int		 all_connected;
	int		 has_started;	/* a stream has its track */
	long long	 decoded_at;	/* its start */
	long long	 start;		/* of the track */
	long long	 next;		/* of the next one, or 0 */
	int		 next_is_late;
	long		 stream_waits_since;
	long		 held_up_since;
	int		 is_skipped;
	int		 is_cut;
	int		 is_logged;
	int		 num_picks;
	long		 next_picked_at;
	long		 worker_continues_at;
	int		 num_signals;	/* that nothing has been logged about */
	long		 signal_at;
	int		 num_queries;	/* before USR2, or -1 */
	int		 num_tracks;	/* until HUP has to act, or -1 */
	int		 num_early;	/* encoders to warn about */
	int		 last_asked_title;
	long		 titled_at;
	const char	*mistake;
	int		 is_checked;
	int		 num_joins;
	int		 num_late_starts;
	int		 decoder_is_unread;
} model;

static const struct {
	const char	*what;
	const char	*then;
	long		 ms;
} events[] = {
	{ "USR1", NULL, 0 },
	{ "USR2", NULL, 0 },
	{ "HUP", NULL, 0 },
	{ "ended", NULL, 0 },
	{ "lost", "connected", 5000 },
	{ "busy", "free", 1500 },
	{ "stopped", "continues", 1500 },
	{ "slow", "fast", 3000 },
	/* The server still gets the rest. */
	{ "encoder crashes", "ended", 1500 },
	{ "2 ended", NULL, 0 },
	{ "2 lost", "2 connected", 5000 },
	{ "2 busy", "2 free", 10000 },
	{ "2 encoder crashes", "2 ended", 1500 },
	{ "busy", "free", 10000 },
	{ "2 lost", "2 hang-up", 5000 },
	{ "2 lost", "2 connected, worker slow", 1000 },
	{ "encoder hangs", "encoder goes on", 20000 },
	{ "2 encoder hangs", "2 encoder goes on", 20000 }
};

#define NUM_EVENTS	((int)(sizeof(events) / sizeof(events[0])))

static const struct {
	const char	*type;
	const char	*filename;
	int		 is_queried;
	const char	*interval;
	const char	*kinds;
	int		 num_events;
	long		 second_connects_ms;
	int		 has_much_audio;
	int		 knows_rate;
	long		 first_waits_at;
	long		 tags_ms;
	int		 part;
} setups[] = {
	{ "stdin", "ignored", 0, NULL, NULL, 6, 0, 0, 0, 0, 0, 1 },
	{ "stdin", "ignored", 1, NULL, NULL, 8, 0, 0, 0, 0, 0, 1 },
	{ "stdin", "ignored", 1, "2", NULL, 8, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 0, NULL, NULL, 6, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 1, NULL, NULL, 8, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 1, "2", NULL, 8, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 1, NULL, "f", 9, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 1, NULL, "ff", 15, 0, 0, 0, 0, 0, 1 },
	{ "playlist", LIST, 1, NULL, "ff", 15, 9000, 0, 0, 0, 0, 3 },
	{ "playlist", LIST, 1, NULL, "ff", 15, 0, 1, 0, 0, 0, 2 },
	{ "playlist", LIST, 1, NULL, "ff", 16, 0, 0, 1, 0, 0, 3 },
	{ "playlist", LIST, 1, NULL, "cf", 16, 0, 0, 1, 0, 0, 1 },
	{ "program", "/some/pick", 1, NULL, NULL, 8, 0, 0, 0, 0, 0, 1 },
	{ "program", "/some/pick", 1, NULL, "ff", 15, 0, 0, 0, 4500, 0, 3 },
	{ "playlist", LIST, 1, NULL, "ff", 15, 0, 0, 0, 4500, 0, 4 },
	{ "playlist", LIST, 1, NULL, "fc", 15, 0, 0, 0, 0, 0, 4 },
	{ "playlist", LIST, 0, NULL, NULL, 6, 0, 0, 0, 0, 1200, 1 },
	{ "playlist", LIST, 1, NULL, "ff", NUM_EVENTS, 0, 1, 0, 0, 0, 2 }
};

static const struct {
	int	 is_queried;
	int	 part;
} live_setups[] = {
	{ 0, 2 },
	{ 1, 4 }
};

#define NUM_SETUPS	((int)(sizeof(setups) / sizeof(setups[0])))
#define NUM_LIVE_SETUPS	((int)(sizeof(live_setups) / sizeof(live_setups[0])))
#define NUM_MOMENTS	9
#define NUM_LATE	6
#define MOMENT_MS	500
#define AGAIN_MS	1000
#define SETTLE_MS	4000
#define ASK_MS		100
#define SYNC_MS 	500
#define LAG_MS		8000
#define PAUSE_MS	8000
#define FIRST_MS	2000
#define TOLD_MS 	10000
#define MAX_STEPS	16

static struct script_step	 pair[MAX_STEPS + 1];
static char			 pair_times[MAX_STEPS][16];
static int			 pair_len;
static int			 pair_setup;

static int
model_is_fed_(size_t i)
{
	return (NULL != setups[pair_setup].kinds &&
	    'f' == setups[pair_setup].kinds[i]);
}

static int
model_needs_decoder_(void)
{
	size_t	i;
	int	ret = 0;

	for (i = 0; i < num_streams; i++)
		ret |= model_is_fed_(i) && !model.streams[i].has_gone;

	return (ret);
}

static int
model_plays_(void)
{
	size_t	i;
	int	ret = 0;

	for (i = 0; i < num_streams; i++)
		ret |= model.streams[i].has_input &&
		    !model.streams[i].is_left_out;

	return (ret);
}

static int
model_is_waited_for_(size_t i)
{
	return (!model.streams[i].is_left_out &&
	    (model.streams[i].has_input || model.streams[i].must_play));
}

static int
model_is_unread_(void)
{
	struct pollfd	fds = { raw_output, POLLOUT, 0 };

	return (1 == poll(&fds, 1, 0) &&
	    0 != (fds.revents & (POLLERR | POLLHUP)));
}

static void
model_check_decoder_(void)
{
	const int	was_unread = model.decoder_is_unread;
	size_t		i;

	model.decoder_is_unread = model_is_unread_();
	if (!setups[pair_setup].knows_rate || was_unread ||
	    !model.decoder_is_unread || !model_plays_() || model.is_skipped)
		return;
	for (i = 0; i < num_streams; i++) {
		if (model_is_fed_(i) && model.streams[i].is_away)
			model.mistake = "the decoder doesn't go on";
	}
}

static int
model_goes_on_(void)
{
	size_t	i;
	int	ret = 0;

	for (i = 0; i < num_streams; i++)
		ret |= model_is_waited_for_(i);

	return (ret && !model.is_skipped && !model.is_cut);
}

static int
model_can_be_joined_(void)
{
	return (model_goes_on_() && !model_is_unread_());
}

static void
model_note_waiting_(void)
{
	long	since = LONG_MAX, due;
	size_t	i;

	if (1 == num_streams || 0 <= model.stream_waits_since)
		return;
	for (i = 0; i < num_streams; i++) {
		if (!model.streams[i].is_connected ||
		    model.streams[i].is_left_out || model_is_waited_for_(i))
			continue;
		if (!model.is_skipped && (!model.streams[i].has_answered ||
		    model.streams[i].is_early))
			continue;
		due = model.streams[i].has_answered ?
		    (long)(streams[i].due - CLOCK_MS) : 0;
		if (since > due)
			since = due;
	}
	if (LONG_MAX != since)
		model.stream_waits_since = since < script_now() ? script_now() :
		    since;
}

static long
model_late_ms_(size_t i)
{
	const long	busy = model.streams[i].busy_since;
	long		start = (long)(model.decoded_at - CLOCK_MS);

	if (!model.streams[i].is_busy || !model_is_waited_for_(i))
		return (0);
	if (start < model.streams[i].joined_at)
		start = model.streams[i].joined_at;

	return (script_now() - (busy < start ? start : busy));
}

static long
model_waited_ms_(size_t i)
{
	const long	blocks = model.streams[i].blocks_since;
	long		since = model.stream_waits_since;

	if (0 > since || (0 <= blocks && blocks < since))
		since = blocks;

	return (0 > since ? -1 : script_now() - since);
}

static long
model_hangs_ms_(size_t i)
{
	return (0 > model.streams[i].hangs_since || model.streams[i].is_busy ?
	    0 : script_now() - model.streams[i].hangs_since);
}

static void
model_note_held_up_(void)
{
	size_t	i;
	int	num_busy = 0, num_waiting = 0, num_playing = 0;

	for (i = 0; i < num_streams; i++) {
		num_playing += model_is_waited_for_(i);
		num_busy += model_is_waited_for_(i) &&
		    (0 < model_late_ms_(i) || LAG_MS <= model_hangs_ms_(i));
		num_waiting += model.streams[i].is_connected &&
		    !model.streams[i].is_left_out && !model_is_waited_for_(i);
	}
	if (0 == num_waiting || 0 == num_busy || num_playing != num_busy)
		model.held_up_since = -1;
	else if (0 > model.held_up_since)
		model.held_up_since = script_now();
}

static long
model_lagging_since_(long since)
{
	return (0 > since ? 0 : script_now() - since);
}

static long
model_lagging_ms_(size_t i)
{
	return (model_is_fed_(i) ? model_late_ms_(i) :
	    model_lagging_since_(model.held_up_since));
}

static void
model_check_late_(size_t i)
{
	const long	late = model_late_ms_(i), grace = ASK_MS + 2;

	if (SYNC_MS + grace < late && grace < model_waited_ms_(i))
		model.mistake = "the others still wait for a stuck stream";
	else if (LAG_MS + (model_is_fed_(i) ? 1 : 2) * grace <
	    model_lagging_ms_(i))
		model.mistake = "the track still waits for a stuck stream";
}

static int
model_must_know_(void)
{
	if (!cfg_intake_get_stream_once(intake) ||
	    CFG_INTAKE_PROGRAM != cfg_intake_get_type(intake))
		return (0);
	if (num_picks == model.num_picks)
		return (is_stopped ||
		    script_now() <= model.worker_continues_at + 2);

	return (0 > model.next_picked_at ||
	    script_now() <= model.next_picked_at + 2);
}

static void
model_check_rest_(void)
{
	size_t	i;

	if (0 > model.stream_waits_since || model.is_skipped || model.is_cut ||
	    LAG_MS + ASK_MS + 2 > script_now() - model.stream_waits_since ||
	    model_must_know_())
		return;
	for (i = 0; i < num_streams; i++) {
		if (model_is_waited_for_(i) && !model.streams[i].is_busy)
			model.mistake = "the others wait for too long";
	}
}

static int
model_is_full_(size_t i)
{
	return (streams[i].encoder_stops && model_is_waited_for_(i) &&
	    0 <= streams[i].raw_input && streams[i].num_read < num_written);
}

static void
model_note_blocking_(void)
{
	size_t	i, other;
	int	is_short = 0;

	for (other = 0; other < num_streams; other++)
		is_short |= model.streams[other].has_input &&
		    !model.streams[other].is_busy &&
		    0 <= streams[other].raw_input &&
		    (0 > model.streams[other].hangs_since ||
		    streams[other].num_read == num_relayed);
	for (i = 0; i < num_streams; i++) {
		if (!is_short || !model_is_full_(i))
			model.streams[i].blocks_since = -1;
		else if (0 > model.streams[i].blocks_since)
			model.streams[i].blocks_since = script_now();
	}
}

static void
model_leave_out_(const char *name)
{
	size_t	i = 0;

	while (0 != strcmp(name, stream_names[i]))
		i++;
	if (LAG_MS > model_lagging_ms_(i) &&
	    (SYNC_MS > model_late_ms_(i) || 0 > model_waited_ms_(i)))
		model.mistake = "a stream was left out that isn't late";
	model_check_late_(i);
	model.streams[i].is_away = 1;
	model.streams[i].is_left_out = 1;
	model.streams[i].must_play = 0;
	model_note_next_();
}

static void
model_give_up_encoder_(const char *name)
{
	size_t	i = 0;

	while (0 != strcmp(name, stream_names[i]))
		i++;
	if (script_now() > model.streams[i].goes_on_at + ASK_MS + 2 &&
	    (LAG_MS + SYNC_MS > model_hangs_ms_(i) ||
	    (0 > model.streams[i].blocks_since &&
	    LAG_MS > model_lagging_since_(model.held_up_since))))
		model.mistake = "an encoder was given up that isn't late";
	model.streams[i].is_away = 1;
	model.streams[i].is_left_out = 1;
	model.streams[i].must_play = 0;
	model_note_next_();
}

static void
model_check_hanging_(void)
{
	const long	grace = 2 * (ASK_MS + 2);
	size_t		i;

	for (i = 0; i < num_streams; i++) {
		if (!model_is_waited_for_(i) || model.is_skipped ||
		    LAG_MS + SYNC_MS + grace >= model_hangs_ms_(i) ||
		    SYNC_MS + grace >=
		    script_now() - model.streams[i].free_since)
			continue;
		if (grace < model_lagging_since_(model.streams[i].blocks_since))
			model.mistake = "the others wait for an encoder";
		else if (LAG_MS + grace <
		    model_lagging_since_(model.held_up_since))
			model.mistake = "the track waits for an encoder";
	}
}

static void
model_cut_(const char *name)
{
	size_t	i = 0;

	while (0 != strcmp(name, stream_names[i]))
		i++;
	if (!model_is_waited_for_(i) || model.is_skipped ||
	    LAG_MS > model_waited_ms_(i))
		model.mistake = "a track was cut too early";
	model.streams[i].must_skip = 1;
	model.streams[i].skip_at = script_now();
	model.is_cut = 1;
	if (model_is_fed_(i) && 0 <= raw_output &&
	    script_now() >= done_at[STREAMER_ENCODER + i])
		model.num_early++;
}

static void
model_begin_track_(void)
{
	size_t	i;

	model.decoded_at = CLOCK_MS + script_now();
	model.next_is_late = model.is_cut && model.next < model.decoded_at;
	model.has_started = model.is_skipped = model.is_cut = 0;
	model.is_logged = 0;
	model.stream_waits_since = model.next_picked_at = -1;
	model.num_picks = num_picks;
	if (!model.all_connected && LAG_MS > script_now())
		model.mistake = "a start didn't wait";
	for (i = 0; i < num_streams; i++) {
		if (model_is_waited_for_(i))
			model.mistake = "the next track is too early";
		model.streams[i].must_play = model.streams[i].is_connected &&
		    !model.streams[i].is_left_out;
		model.streams[i].is_away = !model.streams[i].must_play &&
		    !model.streams[i].has_gone;
		model.streams[i].num_encoders = streams[i].num_encoders;
		model.streams[i].has_joined = 0;
		model.streams[i].has_answered = 0;
		model.streams[i].has_played_all = 0;
	}
}

static int
model_starts_late_(size_t i)
{
	return (!model_is_fed_(i) && !model.streams[i].has_played_all &&
	    model.has_started &&
	    LAG_MS >= CLOCK_MS + script_now() - model.start);
}

static void
model_note_late_start_(size_t i)
{
	model.streams[i].has_logged_return = 0;
	if (model.streams[i].must_play)
		return;
	if (!model.streams[i].is_away || !model_starts_late_(i))
		model.mistake = "a track starts too late, or again";
	else if (model.is_skipped || model.is_cut)
		model.mistake = "a track starts that is over";
	else if (script_now() < model.streams[i].may_join_at)
		model.mistake = "a track starts late too often";
	model.streams[i].may_join_at = script_now() + PAUSE_MS;
	model.streams[i].joined_at = script_now();
	model.streams[i].must_play = 1;
	model.streams[i].is_away = model.streams[i].has_answered = 0;
	model.num_late_starts++;
}

static void
model_come_back_(const char *name)
{
	size_t	i = 0;

	while (0 != strcmp(name, stream_names[i]))
		i++;
	model.streams[i].has_logged_return = !model_is_fed_(i);
}

static void
model_log_(int priority, const char *fmt, va_list ap)
{
	size_t	i;

	(void)priority;
	if (0 == strncmp(fmt, "streaming: ", 11)) {
		if (1 < num_streams &&
		    (model.is_logged || model.is_skipped)) {
			model_begin_track_();
			if (setups[pair_setup].knows_rate &&
			    model_needs_decoder_())
				model.mistake =
				    "no decoder for one that is away";
		}
		model.is_logged = 1;
		for (i = 0; i < num_streams; i++) {
			if (model.streams[i].has_logged_return)
				model.streams[i].must_play = 1;
			model.streams[i].has_logged_return = 0;
		}
	}
	if (0 == strcmp(fmt, "stream: %s: up after %.1f seconds"))
		model_come_back_(va_arg(ap, const char *));
	if (NULL != strstr(fmt, "cutting the rest"))
		model_cut_(va_arg(ap, const char *));
	if (0 == strcmp(fmt, "stream: %s: late; going on without it"))
		model_leave_out_(va_arg(ap, const char *));
	if (0 == strcmp(fmt, "stream: %s: encoder hangs or is too slow: %s"))
		model_give_up_encoder_(va_arg(ap, const char *));
	if (0 == strncmp(fmt, "HUP signal received", 19) ||
	    (0 == strncmp(fmt, "USR1 signal received", 20) &&
	    !cfg_intake_reads_stdin(intake))) {
		model.num_signals--;
		if (script_now() != model.signal_at)
			model.mistake = "a signal waited";
	}
	if (0 == strncmp(fmt, "HUP signal received", 19) &&
	    CFG_INTAKE_PLAYLIST == cfg_intake_get_type(intake) &&
	    0 > model.num_tracks)
		model.num_tracks = model_plays_() ? 0 : 1;
	else if (0 == strcmp(fmt, "rereading playlist"))
		model.num_tracks = -1;
	else if (0 == strncmp(fmt, "encoder exited", 14))
		model.num_early--;
	else if (0 == strcmp(fmt,
	    "USR1 signal received: skipping current track")) {
		model.is_skipped = 1;
		model_note_waiting_();
		if (!model_plays_())
			model.num_picks = num_picks;
	}
}

static long long
model_first_due_(int has_joined)
{
	long long	first = LLONG_MAX, last = 0;
	size_t		i, n;

	for (n = 0; n < 2 * num_streams; n++) {
		i = n % num_streams;
		if (!model.streams[i].has_answered ||
		    model.streams[i].is_early || 0 >= streams[i].due ||
		    has_joined != model.streams[i].has_joined)
			continue;
		if (last < streams[i].due)
			last = streams[i].due;
		if (n >= num_streams && first > streams[i].due &&
		    last <= streams[i].due + 500)
			first = streams[i].due;
	}

	return (first);
}

static void
model_note_next_(void)
{
	long long	first, last = 0;
	size_t		i;

	for (i = 0; i < num_streams; i++) {
		if (model_is_waited_for_(i))
			return;
		if (!model.streams[i].has_answered)
			continue;
		if (last < streams[i].due)
			last = streams[i].due;
	}
	first = model_first_due_(0);
	if (LLONG_MAX == first)
		first = model_first_due_(1);
	model.next = model.is_skipped || model.is_cut || LLONG_MAX == first ?
	    last : first;
	if (model.is_cut && model.next < CLOCK_MS + script_now())
		model.next = 0;
	if (model.is_skipped)
		model.num_early = 0;
}

static void
model_stop_encoder_(size_t i)
{
	streams[i].encoder_stops = 0 <= model.streams[i].hangs_since ||
	    (model.streams[i].is_busy && setups[pair_setup].has_much_audio);
}

static void
model_end_track_(size_t i, uint32_t answer)
{
	const int	is_old = model.streams[i].is_left_out;

	model.streams[i].has_input = 0;
	model.streams[i].through_at = script_now();
	model.streams[i].must_skip = 0;
	model.streams[i].has_crashed = 0;
	model.streams[i].is_left_out = 0;
	model.streams[i].hangs_since = -1;
	model_stop_encoder_(i);
	if (SENDER_ENDED == answer && 1 < num_streams)
		streams[i].due = CLOCK_MS + script_now() + 40 - 30 * (int)i;
	if (setups[pair_setup].knows_rate && FIRST_MS == script_now())
		streams[i].due += TOLD_MS - FIRST_MS;
	send_(i, answer);
	if (is_old)
		return;
	model.streams[i].has_answered = 1;
	model_note_next_();
	model_note_waiting_();
}

static void
model_check_stream_(size_t i)
{
	if (!model.streams[i].is_connected)
		model.mistake = "a stream is still lost";
	else if (model.streams[i].must_play || model.streams[i].is_left_out ||
	    (1 < num_streams && !model.streams[i].has_input))
		model.mistake = "a stream was left out";
	else if (model.streams[i].must_skip)
		model.mistake = "USR1 was lost";
	else if (model_is_fed_(i) && model.streams[i].has_input &&
	    !model.streams[i].has_crashed &&
	    streams[i].num_read != num_written)
		model.mistake = "raw audio was lost";
	else if (script_now() != model.titled_at &&
	    model.streams[i].last_title != model.last_asked_title)
		model.mistake = "a stream has an old title";
}

static void
model_check_(void)
{
	size_t	i;

	model.is_checked = 1;
	if (NULL != model.mistake)
		return;
	if (!model_plays_())
		model.mistake = "nothing plays";
	else if (0 != model.num_signals)
		model.mistake = "USR1 or HUP was lost";
	else if (0 <= model.num_queries && num_queries <= model.num_queries)
		model.mistake = "USR2 was lost";
	else if (0 != model.num_early)
		model.mistake = "a warning is missing, or wrong";
	for (i = 0; i < num_streams; i++) {
		if (!model.streams[i].has_gone)
			model_check_stream_(i);
	}
}

static void
model_end_encoder_(size_t i)
{
	size_t	other;

	if (!model_is_fed_(i))
		return;
	model.streams[i].is_early = is_lasting && (0 <= raw_output ||
	    (model.streams[i].has_crashed &&
	    num_written > model.streams[i].num_before));
	for (other = 0; other < num_streams; other++)
		model.streams[i].is_early |= model_is_full_(other);
	if (model.streams[i].is_early)
		model.num_early++;
}

static int
model_act_as_stream_(size_t i, const char *what)
{
	if (0 == strcmp(what, "connected, worker slow")) {
		is_stopped = 1;
		script_later(800, "continues");
		what = "connected";
	}
	if (model.streams[i].has_gone)
		return (1);
	if (0 < i && 0 == strcmp(what, "hang-up")) {
		if (model.streams[i].is_connected)
			return (1);
		model.streams[i].has_gone = model.all_connected = 1;
		model.streams[i].is_away = 0;
		hang_up_one_(i);
		return (1);
	}
	if (0 == strcmp(what, "connected")) {
		if (!model.streams[i].is_connected)
			answer_(i, SENDER_CONNECTED, 0);
		model.streams[i].is_connected = 1;
		if (!model.all_connected && LAG_MS < script_now() &&
		    0 == num_queries)
			model.mistake = "a start waited too long";
		model.all_connected |= num_streams - 1 == i;
		if (model.is_skipped)
			model_note_waiting_();
	} else if (0 == strcmp(what, "ended") || 0 == strcmp(what, "lost")) {
		if (!model.streams[i].has_input || model.streams[i].is_busy ||
		    ('e' == what[0] && 0 <= model.streams[i].hangs_since))
			return (1);
		if ('l' == what[0]) {
			model.streams[i].is_connected = 0;
			model.streams[i].is_away = 1;
		} else {
			model.streams[i].has_played_all = 1;
			if (!model.streams[i].is_left_out)
				model_end_encoder_(i);
		}
		model_end_track_(i, 'l' == what[0] ? SENDER_LOST :
		    SENDER_ENDED);
	} else if (0 == strcmp(what, "busy")) {
		if (!model.streams[i].is_busy &&
		    script_now() != model.streams[i].free_since)
			model.streams[i].busy_since = script_now();
		model.streams[i].is_busy = 1;
		stop_reading_(i);
		model_stop_encoder_(i);
	} else if (0 == strcmp(what, "free")) {
		model_check_late_(i);
		model.streams[i].is_busy = 0;
		model.streams[i].free_since = script_now();
		read_again_(i);
		model_stop_encoder_(i);
		model.streams[i].skip_at = script_now();
		model_look_();
	} else if (0 == strcmp(what, "encoder crashes")) {
		if (0 > streams[i].raw_input)
			return (1);
		model.streams[i].has_crashed = 1;
		model.streams[i].num_before =
		    0 > model.streams[i].hangs_since ? num_written :
		    streams[i].num_read;
		model.streams[i].hangs_since = -1;
		model_stop_encoder_(i);
		(void)act_as_stream_(i, "encoder closes");
	} else if (0 == strcmp(what, "encoder hangs") ||
	    0 == strcmp(what, "encoder goes on")) {
		if (!model.streams[i].has_input || 0 > streams[i].raw_input)
			return (1);
		if (0 <= model.streams[i].hangs_since)
			model.streams[i].goes_on_at = script_now();
		model.streams[i].hangs_since = 'h' == what[8] ? script_now() :
		    -1;
		model_stop_encoder_(i);
	} else
		return (0);

	return (1);
}

static void
model_act_(const char *what)
{
	size_t	i = stream_of_(what);

	if (model_act_as_stream_(i, &what[strlen(marks[i])]))
		return;
	if (0 == strcmp(what, "check")) {
		model_check_();
		return;
	}
	if (0 == strcmp(what, "HUP") || (0 == strcmp(what, "USR1") &&
	    !cfg_intake_reads_stdin(intake)))
		model.num_signals++;
	model.signal_at = script_now();
	for (i = 0; 0 == strcmp(what, "USR1") && i < num_streams; i++) {
		if (model.streams[i].must_skip)
			continue;
		model.streams[i].must_skip = model.streams[i].has_input &&
		    !model.streams[i].is_left_out &&
		    !cfg_intake_reads_stdin(intake);
		model.streams[i].skip_at = script_now();
	}
	if (0 == strcmp(what, "USR2") && NULL != cfg_get_metadata_program())
		model.num_queries = num_queries;
	act_(what);
	if (0 == strcmp(what, "continues"))
		model.worker_continues_at = script_now();
	if (0 == strcmp(what, "answer") && MDATA_NUM_REQUESTS == request &&
	    script_now() == answer_at)
		model.next_picked_at = script_now();
	if (0 == strcmp(what, "answer") && MDATA_SONGINFO == request) {
		model.last_asked_title = num_queries;
		model.titled_at = script_now();
	}
}

static void
model_start_track_(long long start)
{
	if (1 < num_streams &&
	    (!model.next_is_late || start != model.decoded_at) &&
	    start != (0 != model.next ? model.next : model.decoded_at))
		model.mistake = "a track starts at the wrong time";
	model.start = start;
	model.has_started = 1;
	if (0 == model.num_tracks)
		model.mistake = "HUP acts too late";
	else if (0 < model.num_tracks)
		model.num_tracks--;
}

static void
model_take_title_(size_t i, const char *data, size_t len)
{
	mdata_t 	md;

	if (0 == len)
		return;
	md = mdata_unpack(data, len);
	model.streams[i].last_title = atoi(&mdata_get_title(md)[1]);
	mdata_destroy(&md);
}

static void
model_check_picks_(void)
{
	const int	num = 1 < num_streams ? num_picks - model.num_picks :
			    0;
	size_t		i;

	if (1 < num)
		model.mistake = "the playlist program ran twice";
	for (i = 0; 1 == num && 0 > model.next_picked_at && i < num_streams;
	    i++) {
		if (model_is_waited_for_(i) && !model.is_skipped &&
		    (0 > model.stream_waits_since ||
		    LAG_MS > script_now() - model.stream_waits_since))
			model.mistake = "the playlist program ran too early";
	}
}

static void
model_note_join_(size_t i)
{
	if (!model_is_fed_(i) ||
	    streams[i].num_encoders == model.streams[i].num_encoders)
		return;
	model.streams[i].num_encoders = streams[i].num_encoders;
	if (model.streams[i].must_play)
		return;
	if (!model.streams[i].is_away)
		model.mistake = "a stream joins a track that it has had";
	else if (script_now() < model.streams[i].may_join_at - 1500)
		model.mistake = "a stream joins too often";
	model.streams[i].may_join_at = script_now() + PAUSE_MS;
	if (!model_can_be_joined_())
		return;
	model.streams[i].joined_at = script_now();
	model.streams[i].must_play = model.streams[i].has_joined = 1;
	model.streams[i].is_away = model.streams[i].has_answered = 0;
	model.num_joins++;
}

static void
model_check_joins_(void)
{
	size_t	i;

	for (i = 0; i < num_streams; i++) {
		if (!(model_is_fed_(i) ? setups[pair_setup].knows_rate &&
		    model_can_be_joined_() : model_starts_late_(i) &&
		    model_goes_on_()) || !model.has_started ||
		    is_stopped || !model.streams[i].is_away ||
		    model.streams[i].is_busy ||
		    !model.streams[i].is_connected ||
		    model.streams[i].is_left_out)
			model.streams[i].could_join_since = -1;
		else if (0 > model.streams[i].could_join_since)
			model.streams[i].could_join_since = script_now();
		else if (script_now() >
		    model.streams[i].could_join_since + ASK_MS + 2 &&
		    script_now() >
		    model.streams[i].may_join_at + ASK_MS + 2)
			model.mistake = "a stream doesn't join";
	}
}

static void
model_take_track_(size_t i, struct imsg *msg)
{
	const int	fd = imsg_get_fd(msg);
	long long	start;
	struct ibuf	data;
	const char	*position;
	size_t		len;

	check_limit_(msg);
	ck_assert_int_eq(imsg_get_ibuf(msg, &data), 0);
	start = take_start_(i, &data);
	position = ibuf_data(&data);
	len = strlen(position) + 1;
	if (setups[pair_setup].is_queried)
		model_take_title_(i, &position[len], ibuf_size(&data) - len);
	if (!model.streams[i].is_connected)
		model.mistake = "a track before the connection";
	if (0 > fd)
		return;
	ck_assert_int_eq(close(fd), 0);
	if (model.streams[i].has_input)
		model.mistake = "a second input";
	model.streams[i].has_input = 1;
	if (model.streams[i].is_left_out)
		return;
	if (!model.streams[i].must_play && 1 < num_streams)
		model.mistake = "a stream joins a track that is over";
	if (model.streams[i].has_joined &&
	    script_now() == model.streams[i].joined_at &&
	    script_now() != model.titled_at &&
	    model.streams[i].last_title != model.last_asked_title)
		model.mistake = "a stream joins with an old title";
	if (!is_lasting || !model.has_started)
		model_start_track_(start);
	else if (start != model.start)
		model.mistake = "the streams start apart";
	model.streams[i].must_play = 0;
}

static void
model_look_at_stream_(size_t i)
{
	struct imsgbuf	*const peer = &streams[i].peer;
	struct pollfd	 fds;
	struct imsg	 msg;
	struct ibuf	 data;

	fds.fd = peer->fd;
	fds.events = POLLIN;
	while (!model.streams[i].is_busy && 0 <= peer->fd &&
	    1 == poll(&fds, 1, 0) && 0 < imsgbuf_read(peer)) {
		while (1 == imsgbuf_get(peer, &msg)) {
			if (SENDER_TRACK == imsg_get_type(&msg) ||
			    SENDER_GO_ON == imsg_get_type(&msg))
				model_take_track_(i, &msg);
			else if (!model.streams[i].has_input) {
				if (SENDER_METADATA == imsg_get_type(&msg) &&
				    script_now() !=
				    model.streams[i].through_at)
					model.mistake =
					    "a title without its track";
			} else if (SENDER_METADATA == imsg_get_type(&msg)) {
				ck_assert_int_eq(imsg_get_ibuf(&msg, &data),
				    0);
				model_take_title_(i, ibuf_data(&data),
				    ibuf_size(&data));
			} else if (SENDER_ASK == imsg_get_type(&msg) &&
			    0 <= model.streams[i].hangs_since)
				answer_short_(i, CLOCK_MS +
				    model.streams[i].hangs_since);
			else if (SENDER_ASK == imsg_get_type(&msg) &&
			    setups[pair_setup].has_much_audio &&
			    !model.streams[i].has_crashed)
				answer_short_(i, CLOCK_MS + script_now());
			else if (SENDER_ASK == imsg_get_type(&msg))
				answer_(i, SENDER_ON_TIME, 0);
			else if (SENDER_SKIP == imsg_get_type(&msg)) {
				if (script_now() != model.streams[i].skip_at &&
				    !model.streams[i].is_left_out)
					model.mistake = "USR1 waited";
				model_end_track_(i, SENDER_ENDED);
			}
			imsg_free(&msg);
		}
	}
}

static void
model_look_(void)
{
	size_t	i;

	look_at_worker_();
	if (model.letter != raw_letter) {
		model.letter = raw_letter;
		model_begin_track_();
	}
	for (i = 0; i < num_streams; i++) {
		if (model.streams[i].has_logged_return)
			model_note_late_start_(i);
		model_note_join_(i);
		model_look_at_stream_(i);
	}
	model_note_blocking_();
	model_note_held_up_();
	model_check_decoder_();
	model_check_joins_();
	model_check_picks_();
	model_check_rest_();
	model_check_hanging_();
}

static const struct script	 model_end = {
	model_act_, model_look_, hang_up_
};

static void
add_step_(long at, const char *what)
{
	int	i = pair_len;

	ck_assert_int_lt(pair_len, MAX_STEPS);
	(void)snprintf(pair_times[pair_len], sizeof(pair_times[0]), "%ld",
	    at);
	for (; 0 < i && at < atol(pair[i - 1].when); i--)
		pair[i] = pair[i - 1];
	pair[i].when = pair_times[pair_len];
	pair[i].what = what;
	pair_len++;
}

static long
add_event_(int moment, int event)
{
	const long	waits_at = setups[pair_setup].first_waits_at;
	const long	at = MOMENT_MS / 2 + moment * MOMENT_MS +
			    (setups[pair_setup].knows_rate ? FIRST_MS : 0) +
			    (0 < waits_at ? waits_at + LAG_MS - 1500 : 0);

	add_step_(at, events[event].what);
	if (NULL != events[event].then)
		add_step_(at + events[event].ms, events[event].then);

	return (at + events[event].ms);
}

static void
try_pair_(int num, int first, int second, long late_ms)
{
	const int	num_joins = model.num_joins;
	const int	num_late_starts = model.num_late_starts;
	long		over, other;
	int		ret;

	memset(pair, 0, sizeof(pair));
	pair_len = 0;
	add_step_(0, "connected");
	if (1 < num_streams)
		add_step_(late_ms, "2 connected");
	if (setups[pair_setup].knows_rate) {
		add_step_(FIRST_MS - 500, "decoder closes");
		add_step_(FIRST_MS, "ended");
		add_step_(FIRST_MS, "2 ended");
	}
	if (0 < setups[pair_setup].first_waits_at)
		add_step_(setups[pair_setup].first_waits_at, "ended");
	over = add_event_(first / num, first % num);
	other = add_event_(second / num, second % num);
	if (over < other)
		over = other;
	if (over < late_ms)
		over = late_ms;
	if (setups[pair_setup].knows_rate)
		over += PAUSE_MS / 2;
	if (1 < num_streams)
		add_step_(over + AGAIN_MS, "USR1");
	add_step_(over + AGAIN_MS + SETTLE_MS, "check");
	add_step_(over + AGAIN_MS + SETTLE_MS, "hang-up");

	memset(&model, 0, sizeof(model));
	model.num_joins = num_joins;
	model.num_late_starts = num_late_starts;
	model.stream_waits_since = model.next_picked_at = -1;
	model.streams[0].blocks_since = model.streams[1].blocks_since = -1;
	model.streams[0].hangs_since = model.streams[1].hangs_since = -1;
	model.letter = '`';
	model.num_queries = model.num_tracks = -1;
	picks = "abcdefghij";
	query_ms = 1000;
	ret = run_with_(&model_end, pair);
	if (NULL == model.mistake && !model.is_checked &&
	    !cfg_intake_reads_stdin(intake))
		model.mistake = "ezstream has ended";
	ck_assert_msg(NULL == model.mistake, "%s:\n%s", model.mistake,
	    script_trace());
	ck_assert_int_eq(ret, 0);
}

static int
pair_has_(const char *what, int first, int second)
{
	return (NULL != strstr(events[first].what, what) ||
	    NULL != strstr(events[second].what, what));
}

static int
pair_is_(const char *what, int first, int second)
{
	return (0 == strcmp(events[first].what, what) ||
	    0 == strcmp(events[second].what, what));
}

/* Skip pairs of events that can't affect each other. */
static int
pair_matters_(int first, int second)
{
	const int	is_busy = pair_has_("busy", first, second);

	if (1 < num_streams && ((!model_is_fed_(0) &&
	    pair_is_("encoder crashes", first, second)) ||
	    (!model_is_fed_(1) &&
	    pair_is_("2 encoder crashes", first, second))))
		return (0);
	if (0 < setups[pair_setup].first_waits_at &&
	    CFG_INTAKE_PROGRAM != cfg_intake_get_type(intake))
		return (pair_has_("HUP", first, second));
	if (NUM_EVENTS == setups[pair_setup].num_events)
		return (pair_has_("hangs", first, second));

	return ((is_busy || !setups[pair_setup].has_much_audio) &&
	    (is_busy || pair_has_("lost", first, second) ||
	    !setups[pair_setup].knows_rate));
}

START_TEST(test_intake_every_setup_has_a_part)
{
	int	i;

	for (i = 0; i < NUM_SETUPS; i++) {
		ck_assert_int_ge(setups[i].part, 1);
		ck_assert_int_le(setups[i].part, NUM_PARTS);
	}
	for (i = 0; i < NUM_LIVE_SETUPS; i++) {
		ck_assert_int_ge(live_setups[i].part, 1);
		ck_assert_int_le(live_setups[i].part, NUM_PARTS);
	}
}
END_TEST

START_TEST(test_intake_event_pairs)
{
	const int	is_late = 0 < setups[_i].first_waits_at;
	const int	num = setups[_i].num_events;
	const int	all = num * (is_late ? NUM_LATE : NUM_MOMENTS);
	int		first, second, num_fds = open_fds_();

	pair_setup = _i;
	write_list_(is_late ? "abcdefghij" : "abc");
	use_(setups[_i].type, setups[_i].filename, is_late ? "yes" : "no");
	if (setups[_i].is_queried)
		use_queries_(setups[_i].interval, 1000);
	if (NULL != setups[_i].kinds) {
		use_kinds_(setups[_i].kinds);
		is_lasting = 1;
		raw_ms = 600;
		codec_ms[STREAMER_DECODER] = 1500;
		codec_ms[STREAMER_ENCODER] = 1700;
		codec_ms[STREAMER_ENCODER + 1] = 1900;
	}
	if (setups[_i].has_much_audio)
		use_much_raw_audio_();
	if (setups[_i].knows_rate) {
		raw_ms = 0;
		raw_burst = TOLD_MS / 1000;
	}
	pick_ms = 700;
	tags_ms = setups[_i].tags_ms;
	log_libc.vsyslog = model_log_;
	for (first = 0; first < all; first++) {
		for (second = first - first % num; second < all; second++) {
			if (pair_matters_(first % num, second % num))
				try_pair_(num, first, second,
				    setups[_i].second_connects_ms);
		}
	}
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert(0 < model.num_joins || !setups[_i].knows_rate);
	ck_assert(0 < model.num_late_starts || NULL == setups[_i].kinds ||
	    NULL == strchr(setups[_i].kinds, 'c'));
}
END_TEST

/*
 * A model of the stream processes of a live input, which notes what must not
 * happen in any order of events.
 */
static struct {
	struct {
		int	 is_connected;
		int	 has_input;
		int	 is_left_out;
		int	 is_busy;
		long	 busy_since;
		long	 free_since;
		long	 served_at;
		int	 is_served;
		int	 num_encoders;
		long	 may_start_at;
		long	 could_start_since;
		int	 last_title;
		int	 has_gone;
	}		 streams[2];
	int		 num_relayed;
	int		 is_ending;
	int		 is_checked;
	int		 last_asked_title;
	int		 num_unlogged_crashes;
	int		 num_unlogged_signals;
	const char	*mistake;
} live;

#define LIVE_STOPPED_MS	1500

static const struct {
	const char	*what;
	const char	*then;
	long		 ms;
} live_events[] = {
	{ "USR1", NULL, 0 },
	{ "USR2", NULL, 0 },
	{ "HUP", NULL, 0 },
	{ "lost", "connected", 700 },
	{ "lost", "connected", 5000 },
	{ "2 lost", "2 connected", 5000 },
	{ "2 lost", "2 hang-up", 5000 },
	{ "busy", "free", 1500 },
	{ "busy", "free", 10000 },
	{ "2 busy", "2 free", 10000 },
	{ "stopped", "continues", LIVE_STOPPED_MS },
	{ "slow", "fast", 3000 },
	{ "encoder crashes", NULL, 0 },
	{ "2 encoder crashes", NULL, 0 },
	{ "input ends", NULL, 0 }
};

#define NUM_LIVE_EVENTS	((int)(sizeof(live_events) / sizeof(live_events[0])))
#define LIVE_TURN_MS	(ASK_MS + 2)

static ssize_t
live_read_(int fd, void *buf, size_t len)
{
	const ssize_t	n = read(fd, buf, len);

	live.num_relayed += 0 < n ? (int)n : 0;

	return (n);
}

static void
live_expect_(int is_right, const char *mistake)
{
	if (!is_right && NULL == live.mistake) {
		live.mistake = mistake;
		script_note("MISTAKE: %s", mistake);
	}
}

static long
live_late_ms_(size_t i)
{
	const long	busy = live.streams[i].busy_since;
	const long	served = live.streams[i].served_at;

	if (!live.streams[i].is_busy || !live.streams[i].is_served)
		return (0);

	return (script_now() - (busy < served ? served : busy));
}

static void
live_log_(int priority, const char *fmt, va_list ap)
{
	const char	*name;
	size_t		 i = 0;

	log_fake_(priority, fmt, ap);
	if (0 == strncmp(fmt, "USR1 signal received: no", 24) ||
	    0 == strncmp(fmt, "HUP signal received", 19))
		live.num_unlogged_signals--;
	if (0 == strncmp(fmt, "encoder exited with code", 24))
		live.num_unlogged_crashes--;
	live_expect_(NULL == strstr(fmt, "cutting the rest") &&
	    NULL == strstr(fmt, "waiting for the next"), "it is no track");
	if (0 != strcmp(fmt, "stream: %s: too far behind the input"))
		return;
	name = strstr(script_trace() + strlen(script_trace()) - 48,
	    "stream: second");
	i = NULL != name;
	live_expect_(LAG_MS <= live_late_ms_(i),
	    "a stream was left out that isn't late");
	live.streams[i].is_left_out = 1;
}

static void
live_end_track_(size_t i, uint32_t answer)
{
	const int	has_played = SENDER_ENDED == answer &&
			    1000 <= script_now() - live.streams[i].served_at;

	live.streams[i].has_input = live.streams[i].is_left_out = 0;
	live.streams[i].is_served = 0;
	streams[i].due = 0;
	answer_with_(i, answer, (uint32_t)has_played, sizeof(streams[i].due));
}

static void
live_take_title_(size_t i, const char *data, size_t len)
{
	mdata_t md = mdata_unpack(data, len);

	ck_assert_ptr_ne(md, NULL);
	live.streams[i].last_title = atoi(&mdata_get_title(md)[1]);
	mdata_destroy(&md);
}

static void
live_start_(size_t i, struct imsg *msg)
{
	const size_t	no_title = sizeof(long long) + 1;
	struct ibuf	data;

	script_int_eq(close(imsg_get_fd(msg)), 0);
	live_expect_(live.streams[i].is_connected &&
	    !live.streams[i].has_input, "a second input, or no connection");
	script_int_eq(imsg_get_ibuf(msg, &data), 0);
	if (no_title < ibuf_size(&data))
		live_take_title_(i, (char *)ibuf_data(&data) + no_title,
		    ibuf_size(&data) - no_title);
	live.streams[i].has_input = 1;
}

static void
live_note_encoder_(size_t i)
{
	if (streams[i].num_encoders == live.streams[i].num_encoders)
		return;
	live_expect_(script_now() + LIVE_STOPPED_MS >=
	    live.streams[i].may_start_at, "a stream starts too often");
	if (0 < live.streams[i].num_encoders)
		live.streams[i].may_start_at = script_now() + PAUSE_MS;
	live.streams[i].num_encoders = streams[i].num_encoders;
	live.streams[i].is_served = 1;
	live.streams[i].served_at = script_now();
}

static void
live_look_at_stream_(size_t i)
{
	struct imsgbuf	*const peer = &streams[i].peer;
	struct pollfd	 fds = { peer->fd, POLLIN, 0 };
	struct imsg	 msg;
	struct ibuf	 data;

	while (!live.streams[i].is_busy && 0 <= peer->fd &&
	    1 == poll(&fds, 1, 0) && 0 < imsgbuf_read(peer)) {
		while (1 == imsgbuf_get(peer, &msg)) {
			if (SENDER_LIVE == imsg_get_type(&msg))
				live_start_(i, &msg);
			else if (SENDER_ASK == imsg_get_type(&msg))
				answer_(i, SENDER_ON_TIME, 0);
			else if (SENDER_SKIP == imsg_get_type(&msg) &&
			    live.streams[i].has_input)
				live_end_track_(i, SENDER_ENDED);
			else if (SENDER_METADATA == imsg_get_type(&msg)) {
				script_int_eq(imsg_get_ibuf(&msg, &data), 0);
				live_take_title_(i, ibuf_data(&data),
				    ibuf_size(&data));
			}
			imsg_free(&msg);
		}
	}
	if (live.is_ending && live.streams[i].has_input &&
	    !live.streams[i].is_busy && 0 > streams[i].raw_input)
		live_end_track_(i, SENDER_ENDED);
}

static void
live_check_stream_(size_t i)
{
	live_expect_(live.streams[i].is_left_out ||
	    LAG_MS + 2 * LIVE_TURN_MS >= live_late_ms_(i),
	    "a stuck stream isn't left out");
	if (!live.streams[i].is_connected || live.streams[i].is_served ||
	    live.streams[i].is_busy || is_stopped || live.is_ending ||
	    NULL == strstr(script_trace(), "streaming: ") ||
	    script_now() < live.streams[i].may_start_at)
		live.streams[i].could_start_since = -1;
	else if (0 > live.streams[i].could_start_since)
		live.streams[i].could_start_since = script_now();
	else
		live_expect_(LIVE_TURN_MS >= script_now() -
		    live.streams[i].could_start_since,
		    "a stream doesn't start");
}

static void
live_look_(void)
{
	size_t	i;

	look_at_worker_();
	for (i = 0; i < num_streams; i++) {
		live_note_encoder_(i);
		live_look_at_stream_(i);
		live_check_stream_(i);
	}
}

static void
live_check_(void)
{
	size_t	i;

	live.is_checked = 1;
	if (live.is_ending) {
		live_expect_(0, "it doesn't end");
		return;
	}
	live_expect_(0 == live.num_unlogged_signals, "USR1 or HUP was lost");
	live_expect_(0 == live.num_unlogged_crashes, "a warning is missing");
	for (i = 0; i < num_streams; i++) {
		if (live.streams[i].has_gone)
			continue;
		live_expect_(live.streams[i].has_input,
		    "a stream was left out");
		live_expect_(streams[i].num_read == num_written,
		    "raw audio was lost");
		live_expect_(live.streams[i].last_title ==
		    live.last_asked_title, "a stream has an old title");
	}
}

static int
live_act_as_stream_(size_t i, const char *what)
{
	if (live.streams[i].has_gone)
		return (1);
	if (0 < i && 0 == strcmp(what, "hang-up")) {
		if (live.streams[i].is_connected)
			return (1);
		live.streams[i].has_gone = 1;
		hang_up_one_(i);
		return (1);
	}
	if (0 == strcmp(what, "connected")) {
		if (!live.streams[i].is_connected)
			answer_(i, SENDER_CONNECTED, 0);
		live.streams[i].is_connected = 1;
	} else if (0 == strcmp(what, "lost")) {
		if (!live.streams[i].has_input || live.streams[i].is_busy)
			return (1);
		live.streams[i].is_connected = 0;
		live_end_track_(i, SENDER_LOST);
	} else if (0 == strcmp(what, "encoder crashes")) {
		if (!live.streams[i].has_input || live.streams[i].is_busy ||
		    live.is_ending)
			return (1);
		live.num_unlogged_crashes++;
		if (0 <= streams[i].raw_input)
			(void)act_as_stream_(i, "encoder closes");
		(void)act_as_stream_(i, "encoder ends");
		live_end_track_(i, SENDER_ENDED);
	} else if (0 == strcmp(what, "busy")) {
		if (!live.streams[i].is_busy &&
		    script_now() != live.streams[i].free_since)
			live.streams[i].busy_since = script_now();
		live.streams[i].is_busy = streams[i].encoder_stops = 1;
		stop_reading_(i);
	} else if (0 == strcmp(what, "free")) {
		if (live.streams[i].is_busy)
			read_again_(i);
		live.streams[i].is_busy = streams[i].encoder_stops = 0;
		live.streams[i].free_since = script_now();
	} else
		return (0);

	return (1);
}

static void
live_act_(const char *what)
{
	const size_t	i = stream_of_(what);

	if (live_act_as_stream_(i, &what[strlen(marks[i])]))
		return;
	if (0 == strcmp(what, "check"))
		live_check_();
	else if (0 == strcmp(what, "input ends")) {
		if (live.is_ending)
			return;
		live.is_ending = 1;
		act_(what);
		act_("decoder ends");
		act_("encoder ends");
		act_("2 encoder ends");
	} else if (0 == strcmp(what, "goes on")) {
		if (0 > raw_output)
			return;
		live_expect_(live.num_relayed == num_written, "the input waits");
		write_raw_();
		script_later(raw_ms, "goes on");
	} else {
		live.num_unlogged_signals += 0 == strcmp(what, "USR1") ||
		    0 == strcmp(what, "HUP");
		if (0 == strcmp(what, "answer") && MDATA_SONGINFO == request &&
		    script_now() == answer_at)
			live.last_asked_title = num_queries;
		act_(what);
	}
}

static const struct script	 live_end = {
	live_act_, live_look_, hang_up_
};

static long
add_live_event_(int number)
{
	const int	event = number % NUM_LIVE_EVENTS;
	const long	at = MOMENT_MS / 2 + number / NUM_LIVE_EVENTS *
			    MOMENT_MS;

	add_step_(at, live_events[event].what);
	if (NULL != live_events[event].then)
		add_step_(at + live_events[event].ms, live_events[event].then);

	return (at + live_events[event].ms);
}

static void
try_live_pair_(int first, int second)
{
	long	over, other;
	int	ret;

	memset(pair, 0, sizeof(pair));
	pair_len = 0;
	add_step_(0, "connected");
	add_step_(1200, "2 connected");
	over = add_live_event_(first);
	other = add_live_event_(second);
	over = (over < other ? other : over) + PAUSE_MS + SETTLE_MS;
	add_step_(over, "check");
	add_step_(over, "hang-up");

	memset(&live, 0, sizeof(live));
	live.streams[0].could_start_since = -1;
	live.streams[1].could_start_since = -1;
	query_ms = 1000;
	ret = run_with_(&live_end, pair);
	live_expect_(live.is_ending || live.is_checked, "ezstream has ended");
	ck_assert_msg(NULL == live.mistake, "%s:\n%s", live.mistake,
	    script_trace());
	ck_assert_int_eq(ret, 0);
	if (!is_stopped)
		ck_assert_int_eq(finished_status, live.is_ending ? 0 : -1);
}

START_TEST(test_intake_live_event_pairs)
{
	const int	all = NUM_LIVE_EVENTS * NUM_MOMENTS;
	int		first, second, num_fds = open_fds_();

	use_live_("ff");
	if (live_setups[_i].is_queried)
		use_queries_(NULL, 1000);
	raw_ms = 600;
	relay_libc.read = live_read_;
	log_libc.vsyslog = live_log_;
	for (first = 0; first < all; first++) {
		for (second = first - first % NUM_LIVE_EVENTS; second < all;
		    second++)
			try_live_pair_(first, second);
	}
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

static void
add_others_(TCase *tc_intake)
{
	tcase_add_test(tc_intake, test_intake_reports);
	tcase_add_test(tc_intake, test_intake_playlist);
	tcase_add_test(tc_intake, test_intake_shuffle);
	tcase_add_test(tc_intake, test_intake_rel_to_list);
	tcase_add_test(tc_intake, test_intake_nothing_to_play);
	tcase_add_test(tc_intake, test_intake_playlist_program);
	tcase_add_test(tc_intake, test_intake_first_connection_fails);
	tcase_add_test(tc_intake, test_intake_playlist_program_lost);
	tcase_add_test(tc_intake, test_intake_encoder);
	tcase_add_test(tc_intake, test_intake_encoder_reads_files);
	tcase_add_test(tc_intake, test_intake_encoder_reads_files_fails);
	tcase_add_test(tc_intake, test_intake_encoder_not_started);
	tcase_add_test(tc_intake, test_intake_decoder_skipped);
	tcase_add_test(tc_intake, test_intake_encoder_ends_first);
	tcase_add_test(tc_intake, test_intake_encoder_fails);
	tcase_add_test(tc_intake, test_intake_tags);
	tcase_add_test(tc_intake, test_intake_tags_time_out);
	tcase_add_test(tc_intake, test_intake_tags_fail);
	tcase_add_test(tc_intake, test_intake_tags_not_confined);
	tcase_add_test(tc_intake, test_intake_tags_skipped);
	tcase_add_test(tc_intake, test_intake_tags_resolved);
	tcase_add_test(tc_intake, test_intake_encoder_cut_off);
	tcase_add_test(tc_intake, test_intake_decoder_unreadable);
	tcase_add_test(tc_intake, test_intake_decodes_meanwhile);
	tcase_add_test(tc_intake, test_intake_file);
	tcase_add_test(tc_intake, test_intake_usr1);
	tcase_add_test(tc_intake, test_intake_usr1_meanwhile);
	tcase_add_test(tc_intake, test_intake_usr1_not_opened);
	tcase_add_test(tc_intake, test_intake_hup);
	tcase_add_test(tc_intake, test_intake_hup_removed);
	tcase_add_test(tc_intake, test_intake_usr2);
	tcase_add_test(tc_intake, test_intake_interval);
	tcase_add_test(tc_intake, test_intake_interval_0);
	tcase_add_test(tc_intake, test_intake_never_blocks);
	tcase_add_test(tc_intake, test_intake_newest_title);
	tcase_add_test(tc_intake, test_intake_stdin);
	tcase_add_test(tc_intake, test_intake_stdin_metadata);
	tcase_add_test(tc_intake, test_intake_poll_fails);
	tcase_add_test(tc_intake, test_intake_refused_messages);
	tcase_add_test(tc_intake, test_intake_streams_refused_messages);
	tcase_add_test(tc_intake, test_intake_stdin_closed);
	tcase_add_test(tc_intake, test_intake_stdin_lost_meanwhile);
	tcase_add_test(tc_intake, test_intake_errors);
	tcase_add_test(tc_intake, test_intake_gives_up_while_playing);
	tcase_add_test(tc_intake, test_intake_file_missing);
	tcase_add_test(tc_intake, test_intake_named);
	tcase_add_test(tc_intake, test_intake_normalizes_metadata);
	tcase_add_test(tc_intake, test_intake_refused);
	tcase_add_loop_test(tc_intake, test_intake_ends_at_once, 0, 10);
	tcase_add_test(tc_intake, test_intake_ends_without_time);
	tcase_add_test(tc_intake, test_intake_ends_at_once_forever);
	tcase_add_test(tc_intake, test_intake_ends_at_once_last);
	tcase_add_test(tc_intake, test_intake_ends_at_once_streams);
	tcase_add_test(tc_intake, test_intake_long_metadata);
	tcase_add_test(tc_intake, test_intake_alone);
	tcase_add_test(tc_intake, test_intake_invalid);
	tcase_add_test(tc_intake, test_intake_slow_files);
	tcase_add_test(tc_intake, test_intake_lets_codec_go);
	tcase_add_test(tc_intake, test_intake_lets_query_go);
	tcase_add_test(tc_intake, test_intake_query_leaves_job);
	tcase_add_test(tc_intake, test_intake_usr1_at_once);
	tcase_add_test(tc_intake, test_intake_worker_stopped);
	tcase_add_test(tc_intake, test_intake_worker_gone);
	tcase_add_test(tc_intake, test_intake_worker_errs);
	tcase_add_test(tc_intake, test_intake_descriptor_lost);
	tcase_add_test(tc_intake, test_intake_streams);
	tcase_add_test(tc_intake, test_intake_streams_shorter);
	tcase_add_test(tc_intake, test_intake_kinds);
	tcase_add_loop_test(tc_intake, test_intake_kinds_three_lengths, 0, 2);
	tcase_add_loop_test(tc_intake, test_intake_kinds_return, 0, 3);
	tcase_add_loop_test(tc_intake, test_intake_kinds_start_late, 0, 3);
	tcase_add_loop_test(tc_intake, test_intake_kinds_start_late_pause, 0,
	    2);
	tcase_add_loop_test(tc_intake, test_intake_kinds_start_late_through, 0,
	    2);
	tcase_add_test(tc_intake, test_intake_kinds_start_late_fails);
	tcase_add_test(tc_intake, test_intake_kinds_start_late_dropped);
	tcase_add_loop_test(tc_intake, test_intake_kinds_late, 0, 2);
	tcase_add_test(tc_intake, test_intake_kinds_all_late);
	tcase_add_test(tc_intake, test_intake_kinds_late_alone);
	tcase_add_test(tc_intake, test_intake_kinds_slow_start);
	tcase_add_test(tc_intake, test_intake_kinds_late_next_to_another);
	tcase_add_test(tc_intake, test_intake_streams_encoder_hangs);
	tcase_add_test(tc_intake, test_intake_streams_encoder_slow);
	tcase_add_test(tc_intake, test_intake_streams_encoder_or_server);
	tcase_add_test(tc_intake, test_intake_streams_encoder_hangs_at_end);
	tcase_add_test(tc_intake, test_intake_streams_server_late_after_end);
	tcase_add_loop_test(tc_intake, test_intake_kinds_encoder_hangs_alone,
	    0, 2);
	tcase_add_test(tc_intake, test_intake_kinds_no_encoder_hangs);
	tcase_add_test(tc_intake, test_intake_kinds_no_decoder);
	tcase_add_test(tc_intake, test_intake_kinds_encoder_fails);
	tcase_add_test(tc_intake, test_intake_kinds_encoder_fails_once);
	tcase_add_test(tc_intake, test_intake_kinds_encoder_fails_meanwhile);
	tcase_add_test(tc_intake, test_intake_kinds_start);
	tcase_add_test(tc_intake, test_intake_streams_start);
	tcase_add_test(tc_intake, test_intake_streams_usr1);
	tcase_add_test(tc_intake, test_intake_streams_lost);
	tcase_add_test(tc_intake, test_intake_streams_all_lost);
	tcase_add_test(tc_intake, test_intake_streams_encoder_ends);
	tcase_add_test(tc_intake, test_intake_streams_one_lags);
	tcase_add_test(tc_intake, test_intake_streams_not_started);
	tcase_add_test(tc_intake, test_intake_streams_left_out);
	tcase_add_test(tc_intake, test_intake_streams_three);
	tcase_add_test(tc_intake, test_intake_streams_let_go);
	tcase_add_test(tc_intake, test_intake_streams_late);
	tcase_add_test(tc_intake, test_intake_streams_on_time);
	tcase_add_test(tc_intake, test_intake_streams_late_slow_files);
	tcase_add_test(tc_intake, test_intake_streams_late_refresh);
	tcase_add_test(tc_intake, test_intake_streams_refresh);
	tcase_add_test(tc_intake, test_intake_streams_newest_title);
	tcase_add_test(tc_intake, test_intake_streams_late_usr1);
	tcase_add_test(tc_intake, test_intake_streams_none_left);
	tcase_add_test(tc_intake, test_intake_streams_late_three);
	tcase_add_test(tc_intake, test_intake_streams_lag);
	tcase_add_test(tc_intake, test_intake_streams_lag_all);
	tcase_add_test(tc_intake, test_intake_streams_need);
	tcase_add_test(tc_intake, test_intake_streams_need_three);
	tcase_add_test(tc_intake, test_intake_streams_gone);
	tcase_add_test(tc_intake, test_intake_streams_gone_at_start);
	tcase_add_test(tc_intake, test_intake_streams_rest);
	tcase_add_loop_test(tc_intake, test_intake_streams_rest_followed, 0,
	    NUM_LAST_TRACKS);
	tcase_add_test(tc_intake, test_intake_streams_rest_three);
	tcase_add_test(tc_intake, test_intake_streams_rest_program);
	tcase_add_loop_test(tc_intake, test_intake_streams_rest_meanwhile, 0,
	    (int)(sizeof(meanwhiles) / sizeof(meanwhiles[0])));
	tcase_add_test(tc_intake, test_intake_streams_rest_reread);
	tcase_add_test(tc_intake, test_intake_streams_rest_query_program);
	tcase_add_test(tc_intake, test_intake_streams_rest_join);
	tcase_add_test(tc_intake, test_intake_streams_rest_query);
	tcase_add_test(tc_intake, test_intake_streams_rest_encoder_ends);
	tcase_add_test(tc_intake, test_intake_streams_byte_rate);
	tcase_add_test(tc_intake, test_intake_streams_byte_rate_changes);
	tcase_add_test(tc_intake, test_intake_streams_byte_rate_not_told);
	tcase_add_test(tc_intake, test_intake_streams_byte_rate_mixed);
	tcase_add_test(tc_intake, test_intake_streams_lead);
	tcase_add_test(tc_intake, test_intake_streams_lead_start);
	tcase_add_test(tc_intake, test_intake_streams_lead_reach);
	tcase_add_test(tc_intake, test_intake_streams_lead_short);
	tcase_add_test(tc_intake, test_intake_streams_lead_short_in_vain);
	tcase_add_test(tc_intake, test_intake_streams_join);
	tcase_add_loop_test(tc_intake, test_intake_streams_join_where, 0, 9);
	tcase_add_test(tc_intake, test_intake_streams_join_pause);
	tcase_add_test(tc_intake, test_intake_streams_join_unknown);
	tcase_add_test(tc_intake, test_intake_streams_join_reach);
	tcase_add_test(tc_intake, test_intake_streams_join_other_rates);
	tcase_add_test(tc_intake, test_intake_streams_join_fails);
	tcase_add_test(tc_intake, test_intake_streams_join_dropped);
	tcase_add_test(tc_intake, test_intake_streams_join_gone);
	tcase_add_test(tc_intake, test_intake_streams_join_query);
	tcase_add_test(tc_intake, test_intake_streams_join_rest);
	tcase_add_test(tc_intake, test_intake_streams_join_alone);
	tcase_add_test(tc_intake, test_intake_streams_join_alone_first);
	tcase_add_test(tc_intake, test_intake_streams_join_alone_not);
	tcase_add_test(tc_intake, test_intake_streams_join_ends);
	tcase_add_test(tc_intake, test_intake_streams_join_next_track);
	tcase_add_test(tc_intake, test_intake_streams_join_tags);
	tcase_add_test(tc_intake, test_intake_streams_join_both);
	tcase_add_test(tc_intake, test_intake_streams_join_at_start);
	tcase_add_test(tc_intake, test_intake_live);
	tcase_add_test(tc_intake, test_intake_stdin_copied);
	tcase_add_test(tc_intake, test_intake_live_returns);
	tcase_add_test(tc_intake, test_intake_live_stuck);
	tcase_add_test(tc_intake, test_intake_live_full);
	tcase_add_test(tc_intake, test_intake_live_encoder_fails);
	tcase_add_test(tc_intake, test_intake_live_no_encoder_works);
	tcase_add_test(tc_intake, test_intake_live_no_encoder_works_for_two);
	tcase_add_test(tc_intake, test_intake_live_gone);
	tcase_add_test(tc_intake, test_intake_live_encoders_write_nothing);
	tcase_add_test(tc_intake, test_intake_live_fails_then_full);
	tcase_add_test(tc_intake, test_intake_live_ends_too_early);
	tcase_add_test(tc_intake, test_intake_live_fails);
	tcase_add_test(tc_intake, test_intake_live_metadata);
	tcase_add_test(tc_intake, test_intake_live_signals);
	tcase_add_test(tc_intake, test_intake_streams_cut_off);
	tcase_add_test(tc_intake, test_intake_streams_usr2);
	tcase_add_test(tc_intake, test_intake_streams_give_up);
	tcase_add_test(tc_intake, test_intake_streams_end_unread);
	tcase_add_test(tc_intake, test_intake_every_setup_has_a_part);
}

Suite *
intake_suite(void)
{
	Suite	*s;
	TCase	*tc_intake;
	int	 i;

	s = suite_create("Intake");

	tc_intake = tcase_create("Intake");
	tcase_add_checked_fixture(tc_intake, setup_checked, teardown_checked);
	tcase_set_timeout(tc_intake, TEST_TIMEOUT_S);
	if (1 == PART)
		add_others_(tc_intake);
	for (i = 0; i < NUM_LIVE_SETUPS; i++)
		if (PART == live_setups[i].part)
			tcase_add_loop_test(tc_intake,
			    test_intake_live_event_pairs, i, i + 1);
	for (i = 0; i < NUM_SETUPS; i++)
		if (PART == setups[i].part)
			tcase_add_loop_test(tc_intake, test_intake_event_pairs,
			    i, i + 1);
	suite_add_tcase(s, tc_intake);

	return (s);
}

void
setup_checked(void)
{
	char	path[] = BUILDDIR "/" PREFIX "?.raw", letter;
	int	fd;

	if (0 > cfg_init() || 0 > log_init("check_intake"))
		ck_abort_msg("setup_checked failed");
	ck_assert_ptr_ne(realpath(BUILDDIR, real), NULL);
	(void)strlcat(real, "/", sizeof(real));
	hooks_capture_log();
	log_libc.vsyslog = log_fake_;
	log_set_verbosity(2);
	(void)signal(SIGPIPE, SIG_IGN);

	saved_libc = intake_libc;
	saved_relay_libc = relay_libc;
	saved_child_libc = child_libc;
	child_libc.imsgbuf_write = write_fake_;
	child_libc.nanosleep = sleep_fake_;
	is_refusing = 0;
	intake_libc.clock_gettime = clock_fake_;
	intake_libc.poll = poll_fake_;

	for (letter = 'a'; letter <= 'j'; letter++) {
		path[strlen(path) - 5] = letter;
		write_file_(path, &letter, 1);
	}
	write_file_(BUILDDIR "/" PREFIX "stdin", "stdin", 5);
	(void)mkdir(DIRECTORY, 0700);
	fd = open(BUILDDIR "/" PREFIX "stdin", O_RDONLY);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(dup2(fd, STDIN_FILENO), STDIN_FILENO);
	ck_assert_int_eq(close(fd), 0);

	(void)cfg_stream_list_get(cfg_get_streams(), CFG_DEFAULT);
	intake = cfg_intake_list_get(cfg_get_intakes(), CFG_DEFAULT);
	use_("playlist", LIST, "yes");
	picks = "";
	pick_ms = query_ms = raw_ms = tags_ms = 0;
	tags_status = 0;
	memset(codec_ms, 0, sizeof(codec_ms));
	num_streams = 1;
	encoder_status = 0;
	failed_query = 0;
	fails_on = 0;
	leaves_job = 0;
	answers = 0;
	clock_ms = 0;
	names = "ALTS";
	spaces = "";
	refuses = stops_after = -1;
	is_lasting = is_silent = hides_raw_audio = 0;
	is_live = loses_stdin = num_stdin_errors = 0;
	live_writer = -1;
	decoder_status = 0;
	raw_burst = 1;
}

void
teardown_checked(void)
{
	char	path[] = BUILDDIR "/" PREFIX "?.raw", letter;

	intake_libc = saved_libc;
	relay_libc = saved_relay_libc;
	child_libc = saved_child_libc;
	for (letter = 'a'; letter <= 'j'; letter++) {
		path[strlen(path) - 5] = letter;
		(void)unlink(path);
	}
	(void)unlink(DIRECTORY "/list.m3u");
	(void)unlink(DIRECTORY "/x.raw");
	(void)rmdir(DIRECTORY);
	(void)unlink(BUILDDIR "/" PREFIX "stdin");
	(void)unlink(LIST);
	(void)unlink(TAGGED);
	(void)unlink(LINK);
	log_set_verbosity(0);
	(void)signal(SIGPIPE, SIG_DFL);
	hooks_restore();
	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = intake_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
