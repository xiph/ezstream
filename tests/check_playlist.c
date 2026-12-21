#include <sys/stat.h>

#include <check.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "cfg.h"
#include "log.h"
#include "playlist.h"
#include "util_private.h"

#include "hooks.h"

Suite * playlist_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	check_program_at_(const char *);
static playlist_t
		read_long_entry_(size_t);
static void	write_program_(const char *, const char *);
static void	expect_error_(const char *);
static playlist_t
		read_numbered_entries_(int);
static int	count_moved_(playlist_t);

static void
expect_error_(const char *start)
{
	const char	*logged = hooks_logged();

	ck_assert_ptr_ne(logged, NULL);
	ck_assert_msg(0 == strncmp(logged, start, strlen(start)),
	    "'%s' doesn't start with '%s'", logged, start);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}

START_TEST(test_playlist_file)
{
	playlist_t	p;

	ck_assert_ptr_eq(playlist_read("nonexistent.txt"), NULL);
	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_str_eq(playlist_get_location(p), SRCDIR);
	ck_assert_uint_gt(playlist_get_num_items(p), 0);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	playlist_skip_next(p);
	ck_assert_uint_eq(playlist_get_position(p), 2);
	ck_assert_str_eq(playlist_get_next(p), "3.ogg");
	ck_assert_int_eq(playlist_goto_entry(p, "2.ogg"), 1);
	ck_assert_str_eq(playlist_get_next(p), "2.ogg");
	playlist_rewind(p);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	ck_assert_int_eq(playlist_goto_entry(p, "5.ogg"), 1);
	ck_assert_int_eq(playlist_goto_entry(p, "6.ogg"), 0);
	ck_assert_str_eq(playlist_get_next(p), "5.ogg");
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	ck_assert_int_eq(playlist_reread(&p), 1);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	ck_assert_str_eq(playlist_get_next(p), "2.ogg");
	ck_assert_str_eq(playlist_get_next(p), "3.ogg");
	ck_assert_str_eq(playlist_get_next(p), "4.ogg");
	ck_assert_str_eq(playlist_get_next(p), "5.ogg");
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_shuffle(p);
	ck_assert_uint_eq(playlist_get_num_items(p), 5);
	ck_assert_int_eq(playlist_goto_entry(p, "1.ogg"), 1);
	ck_assert_int_eq(playlist_goto_entry(p, "2.ogg"), 1);
	ck_assert_int_eq(playlist_goto_entry(p, "3.ogg"), 1);
	ck_assert_int_eq(playlist_goto_entry(p, "4.ogg"), 1);
	ck_assert_int_eq(playlist_goto_entry(p, "5.ogg"), 1);
	playlist_free(&p);

	p = playlist_read(SRCDIR "/playlist-bad.txt");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);

	p = playlist_read(SRCDIR "/playlist-bad2.txt");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_uint_eq(playlist_get_num_items(p), 1);
	playlist_shuffle(p);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	playlist_free(&p);
}
END_TEST

START_TEST(test_playlist_file_errors)
{
	playlist_t	p;
	int		fd;

	hooks_capture_log();
	fd = hooks_next_fd();

	ck_assert_ptr_eq(playlist_read("nonexistent.txt"), NULL);
	expect_error_("nonexistent.txt: ");
	ck_assert_ptr_eq(playlist_read(SRCDIR), NULL);
	expect_error_("playlist_read: " SRCDIR ": ");
	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);
	playlist_free(&p);

	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_playlist_stdin)
{
	playlist_t	p;
	int		fd, saved;

	hooks_capture_log();
	saved = dup(STDIN_FILENO);
	fd = open(SRCDIR "/playlist.txt", O_RDONLY);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(dup2(fd, STDIN_FILENO), STDIN_FILENO);
	if (STDIN_FILENO != fd)
		ck_assert_int_eq(close(fd), 0);

	p = playlist_read(NULL);
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_str_eq(playlist_get_location(p), ".");
	ck_assert_uint_eq(playlist_get_num_items(p), 5);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	playlist_free(&p);

	(void)close(STDIN_FILENO);
	ck_assert_ptr_eq(playlist_read(NULL), NULL);
	expect_error_("stdin: ");

	if (0 <= saved) {
		ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
		ck_assert_int_eq(close(saved), 0);
	}
}
END_TEST

