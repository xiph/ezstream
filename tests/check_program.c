#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "playlist.h"
#include "program.h"
#include "streamer.h"
#include "tags.h"
#include "xalloc.h"

#include "hooks.h"

#define NUM_FDS 	64

Suite * program_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static struct programs	 programs;
static struct program	*decoder;
static struct program	*encoder;
static struct program	*query;
static struct imsgbuf	 channel;
static struct imsgbuf	 worker;
static int		 num_fds;

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static int
expect_request_(uint32_t type, uint32_t id, const void *data, size_t len)
{
	struct imsg	msg;
	struct ibuf	content;
	int		fd;

	ck_assert_int_eq(imsgbuf_flush(&channel), 0);
	while (1 != imsgbuf_get(&worker, &msg))
		ck_assert_int_eq(imsgbuf_read(&worker), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), type);
	ck_assert_uint_eq(imsg_get_id(&msg), id);
	if (0 == len)
		ck_assert_int_eq(imsg_get_ibuf(&msg, &content), -1);
	else {
		ck_assert_int_eq(imsg_get_ibuf(&msg, &content), 0);
		ck_assert_uint_eq(ibuf_size(&content), len);
		ck_assert_int_eq(memcmp(ibuf_data(&content), data, len), 0);
	}
	fd = imsg_get_fd(&msg);
	imsg_free(&msg);

	return (fd);
}

static void
answer_(uint32_t type, uint32_t id, int fd, const void *data, size_t len)
{
	ck_assert_int_eq(imsg_compose(&worker, type, id, 0, fd, data, len),
	    1);
	ck_assert_int_eq(imsgbuf_flush(&worker), 0);
}

static int
start_(const char *command)
{
	int	fds[2];

	ck_assert_int_eq(pipe(fds), 0);
	answer_(STREAMER_STARTED, 0, fds[0], command, strlen(command) + 1);
	ck_assert_int_eq(program_receive(&programs), 1);

	return (fds[1]);
}

static void
end_(enum streamer_kind kind, int status)
{
	answer_(STREAMER_ENDED, kind, -1, &status, sizeof(status));
	ck_assert_int_eq(program_receive(&programs), 1);
}

static void
write_(int fd, const char *text, size_t len)
{
	ck_assert_int_eq((int)write(fd, text, len), (int)len);
}

START_TEST(test_program_query)
{
	int	output;

	program_ask_metadata(&programs, MDATA_TITLE);
	ck_assert_int_eq(query->state, PROGRAM_ASKED);
	ck_assert_int_eq(program_is_done(query), 0);
	ck_assert_ptr_eq(program_line(query), NULL);
	ck_assert_int_eq(expect_request_(STREAMER_METADATA, MDATA_TITLE, NULL,
	    0), -1);
	output = start_("meta title");
	ck_assert_int_eq(query->state, PROGRAM_RUNNING);
	ck_assert_str_eq(query->command, "meta title");
	ck_assert_str_eq(hooks_logged(), "running command: meta title");
	ck_assert_int_eq(hooks_logged_priority(), LOG_DEBUG);
	write_(output, "a ", 2);
	program_read(query);
	ck_assert_int_ge(query->output, 0);
	write_(output, "b\nc\n", 4);
	program_read(query);
	ck_assert_int_eq(query->output, -1);
	ck_assert_int_eq(program_is_done(query), 0);
	ck_assert_ptr_eq(program_line(query), NULL);
	end_(STREAMER_QUERY, 768);
	ck_assert_int_eq(query->state, PROGRAM_ENDED);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_str_eq(program_line(query), "a b\n");
	ck_assert_int_eq(query->status, 768);
	ck_assert_int_eq(close(output), 0);

	program_ask_playlist(&programs);
	ck_assert_int_eq(program_is_done(query), 0);
	ck_assert_int_eq(expect_request_(STREAMER_PLAYLIST, 0, NULL, 0), -1);
	output = start_("pick");
	end_(STREAMER_QUERY, 0);
	ck_assert_int_eq(program_is_done(query), 0);
	write_(output, "last", 4);
	program_read(query);
	ck_assert_int_eq(program_is_done(query), 0);
	ck_assert_int_eq(close(output), 0);
	program_read(query);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_str_eq(program_line(query), "last");
	ck_assert_int_eq(query->status, 0);
}
END_TEST

