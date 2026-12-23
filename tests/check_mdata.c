#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <sys/stat.h>

#include <check.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "util.h"
#include "util_private.h"
#include "xalloc.h"

#include "hooks.h"

Suite * mdata_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static int	answer_(enum mdata_request, const char *, int);
static void	describe_(const char *);
static void	expect_command_(const char *, enum mdata_request, const char *,
		    const char *);
static void	write_id3_frame_(FILE *, const char *, char);

mdata_t md;

START_TEST(test_mdata_md)
{
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_ptr_eq(mdata_get_name(md), NULL);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);
	ck_assert_int_eq(mdata_get_length(md), -1);
}
END_TEST

START_TEST(test_mdata_parse_file)
{
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/nonexistent"), -1);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_ptr_eq(mdata_get_name(md), NULL);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_str_eq(mdata_get_filename(md), SRCDIR "/test01-artist+album+title.ogg");
	ck_assert_str_eq(mdata_get_name(md), "test01-artist+album+title");
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_str_eq(mdata_get_title(md), "test title");
	ck_assert_str_eq(mdata_get_songinfo(md), "test artist - test title - test album");
	ck_assert_int_eq(mdata_get_length(md), 1);

	mdata_set_normalize_strings(md, 1);
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test02-whitespace.ogg"), 0);
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_str_eq(mdata_get_title(md), "test title");
	mdata_set_normalize_strings(md, 0);
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test02-whitespace.ogg"), 0);
	ck_assert_str_eq(mdata_get_artist(md), "  test  artist  ");
	ck_assert_str_eq(mdata_get_album(md), "  test  album  ");
	ck_assert_str_eq(mdata_get_title(md), "  test  title  ");

	mdata_set_normalize_strings(md, 1);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test11-artist+album.ogg"), 0);
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_str_eq(mdata_get_songinfo(md), "test artist - test album");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test13-album+title.ogg"), 0);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_str_eq(mdata_get_title(md), "test title");
	ck_assert_str_eq(mdata_get_songinfo(md), "test title - test album");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test12-artist.ogg"), 0);
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_str_eq(mdata_get_songinfo(md), "test artist");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test14-album.ogg"), 0);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_str_eq(mdata_get_songinfo(md), "test album");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test15-title.ogg"), 0);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_str_eq(mdata_get_title(md), "test title");
	ck_assert_str_eq(mdata_get_songinfo(md), "test title");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test16-nometa.ogg"), 0);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/.test17ogg"), 0);
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test18-emptymeta.ogg"), 0);
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test19-onlywhitespace.ogg"), 0);
	ck_assert_str_eq(mdata_get_artist(md), "");
	ck_assert_str_eq(mdata_get_album(md), "");
	ck_assert_str_eq(mdata_get_title(md), "");
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);
}
END_TEST

START_TEST(test_mdata_parse_file_unreadable)
{
	const char	*start = SRCDIR "/nonexistent: ";
	int		 fd;

	ck_assert_int_eq(mdata_parse_file(md,
	    SRCDIR "/test01-artist+album+title.ogg"), 0);

	hooks_capture_log();
	fd = hooks_next_fd();
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/nonexistent"), -1);
	ck_assert_ptr_ne(hooks_logged(), NULL);
	ck_assert_int_eq(strncmp(hooks_logged(), start, strlen(start)), 0);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(hooks_next_fd(), fd);
	ck_assert_str_eq(mdata_get_filename(md),
	    SRCDIR "/test01-artist+album+title.ogg");
	ck_assert_str_eq(mdata_get_title(md), "test title");
	ck_assert_int_eq(mdata_get_length(md), 1);
}
END_TEST

static void
write_id3_frame_(FILE *fp, const char *id, char fill)
{
	int	i;

	ck_assert_int_eq(fprintf(fp, "%s%c%c%c%c%c%c%c", id, 0, 0, 0, 51, 0, 0,
	    0), 11);
	for (i = 0; i < 50; i++)
		ck_assert_int_eq(fputc(fill, fp), fill);
}