START_TEST(test_playlist_reread_failure)
{
	playlist_t	p, old;

	p = read_numbered_entries_(3);
	ck_assert_str_eq(playlist_get_next(p), "0.ogg");
	old = p;

	ck_assert_int_eq(playlist_reread(&p), 0);
	ck_assert_ptr_eq(p, old);
	ck_assert_uint_eq(playlist_get_num_items(p), 3);
	ck_assert_uint_eq(playlist_get_position(p), 1);
	ck_assert_str_eq(playlist_get_next(p), "1.ogg");
	playlist_free(&p);
}
END_TEST

static playlist_t
read_numbered_entries_(int num)
{
	const char	*path = BUILDDIR "/check_playlist-numbered.txt";
	playlist_t	 p;
	FILE		*fp;
	int		 i;

	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	for (i = 0; i < num; i++)
		ck_assert_int_gt(fprintf(fp, "%d.ogg\n", i), 0);
	ck_assert_int_eq(fclose(fp), 0);

	p = playlist_read(path);
	ck_assert_ptr_ne(p, NULL);
	ck_assert_uint_eq(playlist_get_num_items(p), (unsigned long)num);
	ck_assert_int_eq(unlink(path), 0);

	return (p);
}

static int
count_moved_(playlist_t p)
{
	const char	*entry;
	int		 i, moved;

	moved = 0;
	playlist_rewind(p);
	for (i = 0; NULL != (entry = playlist_get_next(p)); i++) {
		if (strtol(entry, NULL, 10) != i)
			moved++;
	}
	playlist_rewind(p);

	return (moved);
}

START_TEST(test_playlist_shuffle)
{
	playlist_t	 p, other;
	const char	*entry;
	char		 name[32];
	int		 i, same;

	p = read_numbered_entries_(1000);
	other = read_numbered_entries_(1000);
	ck_assert_int_eq(count_moved_(p), 0);
	playlist_shuffle(p);
	playlist_shuffle(other);
	ck_assert_uint_eq(playlist_get_num_items(p), 1000);
	ck_assert_int_gt(count_moved_(p), 900);

	same = 0;
	while (NULL != (entry = playlist_get_next(p))) {
		if (0 == strcmp(entry, playlist_get_next(other)))
			same++;
	}
	ck_assert_int_lt(same, 100);

	for (i = 0; i < 1000; i++) {
		(void)snprintf(name, sizeof(name), "%d.ogg", i);
		ck_assert_int_eq(playlist_goto_entry(p, name), 1);
	}
	playlist_free(&p);
	playlist_free(&other);
}
END_TEST

START_TEST(test_playlist_shuffle_two)
{
	playlist_t	p;
	int		i, moved;

	p = read_numbered_entries_(2);
	moved = 0;
	for (i = 0; i < 100; i++) {
		playlist_shuffle(p);
		if (0 < count_moved_(p))
			moved++;
	}
	ck_assert_int_gt(moved, 0);
	ck_assert_int_lt(moved, 100);
	playlist_free(&p);
}
END_TEST

START_TEST(test_playlist_file_end)
{
	playlist_t	p;
	unsigned long	i;

	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_int_eq(playlist_goto_entry(p, "5.ogg"), 1);
	ck_assert_str_eq(playlist_get_next(p), "5.ogg");
	for (i = 0; i <= playlist_get_num_items(p); i++) {
		ck_assert_ptr_eq(playlist_get_next(p), NULL);
		ck_assert_uint_eq(playlist_get_position(p),
		    playlist_get_num_items(p));
		playlist_skip_next(p);
		ck_assert_uint_eq(playlist_get_position(p),
		    playlist_get_num_items(p));
	}
	playlist_free(&p);
}
END_TEST

static playlist_t
read_long_entry_(size_t len)
{
	const char	*path = BUILDDIR "/check_playlist-long.txt";
	playlist_t	 p;
	FILE		*fp;

	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	ck_assert_int_eq(fprintf(fp, "%0*d\nnext.ogg\n", (int)len, 0),
	    (int)len + 10);
	ck_assert_int_eq(fclose(fp), 0);

	p = playlist_read(path);
	ck_assert_ptr_ne(p, NULL);
	ck_assert_int_eq(unlink(path), 0);

	return (p);
}