/* A line ends at its size at the latest, and a '\0' doesn't hide its end. */
START_TEST(test_program_query_lines)
{
	const size_t	sizes[] = { MDATA_LINE_SIZE, PLAYLIST_LINE_SIZE };
	char		text[MDATA_LINE_SIZE + PLAYLIST_LINE_SIZE];
	int		output, i;

	for (i = 0; i < 2; i++) {
		memset(text, 'x', sizeof(text));
		if (0 == i)
			program_ask_metadata(&programs, MDATA_ARTIST);
		else
			program_ask_playlist(&programs);
		output = start_("query");
		write_(output, "ab", 2);
		program_read(query);
		write_(output, text, sizes[i]);
		program_read(query);
		ck_assert_int_eq(query->output, -1);
		end_(STREAMER_QUERY, 0);
		ck_assert_uint_eq(strlen(program_line(query)), sizes[i] - 1);
		ck_assert_int_eq(close(output), 0);

		text[sizes[i] - 2] = '\n';
		if (0 == i)
			program_ask_metadata(&programs, MDATA_ARTIST);
		else
			program_ask_playlist(&programs);
		output = start_("query");
		write_(output, text, sizes[i]);
		program_read(query);
		end_(STREAMER_QUERY, 0);
		ck_assert_uint_eq(strlen(program_line(query)), sizes[i] - 1);
		ck_assert_int_eq(program_line(query)[sizes[i] - 2], '\n');
		ck_assert_int_eq(close(output), 0);
	}

	program_ask_playlist(&programs);
	output = start_("query");
	write_(output, "\0x\n", 3);
	program_read(query);
	ck_assert_int_eq(query->output, -1);
	ck_assert_int_eq(close(output), 0);
}
END_TEST

START_TEST(test_program_query_unreadable)
{
	int	write_only = open("/dev/null", O_WRONLY);

	program_ask_playlist(&programs);
	ck_assert_int_ge(write_only, 0);
	answer_(STREAMER_STARTED, 0, write_only, "pick", 5);
	ck_assert_int_eq(program_receive(&programs), 1);
	program_read(query);
	ck_assert_int_eq(strncmp(hooks_logged(), "pick: output read error: ",
	    25), 0);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	end_(STREAMER_QUERY, 0);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_ptr_eq(program_line(query), NULL);
}
END_TEST

START_TEST(test_program_reencode)
{
	const char	*strings[6] = { "/a.ogg", NULL, NULL, NULL, "t", NULL };
	char		*data;
	size_t		 len;
	mdata_t 	 md;
	int		 outputs[2], input[2], fd;
	char		 c;

	data = hooks_pack(&len, -1, strings);
	md = mdata_unpack(data, len);
	ck_assert_int_eq(program_ask_decoder(&programs, md, -1), 0);
	ck_assert_int_eq(expect_request_(STREAMER_DECODE, 0, data, len), -1);
	ck_assert_int_eq(decoder->state, PROGRAM_ASKED);
	ck_assert_int_eq(encoder->state, PROGRAM_NONE);
	outputs[0] = start_("decoder");
	ck_assert_int_eq(decoder->state, PROGRAM_RUNNING);
	ck_assert_int_ge(decoder->output, 0);
	ck_assert_str_eq(hooks_logged(), "running command: decoder");
	ck_assert_int_eq(hooks_logged_priority(), LOG_INFO);

	ck_assert_int_eq(pipe(input), 0);
	ck_assert_int_eq(program_ask_encoder(&programs, 0, md, input[0]), 0);
	fd = expect_request_(STREAMER_ENCODE, 0, data, len);
	write_(input[1], "x", 1);
	ck_assert_int_eq((int)read(fd, &c, 1), 1);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(close(input[1]), 0);
	ck_assert_int_eq(encoder->state, PROGRAM_ASKED);
	outputs[1] = start_("encoder");
	ck_assert_int_eq(encoder->state, PROGRAM_RUNNING);
	ck_assert_int_ge(encoder->output, 0);
	ck_assert_str_eq(hooks_logged(), "running command: encoder");
	ck_assert_int_eq(hooks_logged_priority(), LOG_INFO);

	program_ask_playlist(&programs);
	end_(STREAMER_DECODER, 0);
	ck_assert_int_eq(decoder->state, PROGRAM_ENDED);
	ck_assert_int_eq(encoder->state, PROGRAM_RUNNING);
	ck_assert_int_eq(query->state, PROGRAM_ASKED);
	end_(STREAMER_ENCODER, 0);
	ck_assert_int_eq(encoder->state, PROGRAM_ENDED);
	ck_assert_int_eq(close(outputs[0]), 0);
	ck_assert_int_eq(close(outputs[1]), 0);

	ck_assert_int_eq(program_ask_encoder(&programs, 0, md, -1), 0);
	mdata_destroy(&md);
	ck_assert_int_eq(expect_request_(STREAMER_PLAYLIST, 0, NULL, 0), -1);
	ck_assert_int_eq(expect_request_(STREAMER_ENCODE, 0, data, len), -1);
	free(data);
}
END_TEST