START_TEST(test_mdata_parse_file_long_tags)
{
	const char	*path = BUILDDIR "/check_mdata-long.mp3";
	const char	*songinfo;
	FILE		*fp;
	int		 fd;

	fd = hooks_next_fd();
	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	ck_assert_int_eq(fprintf(fp, "ID3%c%c%c%c%c%c%c", 3, 0, 0, 0, 0, 1,
	    3 * 61 - 128), 10);
	write_id3_frame_(fp, "TPE1", 'a');
	write_id3_frame_(fp, "TIT2", 't');
	write_id3_frame_(fp, "TALB", 'b');
	ck_assert_int_eq(fclose(fp), 0);

	ck_assert_int_eq(mdata_parse_file(md, path), 0);
	songinfo = mdata_get_songinfo(md);
	ck_assert_ptr_ne(songinfo, NULL);
	ck_assert_uint_eq(strlen(songinfo), 3 * 50 + 2 * 3);
	ck_assert_uint_eq(strspn(songinfo, "a"), 50);
	ck_assert_int_eq(strncmp(songinfo + 50, " - ", 3), 0);
	ck_assert_uint_eq(strspn(songinfo + 53, "t"), 50);
	ck_assert_int_eq(strncmp(songinfo + 103, " - ", 3), 0);
	ck_assert_uint_eq(strspn(songinfo + 106, "b"), 50);
	ck_assert_int_eq(hooks_next_fd(), fd);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_mdata_parse_file_invalid)
{
	const char	*extensions[] = { "ogg", "flac", "opus", "m4a", "xyz" };
	char		 path[PATH_MAX];
	char		 logged[PATH_MAX + 64];
	size_t		 i;
	int		 fd;

	hooks_capture_log();
	log_set_verbosity(2);
	fd = hooks_next_fd();
	for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
		FILE	*fp;

		ck_assert_int_lt(snprintf(path, sizeof(path),
		    BUILDDIR "/check_mdata-invalid.%s", extensions[i]),
		    (int)sizeof(path));
		fp = fopen(path, "w");
		ck_assert_ptr_ne(fp, NULL);
		ck_assert_int_ge(fputs("not audio\n", fp), 0);
		ck_assert_int_eq(fclose(fp), 0);

		ck_assert_int_eq(mdata_parse_file(md, path), 0);
		ck_assert_str_eq(mdata_get_name(md), "check_mdata-invalid");
		ck_assert_str_eq(mdata_get_songinfo(md), "check_mdata-invalid");
		ck_assert_ptr_eq(mdata_get_artist(md), NULL);
		ck_assert_ptr_eq(mdata_get_album(md), NULL);
		ck_assert_ptr_eq(mdata_get_title(md), NULL);
		ck_assert_int_eq(mdata_get_length(md), -1);
		(void)snprintf(logged, sizeof(logged),
		    "%s: unable to extract metadata", path);
		ck_assert_str_eq(hooks_logged(), logged);
		ck_assert_int_eq(hooks_logged_priority(), LOG_INFO);
		ck_assert_int_eq(unlink(path), 0);
	}
	ck_assert_int_eq(hooks_next_fd(), fd);
	log_set_verbosity(0);
}
END_TEST

static int
answer_(enum mdata_request request, const char *line, int status)
{
	return (mdata_set_answer(md, "program", request, line, status));
}

/* What a metadata program knows about a track. */
static void
describe_(const char *filename)
{
	mdata_set_unknown(md, filename);
	ck_assert_int_eq(answer_(MDATA_ARTIST, "  artist  \n", 0), 0);
	ck_assert_int_eq(answer_(MDATA_ALBUM, "  album  \n", 0), 0);
	ck_assert_int_eq(answer_(MDATA_TITLE, "  title  \n", 0), 0);
	ck_assert_int_eq(answer_(MDATA_SONGINFO, "  songinfo  \n", 0), 0);
}

