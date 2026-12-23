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
#include "programs.h"

Suite * mdata_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	check_run_program_at_(const char *);
static void	write_program_(const char *, const char *);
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

START_TEST(test_mdata_run_program)
{
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/nonexistent",
	    SRCDIR "/test01-artist+album+title.ogg"), -1);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);

	ck_assert_int_eq(mdata_run_program(md,
	    SRCDIR "/test01-artist+album+title.ogg", NULL), -1);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);

	mdata_set_normalize_strings(md, 1);
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_str_eq(mdata_get_filename(md),
	    SRCDIR "/test01-artist+album+title.ogg");
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	ck_assert_str_eq(mdata_get_artist(md), "artist");
	ck_assert_str_eq(mdata_get_album(md), "album");
	ck_assert_str_eq(mdata_get_title(md), "title");
	ck_assert_str_eq(mdata_get_songinfo(md), "songinfo");
	mdata_set_normalize_strings(md, 0);
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_str_eq(mdata_get_filename(md),
	    SRCDIR "/test01-artist+album+title.ogg");
	ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
	ck_assert_str_eq(mdata_get_album(md), "  album  ");
	ck_assert_str_eq(mdata_get_title(md), "  title  ");
	ck_assert_str_eq(mdata_get_songinfo(md), "  songinfo  ");

	mdata_set_normalize_strings(md, 1);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta02-error.sh",
	    NULL), -1);
	ck_assert_str_eq(mdata_get_filename(md),
	    SRCDIR "/test01-artist+album+title.ogg");

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta03-huge.sh",
	    NULL), 0);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta04-kill.sh",
	    NULL), -1);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta05-empty.sh",
	    NULL), 0);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	ck_assert_ptr_eq(mdata_get_artist(md), NULL);
	ck_assert_ptr_eq(mdata_get_album(md), NULL);
	ck_assert_ptr_eq(mdata_get_title(md), NULL);
	ck_assert_ptr_eq(mdata_get_songinfo(md), NULL);

	mdata_set_normalize_strings(md, 0);
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL),
	    0);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
}
END_TEST

START_TEST(test_mdata_run_program_output)
{
	const char	*path = BUILDDIR "/check_mdata-crlf.sh";
	int		 fd;

	ck_assert_int_eq(mdata_parse_file(md,
	    SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(mdata_get_length(md), 1);

	hooks_capture_log();
	fd = hooks_next_fd();
	write_program_(path, "printf '%s\\r\\n' \"${1:-song}\"\n");
	ck_assert_int_eq(mdata_run_program(md, path, NULL), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_str_eq(mdata_get_artist(md), "artist");
	ck_assert_str_eq(mdata_get_album(md), "album");
	ck_assert_str_eq(mdata_get_title(md), "title");
	ck_assert_str_eq(mdata_get_songinfo(md), "song");
	ck_assert_int_eq(mdata_get_length(md), -1);
	ck_assert_int_eq(unlink(path), 0);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta03-huge.sh",
	    NULL), 0);
	ck_assert_str_eq(hooks_logged(), "metadata output truncated: " SRCDIR
	    "/test-meta03-huge.sh");
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
	ck_assert_uint_eq(strlen(mdata_get_songinfo(md)), BUFSIZ - 1);
	ck_assert_uint_eq(strspn(mdata_get_songinfo(md), "A"), BUFSIZ - 1);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_mdata_run_program_long_output)
{
	const char	*path = BUILDDIR "/check_mdata-long.sh";
	const char	*songinfo;
	char		 body[64];
	size_t		 len;

	hooks_capture_log();
	for (len = BUFSIZ - 3; len <= BUFSIZ - 2; len++) {
		(void)snprintf(body, sizeof(body), "printf '%%0%dd\\n' 0\n",
		    (int)len);
		write_program_(path, body);
		ck_assert_int_eq(mdata_run_program(md, path, NULL), 0);
		ck_assert_ptr_eq(hooks_logged(), NULL);
		songinfo = mdata_get_songinfo(md);
		ck_assert_ptr_ne(songinfo, NULL);
		ck_assert_uint_eq(strlen(songinfo), len);
		ck_assert_uint_eq(strspn(songinfo, "0"), len);
	}
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_mdata_run_program_partial_failure)
{
	const char	*args[] = { "artist", "album", "title", "" };
	const char	*path = BUILDDIR "/check_mdata-partial.sh";
	char		 body[128];
	size_t		 i;

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    "/music/a.ogg"), 0);
	for (i = 0; i < sizeof(args) / sizeof(args[0]); i++) {
		(void)snprintf(body, sizeof(body),
		    "echo new\ntest \"${1}\" != \"%s\"\n", args[i]);
		write_program_(path, body);
		ck_assert_int_eq(mdata_run_program(md, path, NULL), -1);
		ck_assert_str_eq(mdata_get_filename(md), "/music/a.ogg");
		ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
		ck_assert_str_eq(mdata_get_album(md), "  album  ");
		ck_assert_str_eq(mdata_get_title(md), "  title  ");
		ck_assert_str_eq(mdata_get_songinfo(md), "  songinfo  ");
	}
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

static void
check_run_program_at_(const char *path)
{
	char	*target;

	(void)unlink(path);
	target = realpath(SRCDIR "/test-meta01.sh", NULL);
	ck_assert_ptr_ne(target, NULL);
	ck_assert_int_eq(symlink(target, path), 0);
	free(target);

	ck_assert_int_eq(mdata_run_program(md, path, NULL), 0);
	ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
	ck_assert_int_eq(unlink(path), 0);
}

