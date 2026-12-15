#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <check.h>

#include "cfg.h"
#include "log.h"
#include "log_private.h"
#include "mdata.h"
#include "reencode.h"
#include "xalloc.h"

#include "hooks.h"

#define TRACK		"/music/a.ogg"
#define SONGINFO	"'test artist - test title - test album'"

static void		capture_log_(int, const char *, va_list)
			    ATTRIBUTE_FORMAT(printf, 2, 0);
static cfg_stream_t	stream_with_encoder_(const char *);
static void		decoder_(const char *, const char *);

Suite * reencode_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static struct log_libc	saved_log_libc;
static char		*logged;
static int		logged_priority;
static mdata_t		md;

static void
capture_log_(int priority, const char *fmt, va_list ap)
{
	va_list	ap2;
	int	len;

	va_copy(ap2, ap);
	len = vsnprintf(NULL, 0, fmt, ap2);
	va_end(ap2);
	ck_assert_int_ge(len, 0);

	xfree(logged);
	logged = xcalloc((size_t)len + 1, sizeof(char));
	(void)vsnprintf(logged, (size_t)len + 1, fmt, ap);
	logged_priority = priority;
}

static cfg_stream_t
stream_with_encoder_(const char *program)
{
	cfg_stream_list_t	streams = cfg_get_streams();
	cfg_encoder_list_t	encoders = cfg_get_encoders();
	cfg_stream_t		s = cfg_stream_list_get(streams, "test-stream");

	ck_assert_int_eq(cfg_stream_set_encoder(s, streams, "test-encoder",
	    NULL), 0);
	ck_assert_int_eq(cfg_encoder_set_program(cfg_encoder_list_get(encoders,
	    "test-encoder"), encoders, program, NULL), 0);

	return (s);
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

START_TEST(test_reencode_decoder_encoder)
{
	cfg_stream_t	 s = stream_with_encoder_("enc @M@");
	char		*cmd;

	decoder_("dec @T@", ".ogg");
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "dec '" TRACK "' | enc " SONGINFO);
	xfree(cmd);

	ck_assert_ptr_eq(reencode_build_cmd(".mp3", TRACK, s, md), NULL);
	ck_assert_int_eq(logged_priority, LOG_ERR);
	ck_assert_str_eq(logged,
	    "cannot decode: " TRACK ": unsupported file extension .mp3");
}
END_TEST

START_TEST(test_reencode_title_in_decoder)
{
	cfg_stream_t	 s = stream_with_encoder_("enc @a@ @b@ @M@");
	char		*cmd;

	decoder_("dec @T@ @t@ @M@", ".ogg");
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "dec '" TRACK "' 'test title' '' | "
	    "enc 'test artist' 'test album' ''");
	xfree(cmd);
}
END_TEST

START_TEST(test_reencode_title_in_encoder)
{
	cfg_stream_t	 s = stream_with_encoder_("enc @t@ @M@");
	char		*cmd;

	decoder_("dec @T@ @M@", ".ogg");
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "dec '" TRACK "' '' | enc 'test title' ''");
	xfree(cmd);
}
END_TEST

START_TEST(test_reencode_metadata_program)
{
	cfg_stream_t	 s = stream_with_encoder_("enc @t@ @M@");
	char		*cmd;

	decoder_("dec @T@ @t@ @M@", ".ogg");
	ck_assert_int_eq(cfg_set_metadata_program("meta.sh", NULL), 0);
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "dec '" TRACK "' 'test title' " SONGINFO
	    " | enc 'test title' " SONGINFO);
	xfree(cmd);

	ck_assert_int_eq(cfg_set_metadata_format_str("@a@ / @t@", NULL), 0);
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "dec '" TRACK "' 'test title' "
	    "'test artist / test title' | "
	    "enc 'test title' 'test artist / test title'");
	xfree(cmd);
}
END_TEST

START_TEST(test_reencode_encoder_reads_files)
{
	cfg_stream_t		 s = stream_with_encoder_("enc @T@ @M@");
	cfg_encoder_list_t	 encoders = cfg_get_encoders();
	char			*cmd;

	decoder_("dec @T@", ".ogg");
	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "test-encoder"), encoders, ".ogg", NULL), 0);
	cmd = reencode_build_cmd(".ogg", TRACK, s, md);
	ck_assert_str_eq(cmd, "enc '" TRACK "' " SONGINFO);
	xfree(cmd);

	ck_assert_ptr_eq(reencode_build_cmd(".mp3", TRACK, s, md), NULL);
	ck_assert_int_eq(logged_priority, LOG_ERR);
	ck_assert_str_eq(logged,
	    "cannot encode: " TRACK ": unsupported file extension .mp3");
}
END_TEST

START_TEST(test_reencode_cmd_size_max)
{
	cfg_stream_t		 s = stream_with_encoder_("e @T@");
	cfg_encoder_list_t	 encoders = cfg_get_encoders();
	size_t			 max = 128UL * 1024UL;
	size_t			 len = max - strlen("e ''") - 1;
	char			*name, *cmd, *expected;
	size_t			 expected_size;

	ck_assert_int_eq(cfg_encoder_add_match(cfg_encoder_list_get(encoders,
	    "test-encoder"), encoders, ".ogg", NULL), 0);
	name = xcalloc(len + 2, sizeof(char));
	memset(name, 'x', len);
	cmd = reencode_build_cmd(".ogg", name, s, md);
	ck_assert_ptr_ne(cmd, NULL);
	ck_assert_uint_eq(strlen(cmd), max - 1);
	xfree(cmd);

	name[len] = 'x';
	ck_assert_ptr_eq(reencode_build_cmd(".ogg", name, s, md), NULL);
	ck_assert_int_eq(logged_priority, LOG_ERR);
	expected_size = len + 2 + 64;
	expected = xcalloc(expected_size, sizeof(char));
	(void)snprintf(expected, expected_size,
	    "cannot reencode: %s: command longer than %lu bytes", name,
	    (unsigned long)(max - 1));
	ck_assert_uint_eq(strlen(logged), strlen(expected));
	ck_assert(0 == strcmp(logged, expected));
	xfree(expected);
	xfree(name);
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
	tcase_add_test(tc_reencode, test_reencode_decoder_encoder);
	tcase_add_test(tc_reencode, test_reencode_title_in_decoder);
	tcase_add_test(tc_reencode, test_reencode_title_in_encoder);
	tcase_add_test(tc_reencode, test_reencode_metadata_program);
	tcase_add_test(tc_reencode, test_reencode_encoder_reads_files);
	tcase_add_test(tc_reencode, test_reencode_cmd_size_max);
	suite_add_tcase(s, tc_reencode);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_reencode", NULL) ||
	    0 < log_init(cfg_get_program_name()))
		ck_abort_msg("setup_checked failed");

	saved_log_libc = log_libc;
	log_libc.vsyslog = capture_log_;
	hooks_codeset("UTF-8");
	md = mdata_create();
	ck_assert_int_eq(mdata_parse_file(md,
	    SRCDIR "/test01-artist+album+title.ogg"), 0);
}

void
teardown_checked(void)
{
	mdata_destroy(&md);
	hooks_restore();
	log_libc = saved_log_libc;
	xfree(logged);
	logged = NULL;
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
