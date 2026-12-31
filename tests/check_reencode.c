#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <check.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "reencode.h"
#include "xalloc.h"

#include "hooks.h"

#define TAGGED		SRCDIR "/test01-artist+album+title.ogg"
#define TRACK		"/music/a.ogg"
#define SONGINFO	"'test artist - test title - test album'"
#define SIZE_MAX_CMD	(128UL * 1024UL)

static cfg_encoder_t	encoder_(const char *, const char *);
static void		decoder_(const char *, const char *);
static void		expect_encoder_(cfg_encoder_t, const char *);
static void		expect_(cfg_encoder_t, const char *, const char *);
static char *		repeat_(char, size_t);
static void		expect_too_long_(char *, const char *);

Suite * reencode_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static mdata_t		md;

static cfg_encoder_t
encoder_(const char *name, const char *program)
{
	cfg_encoder_list_t	encoders = cfg_get_encoders();
	cfg_encoder_t		e = cfg_encoder_list_get(encoders, name);

	ck_assert_int_eq(cfg_encoder_set_program(e, encoders, program, NULL),
	    0);

	return (e);
}

static void
decoder_(const char *program, const char *ext)
{
	cfg_decoder_list_t	decoders = cfg_get_decoders();
	cfg_decoder_t		d = cfg_decoder_list_get(decoders,
	    "test-decoder");

	ck_assert_int_eq(cfg_decoder_set_program(d, decoders, program, NULL),
	    0);
	ck_assert_int_eq(cfg_decoder_add_match(d, decoders, ext, NULL), 0);
}

static void
expect_encoder_(cfg_encoder_t e, const char *encoder)
{
	char	*cmd;

	cmd = reencode_build_encoder(".ogg", TRACK, e, md);
	ck_assert_str_eq(cmd, encoder);
	xfree(cmd);
}

static void
expect_(cfg_encoder_t e, const char *decoder, const char *encoder)
{
	char	*cmd;

	cmd = reencode_build_decoder(".ogg", TRACK, &e, 1, md);
	ck_assert_str_eq(cmd, decoder);
	xfree(cmd);
	expect_encoder_(e, encoder);
}

static char *
repeat_(char c, size_t len)
{
	char	*str = xcalloc(len + 1, sizeof(char));

	memset(str, c, len);

	return (str);
}

static void
expect_too_long_(char *cmd, const char *filename)
{
	const size_t	 size = strlen(filename) + 64;
	char		*expected = xcalloc(size, sizeof(char));

	ck_assert_ptr_eq(cmd, NULL);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	(void)snprintf(expected, size,
	    "cannot reencode: %s: command longer than %lu bytes", filename,
	    SIZE_MAX_CMD - 1);
	ck_assert_uint_eq(strlen(hooks_logged()), strlen(expected));
	ck_assert(0 == strcmp(hooks_logged(), expected));
	xfree(expected);
}

START_TEST(test_reencode_separately)
{
	cfg_encoder_t	 e = encoder_("E", "enc @a@ @M@");
	char		*cmd;

	decoder_("dec @T@ @b@ @M@", ".ogg");
	expect_(e, "dec '" TRACK "' 'test album' " SONGINFO,
	    "enc 'test artist' " SONGINFO);

	ck_assert_ptr_eq(reencode_build_decoder(".mp3", TRACK, &e, 1, md),
	    NULL);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "cannot decode: " TRACK ": unsupported file extension .mp3");

	cmd = reencode_build_encoder(".mp3", TRACK, e, md);
	ck_assert_str_eq(cmd, "enc 'test artist' " SONGINFO);
	xfree(cmd);
}
END_TEST

START_TEST(test_reencode_separately_title)
{
	decoder_("dec @T@ @M@", ".ogg");
	expect_(encoder_("E", "enc @t@ @M@"),
	    "dec '" TRACK "' ''", "enc 'test title' ''");

	decoder_("dec @T@ @t@ @M@", ".ogg");
	expect_(encoder_("E", "enc @M@"),
	    "dec '" TRACK "' 'test title' ''", "enc ''");

	ck_assert_int_eq(cfg_set_metadata_program("meta.sh", NULL), 0);
	expect_(encoder_("E", "enc @t@ @M@"),
	    "dec '" TRACK "' 'test title' " SONGINFO,
	    "enc 'test title' " SONGINFO);

	ck_assert_int_eq(cfg_set_metadata_format_str("@a@ / @t@", NULL), 0);
	expect_(encoder_("E", "enc @t@ @M@"),
	    "dec '" TRACK "' 'test title' 'test artist / test title'",
	    "enc 'test title' 'test artist / test title'");
}
END_TEST