START_TEST(test_program_live)
{
	const char	*strings[6] = { NULL };
	char		*data;
	size_t		 len;
	mdata_t 	 md = mdata_create();
	int		 input[2], fd;
	char		 c;

	data = hooks_pack(&len, -1, strings);
	ck_assert_int_eq(pipe(input), 0);
	ck_assert_int_eq(program_ask_decoder(&programs, md, input[0]), 0);
	mdata_destroy(&md);
	fd = expect_request_(STREAMER_DECODE, 0, data, len);
	write_(input[1], "x", 1);
	ck_assert_int_eq((int)read(fd, &c, 1), 1);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(close(input[1]), 0);
	ck_assert_int_eq(decoder->state, PROGRAM_ASKED);
	free(data);
}
END_TEST

START_TEST(test_program_encoders)
{
	const char	*commands[] = { "one", "two", "three" };
	const int	 order[] = { 1, 2, 0 };
	const char	*strings[6] = { "/a.ogg", NULL, NULL, NULL, "t", NULL };
	char		*data;
	size_t		 len, i;
	mdata_t 	 md;
	int		 outputs[3], n;

	data = hooks_pack(&len, -1, strings);
	md = mdata_unpack(data, len);
	for (i = 0; i < 3; i++) {
		ck_assert_int_eq(program_ask_encoder(&programs, i, md, -1),
		    0);
		ck_assert_int_eq(expect_request_(STREAMER_ENCODE, (uint32_t)i,
		    data, len), -1);
		outputs[i] = start_(commands[i]);
	}
	mdata_destroy(&md);
	free(data);
	for (n = 0; n < 3; n++) {
		ck_assert_int_eq(encoder[order[n]].state, PROGRAM_RUNNING);
		end_((enum streamer_kind)(STREAMER_ENCODER + order[n]),
		    order[n] * 256);
		ck_assert_int_eq(encoder[order[n]].state, PROGRAM_ENDED);
	}
	for (i = 0; i < 3; i++) {
		ck_assert_str_eq(encoder[i].command, commands[i]);
		ck_assert_int_eq(encoder[i].status, (int)i * 256);
		ck_assert_int_eq(close(outputs[i]), 0);
	}
	ck_assert_int_eq(decoder->state, PROGRAM_NONE);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
}
END_TEST

