#include <sys/types.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "cfg_private.h"
#include "log.h"
#include "xalloc.h"

#include "check_cfg.h"
#include "hooks.h"

Suite * cfg_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	create_file_(const char *);

START_TEST(test_init_exit)
{
	ck_assert_int_eq(cfg_set_metadata_program("program", NULL), 0);
	cfg_exit();
	ck_assert_ptr_eq(cfg_get_metadata_program(), NULL);

	ck_assert_int_eq(cfg_set_metadata_program("program", NULL), 0);
	ck_assert_int_eq(cfg_init(), 0);
	ck_assert_ptr_eq(cfg_get_metadata_program(), NULL);
}
END_TEST

START_TEST(test_check)
{
	ck_assert_int_eq(cfg_check(NULL), 0);
}
END_TEST

START_TEST(test_file_open)
{
	const char	*path = BUILDDIR "/check_cfg-file.xml";
	struct stat	 expected, opened;
	int		 fd, saved;

	ck_assert_int_eq(cfg_file_open(""), -1);

	hooks_capture_log();
	create_file_(path);
	ck_assert_int_eq(chmod(path, 0600), 0);
	ck_assert_int_eq(stat(path, &expected), 0);
	fd = cfg_file_open(path);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(fcntl(fd, F_GETFL) & O_ACCMODE, O_RDONLY);
	ck_assert_int_eq(fstat(fd, &opened), 0);
	ck_assert(expected.st_dev == opened.st_dev);
	ck_assert(expected.st_ino == opened.st_ino);
	ck_assert_int_eq(close(fd), 0);

	saved = dup(STDIN_FILENO);
	(void)close(STDIN_FILENO);
	fd = cfg_file_open(path);
	if (0 <= saved) {
		ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
		ck_assert_int_eq(close(saved), 0);
	}
	ck_assert_int_eq(fd, STDIN_FILENO);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_file_open_fails)
{
	const char	*path = BUILDDIR "/check_cfg-file.xml";
	char		 expected[BUFSIZ];
	struct rlimit	 limit, full;
	int		 fd, result;

	create_file_(path);
	ck_assert_int_eq(chmod(path, 0600), 0);
	hooks_capture_log();
	fd = hooks_next_fd();
	ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &limit), 0);
	full = limit;
	full.rlim_cur = (rlim_t)fd;
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &full), 0);
	result = cfg_file_open(path);
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &limit), 0);

	ck_assert_int_eq(result, -1);
	(void)snprintf(expected, sizeof(expected), "%s: %s", path,
	    strerror(EMFILE));
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(hooks_next_fd(), fd);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

static void
create_file_(const char *path)
{
	FILE	*fp;

	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	ck_assert_int_eq(fclose(fp), 0);
}

START_TEST(test_file_open_modes)
{
	const char	*path = BUILDDIR "/check_cfg-file.xml";
	const struct {
		mode_t		 mode;
		const char	*logged;
		int		 priority;
	} accepted[] = {
		{ 0600, NULL, 0 },
		{ 0640, BUILDDIR "/check_cfg-file.xml: group readable",
		    LOG_NOTICE },
		{ 0644, BUILDDIR "/check_cfg-file.xml: world readable",
		    LOG_WARNING }
	};
	size_t		 i;
	int		 fd;

	hooks_capture_log();
	log_set_verbosity(1);
	create_file_(path);
	for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
		ck_assert_int_eq(chmod(path, accepted[i].mode), 0);
		fd = cfg_file_open(path);
		ck_assert_int_ge(fd, 0);
		ck_assert_int_eq(close(fd), 0);
		if (NULL == accepted[i].logged) {
			ck_assert_ptr_eq(hooks_logged(), NULL);
			continue;
		}
		ck_assert_str_eq(hooks_logged(), accepted[i].logged);
		ck_assert_int_eq(hooks_logged_priority(),
		    accepted[i].priority);
	}
	log_set_verbosity(0);
	ck_assert_int_eq(chmod(path, 0666), 0);
	ck_assert_int_eq(cfg_file_open(path), -1);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_file_open_world_writeable_dir)
{
	(void)unlink(BUILDDIR "/check_cfg-shared/cfg.xml");
	(void)rmdir(BUILDDIR "/check_cfg-shared");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_cfg-shared", 0700), 0);
	create_file_(BUILDDIR "/check_cfg-shared/cfg.xml");
	ck_assert_int_eq(chmod(BUILDDIR "/check_cfg-shared/cfg.xml", 0600), 0);
	ck_assert_int_eq(chmod(BUILDDIR "/check_cfg-shared", 0777), 0);

	ck_assert_int_eq(cfg_file_open(BUILDDIR "/check_cfg-shared/cfg.xml"),
	    -1);

	ck_assert_int_eq(unlink(BUILDDIR "/check_cfg-shared/cfg.xml"), 0);
	ck_assert_int_eq(rmdir(BUILDDIR "/check_cfg-shared"), 0);
}
END_TEST

