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
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "process.h"
#include "streamer.h"
#include "tags.h"
#include "util.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define TAGS_LIMIT_S	50
#define LOG		BUILDDIR "/check_tags-messages"
#define TRACK		BUILDDIR "/check_tags-track.mp3"
#define NOISE		BUILDDIR "/check_tags-noise.ogg"
#define ROLE_ENV	"CHECK_TAGS_ROLE"
#define LENGTH_SIZE	sizeof(int)
/* The message also holds the length, six string markers and a '\0'. */
#define TITLE_MAX	(STREAMER_MSG_MAX - LENGTH_SIZE - 6 - 1)

Suite * tags_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	stand_in_(int, char *[]);
static char *	answer_(const char *, size_t *, int *);
static void	expect_tags_(const char *, int, const char *, size_t);
static void	expect_none_(const char *, int);
static void	expect_logged_(const char *);
static void	write_id3_title_(size_t);
static int	receive_(const void *, size_t, uint32_t, mdata_t *);

static char	*self;

static void
report_log_(int priority, const char *fmt, va_list ap)
{
	FILE	*file = fopen(LOG, "a");

	if (NULL == file)
		abort();
	(void)fprintf(file, "%d: ", priority);
	(void)vfprintf(file, fmt, ap);
	(void)fprintf(file, "\n");
	(void)fclose(file);
}

static int
stand_in_(int argc, char *argv[])
{
	const char	*what = getenv(ROLE_ENV);

	log_libc.vsyslog = report_log_;
	(void)alarm(TAGS_LIMIT_S);
	if (!tags_is_requested(argc, argv))
		return (100);
	if (0 == strcmp(what, "report"))
		log_error("%s, %s, %s%s", argv[0], argv[1], argv[2],
		    hooks_is_null(STDIN_FILENO) ? "" : ", input");
	if (0 == strcmp(what, "no channel"))
		(void)close(PROCESS_PARENT_CHANNEL);
	if (0 == strcmp(what, "no socket"))
		(void)dup2(open("/dev/null", O_RDWR), PROCESS_PARENT_CHANNEL);

	return (tags_run(argv));
}

static char *
answer_(const char *filename, size_t *len, int *status)
{
	struct imsgbuf	 channel;
	struct imsg	 msg;
	char		*data = NULL;
	pid_t		 pid = 0;
	int		 fd, ret, num = 0;

	(void)fflush(NULL);
	fd = tags_start(self, filename, &pid);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_gt((int)pid, 0);
	ck_assert_int_eq(fcntl(fd, F_GETFD), FD_CLOEXEC);
	ck_assert_int_eq(imsgbuf_init(&channel, fd), 0);
	ck_assert_int_eq(imsgbuf_set_maxsize(&channel, STREAMER_MSG_MAX), 0);
	while (0 < (ret = imsgbuf_read(&channel))) {
		while (1 == imsgbuf_get(&channel, &msg)) {
			num++;
			ck_assert_uint_eq(imsg_get_type(&msg), TAGS_ANSWER);
			*len = imsg_get_len(&msg);
			data = calloc(*len + 1, 1);
			ck_assert_ptr_ne(data, NULL);
			if (0 < *len)
				ck_assert_int_eq(imsg_get_data(&msg, data,
				    *len), 0);
			imsg_free(&msg);
		}
	}
	ck_assert_int_eq(ret, 0);
	ck_assert_int_le(num, 1);
	imsgbuf_clear(&channel);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(waitpid(pid, status, 0), pid);

	return (data);
}

static void
expect_tags_(const char *filename, int length, const char *tags, size_t size)
{
	size_t	 len = 0;
	int	 status = -1, found;
	char	*data = answer_(filename, &len, &status);

	ck_assert_int_eq(status, 0);
	ck_assert_ptr_ne(data, NULL);
	ck_assert_uint_eq(len, LENGTH_SIZE + size);
	memcpy(&found, data, sizeof(found));
	ck_assert_int_eq(found, length);
	ck_assert_int_eq(memcmp(&data[LENGTH_SIZE], tags, size), 0);
	free(data);
}

static void
expect_none_(const char *filename, int expected)
{
	size_t	 len = 1;
	int	 status = -1;
	char	*data = answer_(filename, &len, &status);

	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), expected);
	if (0 == expected) {
		ck_assert_ptr_ne(data, NULL);
		ck_assert_uint_eq(len, 0);
	} else
		ck_assert_ptr_eq(data, NULL);
	free(data);
}