START_TEST(test_mdata_run_program_space)
{
	(void)unlink(BUILDDIR "/check_mdata-space dir/meta.sh");
	(void)rmdir(BUILDDIR "/check_mdata-space dir");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_mdata-space dir", 0755), 0);
	check_run_program_at_(BUILDDIR "/check_mdata-space dir/meta.sh");
	ck_assert_int_eq(rmdir(BUILDDIR "/check_mdata-space dir"), 0);
}
END_TEST

START_TEST(test_mdata_run_program_metachar)
{
	(void)unlink(BUILDDIR "/check_mdata-injected");
	check_run_program_at_(BUILDDIR "/check_mdata-meta;touch check_mdata-injected");
	ck_assert_int_ne(access(BUILDDIR "/check_mdata-injected", F_OK), 0);
}
END_TEST

START_TEST(test_mdata_run_program_relative)
{
	check_run_program_at_("check_mdata-meta.sh");
}
END_TEST

static void
write_program_(const char *path, const char *body)
{
	FILE	*fp;

	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	ck_assert_int_ge(fputs("#!/bin/sh\n", fp), 0);
	ck_assert_int_ge(fputs(body, fp), 0);
	ck_assert_int_eq(fclose(fp), 0);
	ck_assert_int_eq(chmod(path, 0755), 0);
}

START_TEST(test_mdata_run_program_world_writeable_dir)
{
	(void)unlink(BUILDDIR "/check_mdata-shared/meta.sh");
	(void)rmdir(BUILDDIR "/check_mdata-shared");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_mdata-shared", 0700), 0);
	write_program_(BUILDDIR "/check_mdata-shared/meta.sh", "exit 0\n");
	ck_assert_int_eq(chmod(BUILDDIR "/check_mdata-shared", 0777), 0);

	ck_assert_int_eq(mdata_run_program(md,
	    BUILDDIR "/check_mdata-shared/meta.sh", NULL), -1);

	ck_assert_int_eq(unlink(BUILDDIR "/check_mdata-shared/meta.sh"), 0);
	ck_assert_int_eq(rmdir(BUILDDIR "/check_mdata-shared"), 0);
}
END_TEST

/* Whoever starts the program has said why. */
START_TEST(test_mdata_run_program_not_started)
{
	hooks_capture_log();
	programs_fail();
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL),
	    -1);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	programs_run_directly();
	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL),
	    0);
}
END_TEST

START_TEST(test_mdata_build_cmd)
{
	char	 expected[PATH_MAX + 16];
	char	*real, *command;

	hooks_capture_log();
	real = realpath(SRCDIR "/test-meta01.sh", NULL);
	ck_assert_ptr_ne(real, NULL);
	command = mdata_build_cmd(SRCDIR "/test-meta01.sh", MDATA_ARTIST);
	(void)snprintf(expected, sizeof(expected), "'%s' artist", real);
	ck_assert_str_eq(command, expected);
	xfree(command);
	command = mdata_build_cmd(SRCDIR "/test-meta01.sh", MDATA_SONGINFO);
	(void)snprintf(expected, sizeof(expected), "'%s'", real);
	ck_assert_str_eq(command, expected);
	xfree(command);
	free(real);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_ptr_eq(mdata_build_cmd("nonexistent", MDATA_ARTIST), NULL);
	ck_assert_ptr_ne(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_mdata_run_program_read_error)
{
	programs_unreadable();
	(void)mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL);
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

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    "/music/a.ogg"), 0);
	str = mdata_format(md, "@a@/@b@/@t@/@T@/@s@");
	ck_assert_str_eq(str,
	    "  artist  /  album  /  title  //music/a.ogg/  songinfo  ");
	xfree(str);

	str = mdata_format(md, "@T@ @T@");
	ck_assert_str_eq(str, "/music/a.ogg /music/a.ogg");
	xfree(str);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL),
	    0);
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

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    track), 0);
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

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    "/music/a.b.ogg"), 0);
	ck_assert_str_eq(mdata_get_name(md), "[unknown]");
	str = mdata_format(md, "@n@|@n@");
	ck_assert_str_eq(str, "a.b|a.b");
	xfree(str);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", "a"),
	    0);
	str = mdata_format(md, "@n@");
	ck_assert_str_eq(str, "a");
	xfree(str);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh",
	    "/music/.ogg"), 0);
	str = mdata_format(md, "[@n@]");
	ck_assert_str_eq(str, "[]");
	xfree(str);

	ck_assert_int_eq(mdata_run_program(md, SRCDIR "/test-meta01.sh", NULL),
	    0);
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
	tcase_add_test(tc_mdata, test_mdata_run_program);
	tcase_add_test(tc_mdata, test_mdata_run_program_output);
	tcase_add_test(tc_mdata, test_mdata_run_program_long_output);
	tcase_add_test(tc_mdata, test_mdata_run_program_partial_failure);
	tcase_add_test(tc_mdata, test_mdata_run_program_space);
	tcase_add_test(tc_mdata, test_mdata_run_program_metachar);
	tcase_add_test(tc_mdata, test_mdata_run_program_relative);
	tcase_add_test(tc_mdata, test_mdata_run_program_world_writeable_dir);
	tcase_add_test(tc_mdata, test_mdata_run_program_not_started);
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
	programs_run_directly();
	hooks_codeset("UTF-8");
}

void
teardown_checked(void)
{
	programs_restore();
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
	if (CK_NOFORK != srunner_fork_status(sr)) {
		TCase	*tc_exit;

		tc_exit = tcase_create("MDataExit");
		tcase_add_checked_fixture(tc_exit, setup_checked,
		    teardown_checked);
		tcase_add_exit_test(tc_exit, test_mdata_run_program_read_error,
		    1);
		suite_add_tcase(s, tc_exit);
	}

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