START_TEST(test_program_reencode_long_metadata)
{
	const char	*strings[6] = { "/a.ogg", NULL, NULL, NULL, "", NULL };
	char		*data, *title;
	size_t		 empty, len;
	mdata_t 	 md;
	int		 more, input[2];

	data = hooks_pack(&empty, -1, strings);
	free(data);
	title = xcalloc(STREAMER_MSG_MAX + 1, sizeof(char));
	memset(title, 't', STREAMER_MSG_MAX - empty);
	strings[4] = title;
	for (more = 0; more < 2; more++) {
		title[STREAMER_MSG_MAX - empty] = more ? 't' : '\0';
		data = hooks_pack(&len, -1, strings);
		ck_assert_uint_eq(len, STREAMER_MSG_MAX + (size_t)more);
		md = mdata_unpack(data, len);
		free(data);
		ck_assert_int_eq(program_ask_decoder(&programs, md, -1),
		    more ? -1 : 0);
		ck_assert_int_eq(program_ask_encoder(&programs, 0, md, -1),
		    more ? -1 : 0);
		ck_assert_int_eq(encoder->state, PROGRAM_ASKED);
		if (more) {
			ck_assert_int_eq(pipe(input), 0);
			ck_assert_int_eq(program_ask_encoder(&programs, 0, md,
			    input[0]), -1);
			ck_assert_int_eq(fcntl(input[0], F_GETFD), -1);
			ck_assert_int_eq(close(input[1]), 0);
		}
		mdata_destroy(&md);
	}
	xfree(title);
	ck_assert_str_eq(hooks_logged(), "cannot reencode: /a.ogg: metadata"
	    " longer than 1048576 bytes");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}
END_TEST

START_TEST(test_program_not_started)
{
	char	expected[128];

	program_ask_playlist(&programs);
	answer_(STREAMER_REFUSED, 0, -1, NULL, 0);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_ptr_eq(program_line(query), NULL);

	program_ask_playlist(&programs);
	answer_(STREAMER_FAILED, EAGAIN, -1, "pick", 5);
	ck_assert_int_eq(program_receive(&programs), 1);
	(void)snprintf(expected, sizeof(expected), "execution error: pick: %s",
	    strerror(EAGAIN));
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(program_is_done(query), 1);
}
END_TEST

START_TEST(test_program_is_asking)
{
	int	output;

	ck_assert_int_eq(program_is_asking(&programs), 0);
	program_ask_metadata(&programs, MDATA_ARTIST);
	ck_assert_int_eq(program_is_asking(&programs), 1);
	output = start_("meta");
	ck_assert_int_eq(program_is_asking(&programs), 0);
	program_ask_playlist(&programs);
	ck_assert_int_eq(program_is_asking(&programs), 1);
	answer_(STREAMER_REFUSED, 0, -1, NULL, 0);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(program_is_asking(&programs), 0);
	ck_assert_int_eq(close(output), 0);
}
END_TEST

START_TEST(test_program_let_go)
{
	int	output[2];

	program_ask_metadata(&programs, MDATA_ARTIST);
	output[0] = start_("old");
	program_forget(query);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
	ck_assert_int_eq(query->output, -1);
	ck_assert_ptr_eq(query->command, NULL);
	end_(STREAMER_QUERY, 256);
	ck_assert_int_eq(query->state, PROGRAM_NONE);

	program_ask_metadata(&programs, MDATA_ARTIST);
	end_(STREAMER_QUERY, 256);
	ck_assert_int_eq(query->state, PROGRAM_ASKED);
	output[1] = start_("new");
	ck_assert_int_eq(query->state, PROGRAM_RUNNING);
	ck_assert_str_eq(query->command, "new");
	ck_assert_int_eq(query->status, 0);
	ck_assert_int_eq(close(output[0]), 0);
	ck_assert_int_eq(close(output[1]), 0);
}
END_TEST

/* A long answer doesn't fit into the channel at once, so a child sends it. */
static pid_t
send_long_(int fd, const char *data, size_t len)
{
	struct imsgbuf	peer;
	pid_t		pid;

	(void)fflush(NULL);
	pid = fork();
	if (0 != pid)
		return (pid);
	if (0 > imsgbuf_init(&peer, fd) ||
	    0 > imsgbuf_set_maxsize(&peer, STREAMER_MSG_MAX) ||
	    1 != imsg_compose(&peer, TAGS_ANSWER, 0, 0, -1, data, len) ||
	    0 > imsgbuf_flush(&peer))
		_exit(1);
	_exit(0);
}

static int
start_tags_(void)
{
	int	pair[2];

	program_ask_tags(&programs, "/a.ogg");
	ck_assert_int_eq(program_is_asking(&programs), 1);
	ck_assert_int_eq(expect_request_(STREAMER_TAGS, 0, "/a.ogg", 7), -1);
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	answer_(STREAMER_STARTED, 0, pair[0], "/a.ogg", 7);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(query->state, PROGRAM_RUNNING);
	ck_assert_int_eq(program_is_done(query), 0);

	return (pair[1]);
}