START_TEST(test_program_name)
{
	ck_assert_ptr_eq(cfg_get_program_name(), NULL);
	TEST_STRLCPY(cfg_set_program_name, cfg_get_program_name, PATH_MAX);
}
END_TEST

START_TEST(test_program_config_type)
{
	const char	*errstr = NULL;

	ck_assert_int_eq(cfg_set_program_config_type(
	    (enum cfg_config_type)(CFG_TYPE_MAX + 1), &errstr), -1);
	ck_assert_str_eq(errstr, "invalid");
	ck_assert_int_eq(cfg_set_program_config_type(CFG_TYPE_XMLFILE, NULL),
	    0);
	ck_assert_int_eq(cfg_get_program_config_type(), CFG_TYPE_XMLFILE);
}
END_TEST

START_TEST(test_program_config_file)
{
	ck_assert_ptr_eq(cfg_get_program_config_file(), NULL);
	TEST_STRLCPY(cfg_set_program_config_file, cfg_get_program_config_file,
	    PATH_MAX);
}
END_TEST

START_TEST(test_program_pid_file)
{
	ck_assert_ptr_eq(cfg_get_program_pid_file(), NULL);
	TEST_STRLCPY(cfg_set_program_pid_file, cfg_get_program_pid_file,
	    PATH_MAX);
}
END_TEST

START_TEST(test_program_quiet_stderr)
{
	ck_assert_int_eq(cfg_set_program_quiet_stderr(-1, NULL), 0);
	ck_assert_int_eq(cfg_get_program_quiet_stderr(), 1);
	ck_assert_int_eq(cfg_set_program_quiet_stderr(0, NULL), 0);
	ck_assert_int_eq(cfg_get_program_quiet_stderr(), 0);
}
END_TEST

START_TEST(test_program_rtstatus_output)
{
	ck_assert_int_eq(cfg_set_program_rtstatus_output(-1, NULL), 0);
	ck_assert_int_eq(cfg_get_program_rtstatus_output(), 1);
	ck_assert_int_eq(cfg_set_program_rtstatus_output(0, NULL), 0);
	ck_assert_int_eq(cfg_get_program_rtstatus_output(), 0);
}
END_TEST

START_TEST(test_program_verbosity)
{
	ck_assert_int_eq(cfg_set_program_verbosity(2000, NULL), 0);
	ck_assert_int_eq(cfg_get_program_verbosity(), 2000);
}
END_TEST

START_TEST(test_is_live)
{
	cfg_intake_list_t	intakes = cfg_get_intakes();
	cfg_stream_list_t	streams = cfg_get_streams();
	cfg_stream_t		s = cfg_stream_list_get(streams, "s");
	cfg_intake_t		i;

	ck_assert_int_eq(cfg_stream_set_encoder(s, streams, "E", NULL), 0);
	ck_assert_int_eq(cfg_decoder_set_program(cfg_decoder_list_get(
	    cfg_get_decoders(), "live"), cfg_get_decoders(), "cat", NULL), 0);
	ck_assert_int_eq(cfg_is_live(s), 0);
	i = cfg_intake_list_get(intakes, CFG_DEFAULT);
	ck_assert_int_eq(cfg_intake_set_type(i, intakes, "stdin", NULL), 0);
	ck_assert_int_ne(cfg_is_live(s), 0);

	ck_assert_int_eq(cfg_stream_set_intake(s, streams, "I", NULL), 0);
	ck_assert_int_eq(cfg_is_live(s), 0);
	i = cfg_intake_list_get(intakes, "I");
	ck_assert_int_eq(cfg_intake_set_type(i, intakes, "playlist", NULL), 0);
	ck_assert_int_eq(cfg_is_live(s), 0);
	ck_assert_int_eq(cfg_intake_set_type(i, intakes, "stdin", NULL), 0);
	ck_assert_int_ne(cfg_is_live(s), 0);

	ck_assert_int_eq(cfg_stream_set_encoder(s, streams, NULL, NULL), 0);
	ck_assert_int_eq(cfg_is_live(s), 0);
	ck_assert_int_eq(cfg_stream_set_encoder(s, streams, "E", NULL), 0);
	ck_assert_int_eq(cfg_decoder_set_program(cfg_decoder_list_get(
	    cfg_get_decoders(), "live"), cfg_get_decoders(), "cat @T@", NULL),
	    0);
	ck_assert_int_eq(cfg_is_live(s), 0);
}
END_TEST

START_TEST(test_metadata_program)
{
	ck_assert_ptr_eq(cfg_get_metadata_program(), NULL);
	TEST_STRLCPY(cfg_set_metadata_program, cfg_get_metadata_program,
	    PATH_MAX);
}
END_TEST