static void
expect_logged_(const char *expected)
{
	char	 text[1024];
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
write_id3_title_(size_t len)
{
	const size_t	 frame = len + 1, all = frame + 10;
	const char	 head[] = {
		'I', 'D', '3', 3, 0, 0, (char)(all >> 21 & 127),
		(char)(all >> 14 & 127), (char)(all >> 7 & 127),
		(char)(all & 127), 'T', 'I', 'T', '2', (char)(frame >> 24),
		(char)(frame >> 16), (char)(frame >> 8), (char)frame, 0, 0, 0
	};
	FILE		*file = fopen(TRACK, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_uint_eq(fwrite(head, 1, sizeof(head), file), sizeof(head));
	while (0 < len--)
		(void)fputc('t', file);
	ck_assert_int_eq(fclose(file), 0);
}

static int
receive_(const void *data, size_t len, uint32_t type, mdata_t *tags)
{
	struct imsgbuf	channel, peer;
	int		pair[2], ret;

	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(&channel, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&peer, pair[1]), 0);
	ck_assert_int_eq(imsg_compose(&peer, type, 0, 0, -1, data, len), 1);
	ck_assert_int_eq(imsgbuf_flush(&peer), 0);
	ret = tags_receive(&channel, tags);
	ck_assert_int_eq(close(pair[1]), 0);
	imsgbuf_clear(&peer);
	imsgbuf_clear(&channel);
	ck_assert_int_eq(close(pair[0]), 0);

	return (ret);
}

START_TEST(test_tags_requested)
{
	char	 name[] = "ezstream", tags[] = "-T", other[] = "-c";
	char	 text[] = "text";
	char	*argv[5];

	argv[0] = name;
	argv[1] = tags;
	argv[2] = argv[3] = text;
	argv[4] = NULL;
	ck_assert_int_eq(tags_is_requested(3, argv), 1);
	ck_assert_int_eq(tags_is_requested(1, argv), 0);
	ck_assert_int_eq(tags_is_requested(2, argv), 0);
	ck_assert_int_eq(tags_is_requested(4, argv), 0);
	argv[1] = other;
	ck_assert_int_eq(tags_is_requested(3, argv), 0);
}
END_TEST

/*
 * Another version of ezstream may send these bytes. If they change, TAGS_ANSWER
 * has to change, too.
 */
START_TEST(test_tags_answer)
{
	const char	all[] = "\0\0\1test artist\0\1test album\0"
			    "\1test title\0";
	const char	spaces[] = "\0\0\1  test  artist  \0"
			    "\1  test  album  \0\1  test  title  \0";
	const char	artist[] = "\0\0\1test artist\0\0\0";
	const char	none[] = "\0\0\0\0\0";

	ck_assert_int_eq(TAGS_ANSWER, 1);
	expect_tags_(SRCDIR "/test01-artist+album+title.ogg", 1, all,
	    sizeof(all));
	expect_tags_(SRCDIR "/test02-whitespace.ogg", 1, spaces,
	    sizeof(spaces));
	expect_tags_(SRCDIR "/test12-artist.ogg", 1, artist, sizeof(artist));
	expect_tags_(SRCDIR "/test16-nometa.ogg", 1, none, sizeof(none));
	expect_logged_("");
}
END_TEST

START_TEST(test_tags_none)
{
	FILE	*file = fopen(NOISE, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fputs("not audio\n", file), 0);
	ck_assert_int_eq(fclose(file), 0);
	expect_none_(NOISE, 0);
	expect_logged_("");
}
END_TEST

START_TEST(test_tags_too_long)
{
	size_t	 len = 0;
	int	 status = -1;
	char	*data;

	write_id3_title_(TITLE_MAX);
	data = answer_(TRACK, &len, &status);
	ck_assert_int_eq(status, 0);
	ck_assert_ptr_ne(data, NULL);
	ck_assert_uint_eq(len, STREAMER_MSG_MAX);
	ck_assert_uint_eq(strspn(&data[LENGTH_SIZE + 5], "t"), TITLE_MAX);
	free(data);

	write_id3_title_(TITLE_MAX + 1);
	expect_none_(TRACK, 1);
	expect_logged_("");
}
END_TEST

START_TEST(test_tags_receive)
{
	const char	*strings[6] = {
		NULL, NULL, "artist", NULL, "title", NULL
	};
	size_t		 len;
	char		*data = hooks_pack(&len, 7, strings);
	mdata_t 	 tags = NULL;

	ck_assert_int_eq(receive_(data, len, TAGS_ANSWER, &tags), 1);
	ck_assert_ptr_ne(tags, NULL);
	ck_assert_str_eq(mdata_get_artist(tags), "artist");
	ck_assert_str_eq(mdata_get_title(tags), "title");
	ck_assert_int_eq(mdata_get_length(tags), 7);
	mdata_destroy(&tags);
	ck_assert_int_eq(receive_(NULL, 0, TAGS_ANSWER, &tags), 1);
	ck_assert_ptr_eq(tags, NULL);

	ck_assert_int_eq(receive_(data, len, TAGS_ANSWER + 1, &tags), -1);
	ck_assert_ptr_eq(tags, NULL);
	ck_assert_int_eq(receive_(data, len - 1, TAGS_ANSWER, &tags), -1);
	ck_assert_ptr_eq(tags, NULL);
	free(data);
}
END_TEST

START_TEST(test_tags_receive_in_pieces)
{
	char		noise[IMSG_HEADER_SIZE], whole[IMSG_HEADER_SIZE + 1];
	const size_t	rest = IMSG_HEADER_SIZE - 7;
	struct imsgbuf	channel, peer;
	mdata_t 	tags;
	int		pair[2], i;

	memset(noise, 'x', sizeof(noise));
	for (i = 0; i < 3; i++) {
		ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
		ck_assert_int_eq(imsgbuf_init(&channel, pair[0]), 0);
		ck_assert_int_eq(imsgbuf_init(&peer, pair[1]), 0);
		ck_assert_int_eq(imsg_compose(&peer, TAGS_ANSWER, 0, 0, -1,
		    NULL, 0), 1);
		ck_assert_int_eq(imsgbuf_flush(&peer), 0);
		ck_assert_int_eq((int)read(pair[0], whole, sizeof(whole)),
		    (int)IMSG_HEADER_SIZE);
		ck_assert_int_eq((int)write(pair[1], whole, 7), 7);
		ck_assert_int_eq(tags_receive(&channel, &tags), 0);
		ck_assert_ptr_eq(tags, NULL);
		if (1 == i)
			ck_assert_int_eq(shutdown(pair[1], SHUT_WR), 0);
		else
			ck_assert_int_eq((int)write(pair[1], 0 == i ?
			    &whole[7] : noise, rest), (int)rest);
		ck_assert_int_eq(tags_receive(&channel, &tags),
		    0 == i ? 1 : -1);
		ck_assert_ptr_eq(tags, NULL);
		imsgbuf_clear(&peer);
		imsgbuf_clear(&channel);
		ck_assert_int_eq(close(pair[0]), 0);
		ck_assert_int_eq(close(pair[1]), 0);
	}
}
END_TEST

START_TEST(test_tags_start)
{
	ck_assert_int_eq(setenv(ROLE_ENV, "report", 1), 0);
	expect_none_("-T", 0);
	expect_logged_("3: ezstream: tags, -T, -T\n");
}
END_TEST

START_TEST(test_tags_start_logged)
{
	char	 expected[4096];
	char	*path = util_shellquote(self);
	pid_t	 pid = 0;
	int	 fd;

	log_set_verbosity(3);
	(void)fflush(NULL);
	fd = tags_start(self, "it's", &pid);
	ck_assert_int_ge(fd, 0);
	(void)snprintf(expected, sizeof(expected),
	    "started tags process %ld: %s '-T' 'it'\\''s'", (long)pid, path);
	free(path);
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_DEBUG);
	ck_assert_int_eq(close(fd), 0);
	ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
}
END_TEST