static void
send_tags_(int fd, uint32_t type, const void *data, size_t len)
{
	struct imsgbuf	peer;

	ck_assert_int_eq(imsgbuf_init(&peer, fd), 0);
	ck_assert_int_eq(imsgbuf_set_maxsize(&peer, STREAMER_MSG_MAX), 0);
	ck_assert_int_eq(imsg_compose(&peer, type, 0, 0, -1, data, len), 1);
	ck_assert_int_eq(imsgbuf_flush(&peer), 0);
	imsgbuf_clear(&peer);
}

static void
expect_tags_(int status, const char *expected)
{
	char	cause[64] = "untouched";

	end_(STREAMER_QUERY, status);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_int_eq(program_check_tags(query, cause, sizeof(cause)),
	    NULL == expected ? 0 : -1);
	ck_assert_str_eq(cause, NULL == expected ? "untouched" : expected);
}

START_TEST(test_program_tags)
{
	const char	*strings[6] = { "/b", NULL, NULL, NULL, "t", NULL };
	size_t		 len;
	char		*data = hooks_pack(&len, 7, strings);
	int		 fd = start_tags_();

	ck_assert_ptr_eq(query->command, NULL);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	send_tags_(fd, TAGS_ANSWER, data, len);
	program_read(query);
	ck_assert_int_eq(query->output, -1);
	expect_tags_(0, NULL);
	ck_assert_ptr_ne(query->tags, NULL);
	ck_assert_str_eq(mdata_get_title(query->tags), "t");
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	ck_assert_ptr_eq(query->tags, NULL);
	send_tags_(fd, TAGS_ANSWER, NULL, 0);
	program_read(query);
	expect_tags_(0, NULL);
	ck_assert_ptr_eq(query->tags, NULL);
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	send_tags_(fd, TAGS_ANSWER, data, len);
	send_tags_(fd, TAGS_ANSWER + 1, NULL, 0);
	program_read(query);
	expect_tags_(0, NULL);
	ck_assert_str_eq(mdata_get_title(query->tags), "t");
	ck_assert_int_eq(close(fd), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	free(data);
}
END_TEST

START_TEST(test_program_tags_long)
{
	const size_t	 title_len = STREAMER_MSG_MAX - sizeof(int) - 6 - 1;
	const char	*strings[6] = { NULL };
	size_t		 len;
	char		*data, *title = calloc(title_len + 1, 1);
	pid_t		 pid;
	int		 fd, i, status;

	ck_assert_ptr_ne(title, NULL);
	memset(title, 't', title_len);
	strings[4] = title;
	data = hooks_pack(&len, 7, strings);
	ck_assert_uint_eq(len, STREAMER_MSG_MAX);
	fd = start_tags_();
	pid = send_long_(fd, data, len);
	ck_assert_int_gt((int)pid, 0);
	for (i = 0; 0 <= query->output; i++)
		program_read(query);
	ck_assert_int_gt(i, 1);
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert_int_eq(status, 0);
	expect_tags_(0, NULL);
	ck_assert_uint_eq(strlen(mdata_get_title(query->tags)), title_len);
	ck_assert_int_eq(close(fd), 0);
	free(title);
	free(data);
}
END_TEST

START_TEST(test_program_tags_not_confined)
{
	const int	fd = start_tags_();
	char		cause[64] = "untouched";

	ck_assert_int_eq(close(fd), 0);
	program_read(query);
	end_(STREAMER_QUERY, TAGS_NOT_CONFINED << 8);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_int_eq(program_check_tags(query, cause, sizeof(cause)), -2);
	ck_assert_str_eq(cause, "untouched");
}
END_TEST

START_TEST(test_program_tags_fail)
{
	int	fd = start_tags_();

	send_tags_(fd, TAGS_ANSWER, NULL, 0);
	program_read(query);
	expect_tags_(SIGSEGV, "signal 11");
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	send_tags_(fd, TAGS_ANSWER, NULL, 0);
	program_read(query);
	expect_tags_(TAGS_NOT_CONFINED, "signal 2");
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	send_tags_(fd, TAGS_ANSWER, NULL, 0);
	program_read(query);
	expect_tags_(256, "invalid");
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	send_tags_(fd, TAGS_ANSWER + 1, NULL, 0);
	program_read(query);
	ck_assert_int_eq(query->output, -1);
	expect_tags_(0, "invalid");
	ck_assert_int_eq(close(fd), 0);

	fd = start_tags_();
	ck_assert_int_eq(close(fd), 0);
	program_read(query);
	expect_tags_(0, "invalid");

	program_ask_tags(&programs, "/a.ogg");
	answer_(STREAMER_FAILED, EAGAIN, -1, "/a.ogg", 7);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
	expect_tags_(0, strerror(EAGAIN));
	ck_assert_ptr_eq(hooks_logged(), NULL);

	program_ask_metadata(&programs, MDATA_ARTIST);
	answer_(STREAMER_FAILED, EAGAIN, -1, "meta", 5);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(strncmp(hooks_logged(), "execution error: meta: ",
	    23), 0);
}
END_TEST

START_TEST(test_program_let_query_go)
{
	const char	no_tags = 0;
	int		fd = start_tags_();

	program_let_query_go(&programs);
	ck_assert_int_eq(expect_request_(STREAMER_LET_GO, 0, NULL, 0), -1);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
	ck_assert_int_eq(query->output, -1);
	ck_assert_int_eq(program_is_done(query), 1);
	ck_assert_int_eq((int)write(fd, &no_tags, 1), -1);
	ck_assert_int_eq(errno, EPIPE);
	ck_assert_int_eq(close(fd), 0);
}
END_TEST

START_TEST(test_program_let_query_go_unanswered)
{
	const char	no_tags = 0;
	int		pair[2][2], i, output;

	for (i = 0; i < 2; i++) {
		program_ask_tags(&programs, "/a.ogg");
		program_let_query_go(&programs);
		ck_assert_int_eq(program_is_asking(&programs), 0);
		ck_assert_int_eq(expect_request_(STREAMER_TAGS, 0, "/a.ogg",
		    7), -1);
		ck_assert_int_eq(expect_request_(STREAMER_LET_GO, 0, NULL, 0),
		    -1);
	}
	program_ask_metadata(&programs, MDATA_ARTIST);
	for (i = 0; i < 2; i++) {
		ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair[i]),
		    0);
		answer_(STREAMER_STARTED, 0, pair[i][0], "/a.ogg", 7);
		end_(STREAMER_QUERY, 256);
		ck_assert_int_eq(query->state, PROGRAM_ASKED);
		ck_assert_int_eq((int)write(pair[i][1], &no_tags, 1), -1);
		ck_assert_int_eq(errno, EPIPE);
		ck_assert_int_eq(close(pair[i][1]), 0);
	}
	output = start_("meta");
	ck_assert_int_eq(query->state, PROGRAM_RUNNING);
	ck_assert_str_eq(query->command, "meta");
	ck_assert_int_eq(close(output), 0);

	program_ask_tags(&programs, "/a.ogg");
	program_let_query_go(&programs);
	program_ask_playlist(&programs);
	answer_(STREAMER_FAILED, EAGAIN, -1, "/a.ogg", 7);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(query->state, PROGRAM_ASKED);
	answer_(STREAMER_REFUSED, 0, -1, NULL, 0);
	ck_assert_int_eq(program_receive(&programs), 1);
	ck_assert_int_eq(query->state, PROGRAM_NONE);
}
END_TEST