/* The song isn't repeated next to a title, wherever that is. */
START_TEST(test_reencode_several)
{
	const struct {
		const char	*programs[4];
		const char	*commands[4];
	}		 cases[] = {
		{ { "dec @M@", "enc1 @M@", "enc2 @M@", "enc3 @a@" },
		    { "dec " SONGINFO, "enc1 " SONGINFO, "enc2 " SONGINFO,
		    "enc3 'test artist'" } },
		{ { "dec @M@", "enc1 @M@", "enc2 @t@ @M@", "enc3 @M@" },
		    { "dec ''", "enc1 " SONGINFO, "enc2 'test title' ''",
		    "enc3 " SONGINFO } },
		{ { "dec @t@ @M@", "enc1 @M@", "enc2 @a@", "enc3 @M@" },
		    { "dec 'test title' ''", "enc1 ''", "enc2 'test artist'",
		    "enc3 ''" } }
	};
	const char	*names[] = { "E1", "E2", "E3" };
	cfg_encoder_t	 encoders[4] = { NULL };
	char		*cmd;
	int		 i;

	decoder_(cases[_i].programs[0], ".ogg");
	for (i = 1; i < 4; i++)
		encoders[i] = encoder_(names[i - 1], cases[_i].programs[i]);
	cmd = reencode_build_decoder(".ogg", TRACK, encoders, 4, md);
	ck_assert_str_eq(cmd, cases[_i].commands[0]);
	xfree(cmd);
	for (i = 1; i < 4; i++)
		expect_encoder_(encoders[i], cases[_i].commands[i]);
}
END_TEST

START_TEST(test_reencode_separately_reads_files)
{
	cfg_encoder_t	e = encoder_("E", "enc @T@ @M@");

	decoder_("dec @T@ @t@", ".ogg");
	ck_assert_int_eq(cfg_encoder_add_match(e, cfg_get_encoders(), ".ogg",
	    NULL), 0);
	expect_encoder_(e, "enc '" TRACK "' " SONGINFO);

	ck_assert_ptr_eq(reencode_build_encoder(".mp3", TRACK, e, md), NULL);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "cannot encode: " TRACK ": unsupported file extension .mp3");
}
END_TEST

START_TEST(test_reencode_live)
{
	cfg_encoder_t	 e = encoder_("E", "enc @M@");
	cfg_decoder_t	 live;
	char		*program, *cmd;

	decoder_("dec @T@ @t@", ".ogg");
	live = cfg_decoder_list_get(cfg_get_decoders(), "live");
	ck_assert_int_eq(cfg_decoder_set_program(live, cfg_get_decoders(),
	    "live @a@ @M@", NULL), 0);
	cmd = reencode_build_decoder(NULL, NULL, &e, 1, md);
	ck_assert_str_eq(cmd, "live 'test artist' " SONGINFO);
	xfree(cmd);
	cmd = reencode_build_encoder(NULL, NULL, e, md);
	ck_assert_str_eq(cmd, "enc " SONGINFO);
	xfree(cmd);

	ck_assert_int_eq(cfg_decoder_set_program(live, cfg_get_decoders(),
	    "live @t@", NULL), 0);
	cmd = reencode_build_encoder(NULL, NULL, e, md);
	ck_assert_str_eq(cmd, "enc ''");
	xfree(cmd);

	program = repeat_('l', SIZE_MAX_CMD);
	ck_assert_int_eq(cfg_decoder_set_program(live, cfg_get_decoders(),
	    program, NULL), 0);
	expect_too_long_(reencode_build_decoder(NULL, NULL, &e, 1, md),
	    "standard input");
	e = encoder_("E", program);
	expect_too_long_(reencode_build_encoder(NULL, NULL, e, md),
	    "standard input");
	xfree(program);
}
END_TEST

START_TEST(test_reencode_separately_size_max)
{
	const size_t	 len = SIZE_MAX_CMD - strlen("d ''") - 1;
	char		*name = repeat_('x', len), *program, *cmd;
	cfg_encoder_t	 e = encoder_("E", "e");

	decoder_("d @T@", ".ogg");
	cmd = reencode_build_decoder(".ogg", name, &e, 1, md);
	ck_assert_ptr_ne(cmd, NULL);
	ck_assert_uint_eq(strlen(cmd), SIZE_MAX_CMD - 1);
	xfree(cmd);
	xfree(name);

	name = repeat_('x', len + 1);
	expect_too_long_(reencode_build_decoder(".ogg", name, &e, 1, md), name);
	xfree(name);

	program = repeat_('e', SIZE_MAX_CMD);
	e = encoder_("E", program);
	expect_too_long_(reencode_build_encoder(".ogg", TRACK, e, md), TRACK);
	xfree(program);
}
END_TEST

Suite *
reencode_suite(void)
{
	Suite	*s;
	TCase	*tc_reencode;

	s = suite_create("Reencode");

	tc_reencode = tcase_create("Reencode");
	tcase_add_checked_fixture(tc_reencode, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_reencode, test_reencode_separately);
	tcase_add_test(tc_reencode, test_reencode_separately_title);
	tcase_add_loop_test(tc_reencode, test_reencode_several, 0, 3);
	tcase_add_test(tc_reencode, test_reencode_separately_reads_files);
	tcase_add_test(tc_reencode, test_reencode_live);
	tcase_add_test(tc_reencode, test_reencode_separately_size_max);
	suite_add_tcase(s, tc_reencode);

	return (s);
}

void
setup_checked(void)
{
	mdata_t tags;

	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_reencode", NULL) ||
	    0 < log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	hooks_capture_log();
	hooks_codeset("UTF-8");
	md = mdata_create();
	ck_assert_int_eq(mdata_set_file(md, TAGGED), 0);
	tags = mdata_read_tags(TAGGED);
	mdata_set_tags(md, tags);
	mdata_destroy(&tags);
}

void
teardown_checked(void)
{
	mdata_destroy(&md);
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

	s = reencode_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