START_TEST(test_tags_start_fails)
{
	const int	fd = hooks_next_fd();
	pid_t		pid = 7;

	log_set_verbosity(3);
	errno = 0;
	ck_assert_int_eq(tags_start(BUILDDIR "/nonexistent", TRACK, &pid),
	    -1);
	ck_assert_int_eq(errno, ENOENT);
	ck_assert_int_eq((int)pid, 7);
	ck_assert_int_eq(hooks_next_fd(), fd);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	expect_logged_("");
}
END_TEST

START_TEST(test_tags_by_hand)
{
	const char	*roles[] = { "no channel", "no socket" };
	size_t		 i;

	for (i = 0; i < 2; i++) {
		(void)unlink(LOG);
		ck_assert_int_eq(setenv(ROLE_ENV, roles[i], 1), 0);
		expect_none_(SRCDIR "/test01-artist+album+title.ogg", 1);
		expect_logged_("3: -T: only ezstream itself uses this"
		    " option\n");
	}
}
END_TEST

Suite *
tags_suite(void)
{
	Suite	*s;
	TCase	*tc_tags;

	s = suite_create("Tags");

	tc_tags = tcase_create("Tags");
	tcase_add_checked_fixture(tc_tags, setup_checked, teardown_checked);
	tcase_set_timeout(tc_tags, TEST_TIMEOUT_S);
	tcase_add_test(tc_tags, test_tags_requested);
	tcase_add_test(tc_tags, test_tags_answer);
	tcase_add_test(tc_tags, test_tags_none);
	tcase_add_test(tc_tags, test_tags_too_long);
	tcase_add_test(tc_tags, test_tags_receive);
	tcase_add_test(tc_tags, test_tags_receive_in_pieces);
	tcase_add_test(tc_tags, test_tags_start);
	tcase_add_test(tc_tags, test_tags_start_logged);
	tcase_add_test(tc_tags, test_tags_start_fails);
	tcase_add_test(tc_tags, test_tags_by_hand);
	suite_add_tcase(s, tc_tags);

	return (s);
}

void
setup_checked(void)
{
	(void)unlink(LOG);
	if (0 > setenv(ROLE_ENV, "", 1))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
}

void
teardown_checked(void)
{
	log_set_verbosity(0);
	hooks_restore();
	(void)unlink(LOG);
	(void)unlink(TRACK);
	(void)unlink(NOISE);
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
	s = tags_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