START_TEST(test_program_start_without_descriptor)
{
	char	expected[256];

	program_ask_playlist(&programs);
	answer_(STREAMER_STARTED, 0, -1, "pick", 5);
	ck_assert_int_eq(program_receive(&programs), -2);
	(void)snprintf(expected, sizeof(expected), "execution error: pick: %s",
	    strerror(EMFILE));
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(query->output, -1);

	program_ask_tags(&programs, "/a.ogg");
	answer_(STREAMER_STARTED, 0, -1, "/a.ogg", 7);
	ck_assert_int_eq(program_receive(&programs), -2);
	(void)snprintf(expected, sizeof(expected),
	    "/a.ogg: failed to read tags: %s", strerror(EMFILE));
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(query->output, -1);
}
END_TEST

START_TEST(test_program_receive_fails)
{
	const char	no_size[IMSG_HEADER_SIZE] = { 0 };

	ck_assert_int_eq(fcntl(channel.fd, F_SETFL, O_NONBLOCK), 0);
	ck_assert_int_eq(program_receive(&programs), 1);
	write_(worker.fd, no_size, sizeof(no_size));
	ck_assert_int_eq(program_receive(&programs), -1);
}
END_TEST

START_TEST(test_program_worker_gone)
{
	program_ask_playlist(&programs);
	ck_assert_int_eq(imsgbuf_flush(&channel), 0);
	ck_assert_int_eq(shutdown(worker.fd, SHUT_WR), 0);
	ck_assert_int_eq(program_receive(&programs), 0);
	/* Linux reports what nobody has read. */
	imsgbuf_clear(&worker);
	ck_assert_int_eq(close(worker.fd), 0);
	ck_assert_int_eq(program_receive(&programs), 0);
	worker.fd = open("/dev/null", O_RDONLY);
	ck_assert_int_eq(imsgbuf_init(&worker, worker.fd), 0);
}
END_TEST