START_TEST(test_playlist_file_long_entry)
{
	playlist_t	 p;
	const char	*entry;
	size_t		 len;

	hooks_capture_log();
	for (len = PATH_MAX - 3; len <= PATH_MAX - 1; len++) {
		p = read_long_entry_(len);
		ck_assert_ptr_eq(hooks_logged(), NULL);
		ck_assert_uint_eq(playlist_get_num_items(p), 2);
		entry = playlist_get_next(p);
		ck_assert_uint_eq(strlen(entry), len);
		ck_assert_uint_eq(strspn(entry, "0"), len);
		ck_assert_str_eq(playlist_get_next(p), "next.ogg");
		playlist_free(&p);
	}
}
END_TEST

START_TEST(test_playlist_file_too_long_entry)
{
	playlist_t	p;
	size_t		len;

	hooks_capture_log();
	for (len = PATH_MAX; len <= 2 * PATH_MAX; len += PATH_MAX / 2) {
		p = read_long_entry_(len);
		ck_assert_str_eq(hooks_logged(), BUILDDIR
		    "/check_playlist-long.txt[1]: file or path name too long");
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		ck_assert_uint_eq(playlist_get_num_items(p), 1);
		ck_assert_str_eq(playlist_get_next(p), "next.ogg");
		playlist_free(&p);
	}
}
END_TEST

