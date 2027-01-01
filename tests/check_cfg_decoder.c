#include <check.h>
#include <limits.h>
#include <netdb.h>

#include "cfg_private.h"
#include "log.h"

#include "check_cfg.h"

static void	d_cb_(const char *, void *);
static void	dl_cb_(cfg_decoder_t, void *);

Suite * cfg_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

cfg_decoder_list_t	decoders;

static void
d_cb_(const char *ext, void *unused)
{
	(void)unused;
	ck_assert_str_ne(ext, "");
}

static void
dl_cb_(cfg_decoder_t dec, void *arg)
{
	int	*count = (int *)arg;

	ck_assert_ptr_ne(cfg_decoder_get_name(dec), NULL);
	cfg_decoder_ext_foreach(dec, d_cb_, NULL);
	(*count)++;
}

START_TEST(test_decoder_list_get)
{
	cfg_decoder_t	dec, dec2;
	int		count = 0;

	ck_assert_ptr_eq(cfg_decoder_list_get(decoders, NULL), NULL);
	ck_assert_ptr_eq(cfg_decoder_list_get(decoders, ""), NULL);

	dec = cfg_decoder_list_get(decoders, "TeSt");
	dec2 = cfg_decoder_list_get(decoders, "test");
	ck_assert_ptr_eq(dec, dec2);

	(void)cfg_decoder_list_get(decoders, "test2");
	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, ".test", NULL), 0);
	ck_assert_uint_eq(cfg_decoder_list_nentries(decoders), 2);
	cfg_decoder_list_foreach(decoders, dl_cb_, &count);
	ck_assert_int_eq(count, 2);
}
END_TEST

START_TEST(test_decoder_set_name)
{
	TEST_XSTRDUP_T(cfg_decoder_t, cfg_decoder_list_get, decoders,
	    cfg_decoder_set_name, cfg_decoder_get_name);
	TEST_UNIQUE_NAME_T(cfg_decoder_t, cfg_decoder_list_get, decoders,
	    cfg_decoder_set_name, cfg_decoder_get_name);
}
END_TEST

START_TEST(test_decoder_set_program)
{
	TEST_XSTRDUP_T(cfg_decoder_t, cfg_decoder_list_get, decoders,
	    cfg_decoder_set_program, cfg_decoder_get_program);
}
END_TEST

START_TEST(test_decoder_add_match)
{
	cfg_decoder_t	 dec = cfg_decoder_list_get(decoders, "test_decoder_add_match");
	cfg_decoder_t	 dec2 = cfg_decoder_list_get(decoders, "test_decoder_add_match_2");
	const char	*errstr;

	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, NULL, NULL), -1);
	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, NULL, &errstr),
	    -1);
	ck_assert_str_eq(errstr, "empty");
	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, "", NULL), -1);

	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, ".test", NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, ".test2", NULL), 0);
	ck_assert_ptr_eq(cfg_decoder_list_findext(decoders, ".test"), dec);
	ck_assert_ptr_eq(cfg_decoder_list_findext(decoders, ".test2"), dec);

	ck_assert_int_eq(cfg_decoder_add_match(dec2, decoders, ".test2", NULL),
	    0);
	ck_assert_ptr_eq(cfg_decoder_list_findext(decoders, ".test"), dec);
	ck_assert_ptr_eq(cfg_decoder_list_findext(decoders, ".test2"), dec2);
}
END_TEST