Suite *
program_suite(void)
{
	Suite	*s;
	TCase	*tc_program;

	s = suite_create("Program");

	tc_program = tcase_create("Program");
	tcase_add_checked_fixture(tc_program, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_program, test_program_query);
	tcase_add_test(tc_program, test_program_query_lines);
	tcase_add_test(tc_program, test_program_query_unreadable);
	tcase_add_test(tc_program, test_program_reencode);
	tcase_add_test(tc_program, test_program_live);
	tcase_add_test(tc_program, test_program_encoders);
	tcase_add_test(tc_program, test_program_reencode_long_metadata);
	tcase_add_test(tc_program, test_program_not_started);
	tcase_add_test(tc_program, test_program_is_asking);
	tcase_add_test(tc_program, test_program_let_go);
	tcase_add_test(tc_program, test_program_tags);
	tcase_add_test(tc_program, test_program_tags_long);
	tcase_add_test(tc_program, test_program_tags_fail);
	tcase_add_test(tc_program, test_program_tags_not_confined);
	tcase_add_test(tc_program, test_program_let_query_go);
	tcase_add_test(tc_program, test_program_let_query_go_unanswered);
	tcase_add_test(tc_program, test_program_start_without_descriptor);
	tcase_add_test(tc_program, test_program_receive_fails);
	tcase_add_test(tc_program, test_program_worker_gone);
	suite_add_tcase(s, tc_program);

	return (s);
}

void
setup_checked(void)
{
	int	pair[2];

	if (0 > cfg_init() || 0 > log_init("check_program"))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_set_verbosity(3);
	(void)signal(SIGPIPE, SIG_IGN);

	num_fds = open_fds_();
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(&channel, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&worker, pair[1]), 0);
	imsgbuf_allow_fdpass(&channel);
	imsgbuf_allow_fdpass(&worker);
	ck_assert_int_eq(imsgbuf_set_maxsize(&channel, STREAMER_MSG_MAX), 0);
	memset(&programs, 0xff, sizeof(programs));
	program_init(&programs, &channel, 3);
	decoder = &programs.kinds[STREAMER_DECODER];
	encoder = &programs.kinds[STREAMER_ENCODER];
	query = &programs.kinds[STREAMER_QUERY];
	ck_assert_int_eq(query->output, -1);
	ck_assert_int_eq(program_is_done(query), 1);
}

void
teardown_checked(void)
{
	program_exit(&programs);
	imsgbuf_clear(&channel);
	imsgbuf_clear(&worker);
	ck_assert_int_eq(close(channel.fd), 0);
	ck_assert_int_eq(close(worker.fd), 0);
	ck_assert_int_eq(open_fds_(), num_fds);
	(void)signal(SIGPIPE, SIG_DFL);
	log_set_verbosity(0);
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

	s = program_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