START_TEST(test_playlist_program)
{
	playlist_t	p;

	ck_assert_ptr_eq(playlist_program("nonexistent.sh"), NULL);
	ck_assert_ptr_eq(playlist_program(SRCDIR "/playlist.txt"), NULL);

	p = playlist_program(EXAMPLESDIR "/play.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_str_eq(playlist_get_next(p),
	    "Great_Artist_-_Great_Song.ogg");
	ck_assert_uint_eq(playlist_get_num_items(p), 0);
	ck_assert_uint_eq(playlist_get_position(p), 0);
	ck_assert_int_eq(playlist_goto_entry(p,
	    "Great_Artist_-_Great_Song.ogg"), 0);
	ck_assert_int_eq(playlist_reread(&p), 0);
	playlist_free(&p);

	p = playlist_program(SRCDIR "/play-bad.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);

	p = playlist_program(SRCDIR "/play-bad2.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);

	p = playlist_program(SRCDIR "/play-bad3.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);
}
END_TEST

static void
check_program_at_(const char *path)
{
	char		*target;
	playlist_t	 p;

	(void)unlink(path);
	target = realpath(EXAMPLESDIR "/play.sh", NULL);
	ck_assert_ptr_ne(target, NULL);
	ck_assert_int_eq(symlink(target, path), 0);
	free(target);

	p = playlist_program(path);
	ck_assert_ptr_ne(p, NULL);
	ck_assert_str_eq(playlist_get_next(p), "Great_Artist_-_Great_Song.ogg");
	playlist_free(&p);
	ck_assert_int_eq(unlink(path), 0);
}

START_TEST(test_playlist_program_space)
{
	(void)unlink(BUILDDIR "/check_playlist-space dir/play.sh");
	(void)rmdir(BUILDDIR "/check_playlist-space dir");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_playlist-space dir", 0755), 0);
	check_program_at_(BUILDDIR "/check_playlist-space dir/play.sh");
	ck_assert_int_eq(rmdir(BUILDDIR "/check_playlist-space dir"), 0);
}
END_TEST

START_TEST(test_playlist_program_relative)
{
	check_program_at_("check_playlist-play.sh");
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

START_TEST(test_playlist_program_world_writeable_dir)
{
	(void)unlink(BUILDDIR "/check_playlist-shared/play.sh");
	(void)rmdir(BUILDDIR "/check_playlist-shared");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_playlist-shared", 0700), 0);
	write_program_(BUILDDIR "/check_playlist-shared/play.sh",
	    "echo track.ogg\n");
	ck_assert_int_eq(chmod(BUILDDIR "/check_playlist-shared", 0777), 0);

	ck_assert_ptr_eq(playlist_program(
	    BUILDDIR "/check_playlist-shared/play.sh"), NULL);

	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-shared/play.sh"), 0);
	ck_assert_int_eq(rmdir(BUILDDIR "/check_playlist-shared"), 0);
}
END_TEST

START_TEST(test_playlist_program_recheck)
{
	playlist_t	p;

	write_program_(BUILDDIR "/check_playlist-recheck.sh", "echo track.ogg\n");
	p = playlist_program(BUILDDIR "/check_playlist-recheck.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_str_eq(playlist_get_next(p), "track.ogg");

	ck_assert_int_eq(chmod(BUILDDIR "/check_playlist-recheck.sh", 0777), 0);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);

	playlist_free(&p);
	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-recheck.sh"), 0);
}
END_TEST

START_TEST(test_playlist_program_failure)
{
	playlist_t	p;

	write_program_(BUILDDIR "/check_playlist-exit1.sh",
	    "echo track.ogg\nexit 1\n");
	p = playlist_program(BUILDDIR "/check_playlist-exit1.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);
	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-exit1.sh"), 0);

	write_program_(BUILDDIR "/check_playlist-killed.sh",
	    "echo track.ogg\nkill -9 $$\n");
	p = playlist_program(BUILDDIR "/check_playlist-killed.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	playlist_free(&p);
	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-killed.sh"), 0);
}
END_TEST

START_TEST(test_playlist_program_output)
{
	playlist_t	p;
	int		fd;

	hooks_capture_log();
	fd = hooks_next_fd();

	write_program_(BUILDDIR "/check_playlist-crlf.sh",
	    "printf 'track.ogg\\r\\n'\n");
	p = playlist_program(BUILDDIR "/check_playlist-crlf.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_str_eq(playlist_get_location(p), BUILDDIR);
	ck_assert_str_eq(playlist_get_next(p), "track.ogg");
	playlist_free(&p);
	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-crlf.sh"), 0);

	p = playlist_program(SRCDIR "/play-bad3.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	ck_assert_str_eq(hooks_logged(),
	    SRCDIR "/play-bad3.sh: output read error: EOF");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	playlist_free(&p);

	p = playlist_program(SRCDIR "/play-bad.sh");
	ck_assert_ptr_ne(p, NULL);
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	ck_assert_str_eq(hooks_logged(),
	    SRCDIR "/play-bad.sh: output too long");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	playlist_free(&p);

	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_playlist_program_long_output)
{
	const char	*path = BUILDDIR "/check_playlist-long.sh";
	playlist_t	 p;
	const char	*entry;
	char		 body[64];
	size_t		 len;

	hooks_capture_log();
	for (len = PATH_MAX - 2; len <= PATH_MAX; len++) {
		(void)snprintf(body, sizeof(body), "printf '%%0%dd\\n' 0\n",
		    (int)len);
		write_program_(path, body);
		p = playlist_program(path);
		ck_assert_ptr_ne(p, NULL);
		entry = playlist_get_next(p);
		if (PATH_MAX == len) {
			ck_assert_ptr_eq(entry, NULL);
			ck_assert_str_eq(hooks_logged(), BUILDDIR
			    "/check_playlist-long.sh: output too long");
			ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		} else {
			ck_assert_ptr_eq(hooks_logged(), NULL);
			ck_assert_ptr_ne(entry, NULL);
			ck_assert_uint_eq(strlen(entry), len);
			ck_assert_uint_eq(strspn(entry, "0"), len);
		}
		playlist_free(&p);
	}
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_playlist_program_popen_errors)
{
	const struct util_libc	 libc = util_libc;
	playlist_t		 p;

	write_program_(BUILDDIR "/check_playlist-popen.sh", "echo track.ogg\n");
	p = playlist_program(BUILDDIR "/check_playlist-popen.sh");
	ck_assert_ptr_ne(p, NULL);

	hooks_capture_log();
	util_libc.popen = hooks_popen_fail;
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	expect_error_("execution error: " BUILDDIR "/check_playlist-popen.sh: ");

	util_libc.popen = hooks_popen_unreadable;
	util_libc.pclose = hooks_pclose_fclose;
	ck_assert_ptr_eq(playlist_get_next(p), NULL);
	expect_error_(BUILDDIR "/check_playlist-popen.sh: output read error: ");
	ck_assert_str_ne(hooks_logged(),
	    BUILDDIR "/check_playlist-popen.sh: output read error: EOF");

	util_libc = libc;
	ck_assert_str_eq(playlist_get_next(p), "track.ogg");

	playlist_free(&p);
	ck_assert_int_eq(unlink(BUILDDIR "/check_playlist-popen.sh"), 0);
}
END_TEST

START_TEST(test_playlist_free)
{
	playlist_t	p;

	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);
	playlist_free(&p);
	ck_assert_ptr_eq(p, NULL);
	playlist_free(&p);
	playlist_free(NULL);
}
END_TEST

START_TEST(test_playlist_entry_path)
{
	playlist_t	 p;
	char		*real, *path;

	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);

	path = playlist_entry_path(p, "/nonexistent/a.ogg", 1);
	ck_assert_str_eq(path, "/nonexistent/a.ogg");
	free(path);
	path = playlist_entry_path(p, "nonexistent.ogg", 0);
	ck_assert_str_eq(path, "nonexistent.ogg");
	free(path);
	path = playlist_entry_path(p, "nonexistent.ogg", 1);
	ck_assert_str_eq(path, SRCDIR "/nonexistent.ogg");
	free(path);

	real = realpath(SRCDIR "/test01-artist+album+title.ogg", NULL);
	ck_assert_ptr_ne(real, NULL);
	path = playlist_entry_path(p, "test01-artist+album+title.ogg", 1);
	ck_assert_str_eq(path, real);
	free(path);
	path = playlist_entry_path(p, real, 0);
	ck_assert_str_eq(path, real);
	free(path);
	free(real);

	playlist_free(&p);
}
END_TEST

START_TEST(test_playlist_entry_path_long)
{
	playlist_t	 p;
	char		 entry[2 * PATH_MAX + 2];
	char		*expected, *path;
	size_t		 size;

	p = playlist_read(SRCDIR "/playlist.txt");
	ck_assert_ptr_ne(p, NULL);

	entry[0] = '/';
	memset(entry + 1, 'x', sizeof(entry) - 2);
	entry[sizeof(entry) - 1] = '\0';
	path = playlist_entry_path(p, entry, 1);
	ck_assert_uint_eq(strlen(path), strlen(entry));
	ck_assert(0 == strcmp(path, entry));
	free(path);

	size = strlen(SRCDIR "/") + strlen(entry + 1) + 1;
	expected = malloc(size);
	ck_assert_ptr_ne(expected, NULL);
	(void)snprintf(expected, size, SRCDIR "/%s", entry + 1);
	path = playlist_entry_path(p, entry + 1, 1);
	ck_assert_uint_eq(strlen(path), strlen(expected));
	ck_assert(0 == strcmp(path, expected));
	free(path);
	free(expected);

	playlist_free(&p);
}
END_TEST

Suite *
playlist_suite(void)
{
	Suite	*s;
	TCase	*tc_playlist;

	s = suite_create("Playlist");

	tc_playlist = tcase_create("Playlist");
	tcase_add_checked_fixture(tc_playlist, setup_checked, teardown_checked);
	tcase_add_test(tc_playlist, test_playlist_file);
	tcase_add_test(tc_playlist, test_playlist_file_errors);
	tcase_add_test(tc_playlist, test_playlist_stdin);
	tcase_add_test(tc_playlist, test_playlist_reread_failure);
	tcase_add_test(tc_playlist, test_playlist_shuffle);
	tcase_add_test(tc_playlist, test_playlist_shuffle_two);
	tcase_add_test(tc_playlist, test_playlist_file_end);
	tcase_add_test(tc_playlist, test_playlist_file_long_entry);
	tcase_add_test(tc_playlist, test_playlist_file_too_long_entry);
	tcase_add_test(tc_playlist, test_playlist_program);
	tcase_add_test(tc_playlist, test_playlist_program_space);
	tcase_add_test(tc_playlist, test_playlist_program_relative);
	tcase_add_test(tc_playlist, test_playlist_program_world_writeable_dir);
	tcase_add_test(tc_playlist, test_playlist_program_recheck);
	tcase_add_test(tc_playlist, test_playlist_program_failure);
	tcase_add_test(tc_playlist, test_playlist_program_output);
	tcase_add_test(tc_playlist, test_playlist_program_long_output);
	tcase_add_test(tc_playlist, test_playlist_program_popen_errors);
	tcase_add_test(tc_playlist, test_playlist_free);
	tcase_add_test(tc_playlist, test_playlist_entry_path);
	tcase_add_test(tc_playlist, test_playlist_entry_path_long);
	suite_add_tcase(s, tc_playlist);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_playlist", NULL) ||
	    0 < log_init(cfg_get_program_name()) ||
	    0 < playlist_init())
		ck_abort_msg("setup_checked failed");
	hooks_trust_environment();
}

void
teardown_checked(void)
{
	hooks_restore();
	playlist_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = playlist_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