START_TEST(test_metadata_format_str)
{
	const char	*errstr2;

	TEST_XSTRDUP(cfg_set_metadata_format_str,
	    cfg_get_metadata_format_str);

	ck_assert_int_eq(cfg_set_metadata_format_str("test", NULL), 0);

	errstr2 = NULL;
	ck_assert_int_eq(cfg_set_metadata_format_str(PLACEHOLDER_METADATA,
	    &errstr2), -1);
	ck_assert_ptr_ne(errstr2, NULL);
	ck_assert_str_eq(errstr2,
	    "prohibited placeholder " PLACEHOLDER_METADATA);

	ck_assert_int_eq(cfg_set_metadata_format_str("@a@t@", NULL), -1);
	errstr2 = NULL;
	ck_assert_int_eq(cfg_set_metadata_format_str("@a@t@", &errstr2), -1);
	ck_assert_ptr_ne(errstr2, NULL);
	ck_assert_str_eq(errstr2, "overlapping placeholders");
	errstr2 = NULL;
	ck_assert_int_eq(cfg_set_metadata_format_str("x @T@M@ y", &errstr2),
	    -1);
	ck_assert_ptr_ne(errstr2, NULL);
	ck_assert_str_eq(errstr2, "overlapping placeholders");
	ck_assert_int_eq(cfg_set_metadata_format_str(
	    "@@a@ @a@@ @a@x@ @a@ t@ @x@y@ user@example.org", NULL), 0);

	ck_assert_int_eq(cfg_set_metadata_format_str(
	    PLACEHOLDER_TRACK PLACEHOLDER_TRACK PLACEHOLDER_NAME PLACEHOLDER_NAME
	    PLACEHOLDER_STRING PLACEHOLDER_STRING
	    PLACEHOLDER_ARTIST PLACEHOLDER_ARTIST
	    PLACEHOLDER_TITLE PLACEHOLDER_TITLE
	    PLACEHOLDER_ALBUM PLACEHOLDER_ALBUM, NULL), 0);
}
END_TEST

START_TEST(test_metadata_refresh_interval)
{
	ck_assert_int_eq(cfg_get_metadata_refresh_interval(), -1);

	TEST_INTNUM(cfg_set_metadata_refresh_interval,
	    cfg_get_metadata_refresh_interval);
}
END_TEST

START_TEST(test_metadata_normalize_strings)
{
	TEST_BOOLEAN(cfg_set_metadata_normalize_strings,
	    cfg_get_metadata_normalize_strings);
}
END_TEST

START_TEST(test_metadata_no_updates)
{
	TEST_BOOLEAN(cfg_set_metadata_no_updates,
	    cfg_get_metadata_no_updates);
}
END_TEST

Suite *
cfg_suite(void)
{
	Suite	*s;
	TCase	*tc_core;
	TCase	*tc_program;
	TCase	*tc_metadata;

	s = suite_create("Config");

	tc_core = tcase_create("Core");
	tcase_add_checked_fixture(tc_core, setup_checked, teardown_checked);
	tcase_add_test(tc_core, test_init_exit);
	tcase_add_test(tc_core, test_check);
	tcase_add_test(tc_core, test_file_open);
	tcase_add_test(tc_core, test_file_open_fails);
	tcase_add_test(tc_core, test_file_open_modes);
	tcase_add_test(tc_core, test_file_open_world_writeable_dir);
	suite_add_tcase(s, tc_core);

	tc_program = tcase_create("Program");
	tcase_add_checked_fixture(tc_program, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_program, test_program_name);
	tcase_add_test(tc_program, test_program_config_type);
	tcase_add_test(tc_program, test_program_config_file);
	tcase_add_test(tc_program, test_program_pid_file);
	tcase_add_test(tc_program, test_program_quiet_stderr);
	tcase_add_test(tc_program, test_program_rtstatus_output);
	tcase_add_test(tc_program, test_program_verbosity);
	suite_add_tcase(s, tc_program);

	tc_metadata = tcase_create("Metadata");
	tcase_add_checked_fixture(tc_metadata, setup_checked,
	    teardown_checked);
	tcase_add_test(tc_metadata, test_is_live);
	tcase_add_test(tc_metadata, test_metadata_program);
	tcase_add_test(tc_metadata, test_metadata_format_str);
	tcase_add_test(tc_metadata, test_metadata_refresh_interval);
	tcase_add_test(tc_metadata, test_metadata_normalize_strings);
	tcase_add_test(tc_metadata, test_metadata_no_updates);
	suite_add_tcase(s, tc_metadata);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < log_init(NULL))
		ck_abort_msg("setup_checked failed");
	hooks_trust_environment();
}

void
teardown_checked(void)
{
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

	s = cfg_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