START_TEST(test_decoder_find_stdin)
{
	cfg_decoder_t	files, live, other;

	ck_assert_ptr_eq(cfg_decoder_list_findstdin(decoders), NULL);
	files = cfg_decoder_list_get(decoders, "files");
	ck_assert_ptr_eq(cfg_decoder_list_findstdin(decoders), NULL);
	ck_assert_int_eq(cfg_decoder_set_program(files, decoders, "cat @T@",
	    NULL), 0);
	ck_assert_int_eq(cfg_decoder_add_match(files, decoders, ".test", NULL),
	    0);
	ck_assert_ptr_eq(cfg_decoder_list_findstdin(decoders), NULL);
	other = cfg_decoder_list_get(decoders, "other");
	ck_assert_int_eq(cfg_decoder_add_match(other, decoders, ".test", NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_extsupport(files, ".test"), 0);
	ck_assert_ptr_eq(cfg_decoder_list_findstdin(decoders), NULL);
	live = cfg_decoder_list_get(decoders, "live");
	ck_assert_int_eq(cfg_decoder_set_program(live, decoders, "cat", NULL),
	    0);
	ck_assert_ptr_eq(cfg_decoder_list_findstdin(decoders), live);
}
END_TEST

START_TEST(test_decoder_validate)
{
	cfg_decoder_t	 dec = cfg_decoder_list_get(decoders, "test_decoder_validate");
	const char	*errstr;

	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr, "program not set");

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders, "@T@", NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr, "no file extensions registered");

	ck_assert_int_eq(cfg_decoder_add_match(dec, decoders, ".test", NULL),
	    0);

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    PLACEHOLDER_STRING, NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr,
	    "prohibited placeholder " PLACEHOLDER_STRING);

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    "sed 's@a@b@' @T@", NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr, "overlapping placeholders");

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    "@T@ @a@s@", NULL), 0);
	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr, "overlapping placeholders");

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    PLACEHOLDER_TRACK PLACEHOLDER_TRACK
	    PLACEHOLDER_METADATA PLACEHOLDER_METADATA
	    PLACEHOLDER_ARTIST PLACEHOLDER_ARTIST
	    PLACEHOLDER_TITLE PLACEHOLDER_TITLE
	    PLACEHOLDER_ALBUM PLACEHOLDER_ALBUM, NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), 0);

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    "test", NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	errstr = NULL;
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr,
	    "missing placeholder " PLACEHOLDER_TRACK);

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    PLACEHOLDER_TRACK, NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), 0);
}
END_TEST

START_TEST(test_decoder_validate_stdin)
{
	const char	*placeholders[] = {
		"test " PLACEHOLDER_METADATA, "test " PLACEHOLDER_ARTIST,
		"test " PLACEHOLDER_ALBUM, "test " PLACEHOLDER_TITLE
	};
	cfg_decoder_t	 dec = cfg_decoder_list_get(decoders, "a");
	const char	*errstr = NULL;
	size_t		 i;

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders, "test", NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), 0);

	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
	    PLACEHOLDER_STRING, NULL), 0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr,
	    "prohibited placeholder " PLACEHOLDER_STRING);

	for (i = 0; i < sizeof(placeholders) / sizeof(placeholders[0]); i++) {
		ck_assert_int_eq(cfg_decoder_set_program(dec, decoders,
		    placeholders[i], NULL), 0);
		ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
		errstr = NULL;
		ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr),
		    -1);
		ck_assert_str_eq(errstr, "metadata placeholders cannot be used "
		    "when reading standard input");
	}
	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders, "test", NULL),
	    0);

	dec = cfg_decoder_list_get(decoders, "b");
	ck_assert_int_eq(cfg_decoder_set_program(dec, decoders, "test", NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, NULL), -1);
	ck_assert_int_eq(cfg_decoder_validate(dec, decoders, &errstr), -1);
	ck_assert_str_eq(errstr,
	    "another decoder already reads standard input");
}
END_TEST

Suite *
cfg_suite(void)
{
	Suite	*s;
	TCase	*tc_decoder;

	s = suite_create("Config");

	tc_decoder = tcase_create("Decoder");
	tcase_add_checked_fixture(tc_decoder, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_decoder, test_decoder_list_get);
	tcase_add_test(tc_decoder, test_decoder_set_name);
	tcase_add_test(tc_decoder, test_decoder_set_program);
	tcase_add_test(tc_decoder, test_decoder_add_match);
	tcase_add_test(tc_decoder, test_decoder_find_stdin);
	tcase_add_test(tc_decoder, test_decoder_validate);
	tcase_add_test(tc_decoder, test_decoder_validate_stdin);
	suite_add_tcase(s, tc_decoder);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_cfg_decoder", NULL) ||
	    0 < log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	decoders = cfg_decoder_list_create();
}

void
teardown_checked(void)
{
	cfg_decoder_list_destroy(&decoders);

	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = cfg_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
