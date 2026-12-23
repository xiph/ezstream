#include <syslog.h>

#include <check.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "track.h"
#include "xalloc.h"

#include "hooks.h"
#include "programs.h"

#define TEST01	SRCDIR "/test01-artist+album+title.ogg"
#define TEST02	SRCDIR "/test02-whitespace.ogg"

Suite * track_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

START_TEST(test_track_ext)
{
	char	*ext;

	ext = track_ext("/music/a.OGG");
	ck_assert_str_eq(ext, ".ogg");
	xfree(ext);
	ext = track_ext("/music/a.tar.mp3");
	ck_assert_str_eq(ext, ".mp3");
	xfree(ext);
	ext = track_ext("/music/a.");
	ck_assert_str_eq(ext, ".");
	xfree(ext);
	ext = track_ext("a.Mp3");
	ck_assert_str_eq(ext, ".mp3");
	xfree(ext);

	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_ptr_eq(track_ext("/music/a"), NULL);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "/music/a: cannot determine file type");
	ck_assert_ptr_eq(track_ext("a"), NULL);
	ck_assert_str_eq(hooks_logged(), "a: cannot determine file type");
}
END_TEST

START_TEST(test_track_ext_long)
{
	char	*ext;

	ext = track_ext("/music/a.abcdefghijklmnopqrstuvwxyz");
	ck_assert_str_eq(ext, ".abcdefghijklmnopqrstuvwxyz");
	xfree(ext);
}
END_TEST

START_TEST(test_track_ext_directory)
{
	char	*ext;

	ext = track_ext("/music.d/a.ogg");
	ck_assert_str_eq(ext, ".ogg");
	xfree(ext);

	ck_assert_ptr_eq(track_ext("/music.d/a"), NULL);
	ck_assert_str_eq(hooks_logged(),
	    "/music.d/a: cannot determine file type");
}
END_TEST

START_TEST(test_track_mdata_file)
{
	mdata_t	md;

	md = track_mdata(TEST01);
	ck_assert_ptr_ne(md, NULL);
	ck_assert_str_eq(mdata_get_filename(md), TEST01);
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	ck_assert_str_eq(mdata_get_album(md), "test album");
	ck_assert_str_eq(mdata_get_title(md), "test title");
	ck_assert_int_eq(mdata_get_length(md), 1);
	mdata_destroy(&md);

	md = track_mdata(TEST02);
	ck_assert_ptr_ne(md, NULL);
	ck_assert_str_eq(mdata_get_artist(md), "  test  artist  ");
	mdata_destroy(&md);

	ck_assert_int_eq(cfg_set_metadata_normalize_strings("yes", NULL), 0);
	md = track_mdata(TEST02);
	ck_assert_ptr_ne(md, NULL);
	ck_assert_str_eq(mdata_get_artist(md), "test artist");
	mdata_destroy(&md);

	ck_assert_ptr_eq(track_mdata(SRCDIR "/nonexistent"), NULL);
}
END_TEST

START_TEST(test_track_mdata_program)
{
	mdata_t	md;

	ck_assert_int_eq(cfg_set_metadata_program(SRCDIR "/test-meta01.sh",
	    NULL), 0);
	md = track_mdata(TEST01);
	ck_assert_ptr_ne(md, NULL);
	ck_assert_str_eq(mdata_get_filename(md), TEST01);
	ck_assert_str_eq(mdata_get_artist(md), "  artist  ");
	mdata_destroy(&md);

	ck_assert_int_eq(cfg_set_metadata_normalize_strings("yes", NULL), 0);
	md = track_mdata(NULL);
	ck_assert_ptr_ne(md, NULL);
	ck_assert_ptr_eq(mdata_get_filename(md), NULL);
	ck_assert_str_eq(mdata_get_artist(md), "artist");
	mdata_destroy(&md);

	ck_assert_int_eq(cfg_set_metadata_program(SRCDIR
	    "/test-meta02-error.sh", NULL), 0);
	ck_assert_ptr_eq(track_mdata(TEST01), NULL);
}
END_TEST

Suite *
track_suite(void)
{
	Suite	*s;
	TCase	*tc_track;

	s = suite_create("Track");

	tc_track = tcase_create("Track");
	tcase_add_checked_fixture(tc_track, setup_checked, teardown_checked);
	tcase_add_test(tc_track, test_track_ext);
	tcase_add_test(tc_track, test_track_ext_long);
	tcase_add_test(tc_track, test_track_ext_directory);
	tcase_add_test(tc_track, test_track_mdata_file);
	tcase_add_test(tc_track, test_track_mdata_program);
	suite_add_tcase(s, tc_track);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_track", NULL) ||
	    0 < log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	hooks_trust_environment();
	programs_run_directly();
	hooks_codeset("UTF-8");
	hooks_capture_log();
}

void
teardown_checked(void)
{
	programs_restore();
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

	s = track_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