START_TEST(test_mdata_set_answer)
{
	hooks_capture_log();
	ck_assert_int_eq(mdata_parse_file(md,
	    SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(mdata_get_length(md), 1);
	mdata_set_unknown(md, "/music/a.ogg");
	ck_assert_str_eq(mdata_get_filename(md), "/music/a.ogg");
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);
	ck_assert_int_eq(mdata_get_length(md), -1);

	describe_(NULL);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
	ck_assert_str_eq(mdata_get_album(md), "  album  ");
	ck_assert_str_eq(mdata_get_title(md), "  title  ");
	ck_assert_str_eq(mdata_get_songinfo(md), "  songinfo  ");

	mdata_set_normalize_strings(md, 1);
	describe_(NULL);
	ck_assert_str_eq(mdata_get_artist(md), "artist");
	ck_assert_str_eq(mdata_get_album(md), "album");
	ck_assert_str_eq(mdata_get_title(md), "title");
	ck_assert_str_eq(mdata_get_songinfo(md), "songinfo");

	ck_assert_int_eq(answer_(MDATA_ARTIST, "crlf\r\n", 0), 0);
	ck_assert_int_eq(answer_(MDATA_ALBUM, "no end", 0), 0);
	ck_assert_int_eq(answer_(MDATA_TITLE, "", 0), 0);
	ck_assert_int_eq(answer_(MDATA_SONGINFO, "\n", 0), 0);
	ck_assert_str_eq(mdata_get_artist(md), "crlf");
	ck_assert_str_eq(mdata_get_album(md), "no end");
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_mdata_set_answer_long)
{
	char	line[BUFSIZ];

	hooks_capture_log();
	memset(line, 'A', sizeof(line));
	line[BUFSIZ - 2] = '\n';
	line[BUFSIZ - 1] = '\0';
	ck_assert_int_eq(answer_(MDATA_ARTIST, line, 0), 0);
	ck_assert_uint_eq(strlen(mdata_get_artist(md)), BUFSIZ - 2);
	line[BUFSIZ - 2] = '\0';
	ck_assert_int_eq(answer_(MDATA_ARTIST, line, 0), 0);
	ck_assert_uint_eq(strlen(mdata_get_artist(md)), BUFSIZ - 2);
	ck_assert_ptr_eq(hooks_logged(), NULL);

	line[BUFSIZ - 2] = 'A';
	ck_assert_int_eq(answer_(MDATA_ARTIST, line, 0), 0);
	ck_assert_str_eq(hooks_logged(),
	    "metadata output truncated: program artist");
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
	ck_assert_uint_eq(strlen(mdata_get_artist(md)), BUFSIZ - 1);
	ck_assert_uint_eq(strspn(mdata_get_artist(md), "A"), BUFSIZ - 1);
	ck_assert_int_eq(answer_(MDATA_SONGINFO, line, 0), 0);
	ck_assert_str_eq(hooks_logged(), "metadata output truncated: program");
}
END_TEST

START_TEST(test_mdata_set_answer_failed)
{
	hooks_capture_log();
	describe_(NULL);
	ck_assert_int_eq(answer_(MDATA_TITLE, "new\n", system("exit 3")), -1);
	ck_assert_str_eq(hooks_logged(), "program: exited with error code 3");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(mdata_get_title(md), "  title  ");
}
END_TEST

static void
expect_command_(const char *program, enum mdata_request request,
    const char *real, const char *args)
{
	char	 expected[PATH_MAX + 16];
	char	*command = mdata_build_cmd(program, request);

	(void)snprintf(expected, sizeof(expected), "'%s'%s", real, args);
	ck_assert_str_eq(command, expected);
	xfree(command);
}

START_TEST(test_mdata_build_cmd)
{
	const char	*path = BUILDDIR "/check_mdata-a program.sh";
	char		 real[PATH_MAX];
	FILE		*file;

	hooks_capture_log();
	file = fopen(path, "w");
	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert_int_eq(chmod(path, 0700), 0);
	ck_assert_ptr_ne(realpath(path, real), NULL);
	expect_command_(path, MDATA_ARTIST, real, " artist");
	expect_command_(path, MDATA_ALBUM, real, " album");
	expect_command_(path, MDATA_TITLE, real, " title");
	expect_command_(path, MDATA_SONGINFO, real, "");
	ck_assert_ptr_eq(hooks_logged(), NULL);

	ck_assert_int_eq(chmod(path, 0777), 0);
	ck_assert_ptr_eq(mdata_build_cmd(path, MDATA_ARTIST), NULL);
	ck_assert_ptr_ne(hooks_logged(), NULL);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_mdata_format)
{
	char	 xs[2 * BUFSIZ];
	char	 format[sizeof("@t@") + sizeof(xs)];
	char	 expected[sizeof("test title") + sizeof(xs)];
	char	*track;
	char	*str;

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	str = mdata_format(md, "@a@/@b@/@t@/@s@");
	ck_assert_str_eq(str,
	    "test artist/test album/test title"
	    "/test artist - test title - test album");
	xfree(str);
	track = util_char2utf8(SRCDIR "/test01-artist+album+title.ogg");
	str = mdata_format(md, "@T@");
	ck_assert_str_eq(str, track);
	xfree(str);
	xfree(track);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test12-artist.ogg"), 0);
	str = mdata_format(md, "@a@/@b@/@t@/@s@");
	ck_assert_str_eq(str, "test artist///test artist");
	xfree(str);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test15-title.ogg"), 0);
	str = mdata_format(md, "@a@/@b@/@t@/@s@");
	ck_assert_str_eq(str, "//test title/test title");
	xfree(str);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test16-nometa.ogg"), 0);
	str = mdata_format(md, "@a@/@b@/@t@/@s@");
	ck_assert_str_eq(str, "///");
	xfree(str);

	describe_("/music/a.ogg");
	str = mdata_format(md, "@a@/@b@/@t@/@T@/@s@");
	ck_assert_str_eq(str,
	    "  artist  /  album  /  title  //music/a.ogg/  songinfo  ");
	xfree(str);

	str = mdata_format(md, "@T@ @T@");
	ck_assert_str_eq(str, "/music/a.ogg /music/a.ogg");
	xfree(str);

	describe_(NULL);
	str = mdata_format(md, "@a@/@b@/@t@/@T@/@s@");
	ck_assert_str_eq(str, "  artist  /  album  /  title  //  songinfo  ");
	xfree(str);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test15-title.ogg"), 0);

	memset(xs, 'x', sizeof(xs) - 1);
	xs[sizeof(xs) - 1] = '\0';
	(void)snprintf(format, sizeof(format), "@t@%s", xs);
	(void)snprintf(expected, sizeof(expected), "test title%s", xs);
	str = mdata_format(md, format);
	ck_assert_uint_eq(strlen(str), strlen(expected));
	ck_assert_str_eq(str, expected);
	xfree(str);
}
END_TEST

START_TEST(test_mdata_format_track_charset)
{
	const char	*track = "/music/caf\xe9.ogg";
#ifdef HAVE_ICONV
	const char	*from_latin1 = "/music/caf\xc3\xa9.ogg caf\xc3\xa9";
	const char	*from_invalid = "/music/caf?.ogg caf?";
#else
	const char	*from_latin1 = "/music/caf\xe9.ogg caf\xe9";
	const char	*from_invalid = "/music/caf\xe9.ogg caf\xe9";
#endif
	char		*str;

	describe_(track);
	ck_assert_str_eq(mdata_get_filename(md), track);

	hooks_codeset("ISO-8859-1");
	str = mdata_format(md, "@T@ @n@");
	ck_assert_str_eq(str, from_latin1);
	xfree(str);

	hooks_codeset("UTF-8");
	str = mdata_format(md, "@T@ @n@");
	ck_assert_str_eq(str, from_invalid);
	xfree(str);
}
END_TEST

START_TEST(test_mdata_format_name)
{
	char	*str;

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	str = mdata_format(md, "@n@");
	ck_assert_str_eq(str, "test01-artist+album+title");
	xfree(str);

	describe_("/music/a.b.ogg");
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	str = mdata_format(md, "@n@|@n@");
	ck_assert_str_eq(str, "a.b|a.b");
	xfree(str);

	describe_("a");
	str = mdata_format(md, "@n@");
	ck_assert_str_eq(str, "a");
	xfree(str);

	describe_("/music/.ogg");
	str = mdata_format(md, "[@n@]");
	ck_assert_str_eq(str, "[]");
	xfree(str);

	describe_(NULL);
	str = mdata_format(md, "[@n@]");
	ck_assert_str_eq(str, "[]");
	xfree(str);
}
END_TEST

static mdata_t
unpack_(int length, const char *const strings[6])
{
	size_t	 len, again_len;
	char	*data = hooks_pack(&len, length, strings), *again;
	mdata_t  copy = mdata_unpack(data, len);

	ck_assert_ptr_ne(copy, NULL);
	ck_assert_int_eq(mdata_get_length(copy), length);
	again = mdata_pack(copy, &again_len);
	ck_assert_uint_eq(again_len, len);
	ck_assert_int_eq(memcmp(again, data, len), 0);
	xfree(again);
	free(data);

	return (copy);
}

START_TEST(test_mdata_pack)
{
	const char *const	 all[] = {
		"/dir/file.ogg", "Name", "Artist", "Album", "Title", "Info"
	};
	const char *const	 empty[] = { "", "", "", "", "", "" };
	const char *const	 none[] = {
		NULL, NULL, NULL, NULL, NULL, NULL
	};
	mdata_t 		 copy;

	copy = unpack_(42, all);
	ck_assert_str_eq(mdata_get_filename(copy), "/dir/file.ogg");
	ck_assert_str_eq(mdata_get_name(copy), "Name");
	ck_assert_str_eq(mdata_get_artist(copy), "Artist");
	ck_assert_str_eq(mdata_get_album(copy), "Album");
	ck_assert_str_eq(mdata_get_title(copy), "Title");
	ck_assert_str_eq(mdata_get_songinfo(copy), "Info");
	mdata_destroy(&copy);

	copy = unpack_(0, empty);
	ck_assert_str_eq(mdata_get_filename(copy), "");
	ck_assert_str_eq(mdata_get_songinfo(copy), "");
	mdata_destroy(&copy);

	copy = unpack_(-1, none);
	ck_assert_ptr_eq(mdata_get_filename(copy), NULL);
	ck_assert_ptr_eq(mdata_get_name(copy), NULL);
	ck_assert_ptr_eq(mdata_get_artist(copy), NULL);
	ck_assert_ptr_eq(mdata_get_album(copy), NULL);
	ck_assert_ptr_eq(mdata_get_title(copy), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(copy), NULL);
	mdata_destroy(&copy);
}
END_TEST

START_TEST(test_mdata_unpack_damaged)
{
	const char *const	 strings[] = {
		"/dir/file.ogg", NULL, "Artist", "Album", "Title", "Info"
	};
	char			*data, *start;
	size_t			 len, i;

	data = hooks_pack(&len, 1, strings);
	ck_assert_ptr_eq(mdata_unpack(data, 0), NULL);
	for (i = 1; i < len; i++) {
		start = xmalloc(i);
		memcpy(start, data, i);
		ck_assert_ptr_eq(mdata_unpack(start, i), NULL);
		xfree(start);
	}
	data = xreallocarray(data, len + 1, 1);
	data[len] = '\0';
	ck_assert_ptr_eq(mdata_unpack(data, len + 1), NULL);
	data[sizeof(int)] = 2;
	ck_assert_ptr_eq(mdata_unpack(data, len), NULL);
	xfree(data);
}
END_TEST

Suite *
mdata_suite(void)
{
	Suite	*s;
	TCase	*tc_mdata;

	s = suite_create("MData");

	tc_mdata = tcase_create("MData");
	tcase_add_checked_fixture(tc_mdata, setup_checked, teardown_checked);
	tcase_add_test(tc_mdata, test_mdata_pack);
	tcase_add_test(tc_mdata, test_mdata_unpack_damaged);
	tcase_add_test(tc_mdata, test_mdata_md);
	tcase_add_test(tc_mdata, test_mdata_parse_file);
	tcase_add_test(tc_mdata, test_mdata_parse_file_unreadable);
	tcase_add_test(tc_mdata, test_mdata_parse_file_long_tags);
	tcase_add_test(tc_mdata, test_mdata_parse_file_invalid);
	tcase_add_test(tc_mdata, test_mdata_set_answer);
	tcase_add_test(tc_mdata, test_mdata_set_answer_long);
	tcase_add_test(tc_mdata, test_mdata_set_answer_failed);
	tcase_add_test(tc_mdata, test_mdata_build_cmd);
	tcase_add_test(tc_mdata, test_mdata_format);
	tcase_add_test(tc_mdata, test_mdata_format_track_charset);
	tcase_add_test(tc_mdata, test_mdata_format_name);
	suite_add_tcase(s, tc_mdata);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_mdata", NULL) ||
	    0 < log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	md = mdata_create();
	ck_assert_ptr_ne(md, NULL);
	hooks_trust_environment();
	hooks_codeset("UTF-8");
}

void
teardown_checked(void)
{
	hooks_restore();
	mdata_destroy(&md);
	mdata_destroy(&md);
	ck_assert_ptr_eq(md, NULL);

	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = mdata_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
