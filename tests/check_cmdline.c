#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <sys/stat.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <check.h>

#include "cfg.h"
#include "cmdline.h"
#include "confine.h"

#define TEST_FILE	BUILDDIR "/check_cmdline-file"
#define NUM_ENTRIES	100
#define USAGE								\
	"usage: check_cmdline [-hqrVv] -c cfgfile [-p pidfile]\n"	\
	"       check_cmdline -s file\n"

static int	redirect_(int, const char *, int);
static void	restore_(int, int);
static void	read_file_(const char *, char *, size_t);
static int	parse_(const char *, const char *, const char *);
static int	compare_entries_(const void *, const void *);
static void	expect_shuffled_(const char *);

Suite * cmdline_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static char	out[BUFSIZ];
static char	err[BUFSIZ];
static int	exit_status;

static int
redirect_(int fd, const char *path, int flags)
{
	int	saved, target;

	ck_assert_int_eq(fflush(NULL), 0);
	saved = fcntl(fd, F_DUPFD, 3);
	target = open(path, flags, S_IRUSR|S_IWUSR);
	if (0 > saved || 0 > target || fd != dup2(target, fd))
		ck_abort_msg("cannot redirect");
	(void)close(target);

	return (saved);
}

static void
restore_(int fd, int saved)
{
	(void)fflush(NULL);
	(void)dup2(saved, fd);
	(void)close(saved);
}

static void
read_file_(const char *path, char *buf, size_t size)
{
	FILE	*fp = fopen(path, "r");

	ck_assert_ptr_ne(fp, NULL);
	buf[fread(buf, 1, size - 1, fp)] = '\0';
	ck_assert_int_eq(fclose(fp), 0);
	ck_assert_int_eq(unlink(path), 0);
}

static int
parse_(const char *option, const char *argument, const char *input)
{
	/* getopt() keeps a pointer into the arguments between calls. */
	static char	 args[3][PATH_MAX];
	char		*argv[] = { args[0], NULL, NULL, NULL };
	int		 argc = 1;
	int		 saved_in, saved_out, saved_err, ret;

	(void)snprintf(args[0], sizeof(args[0]), "check_cmdline");
	if (option) {
		(void)snprintf(args[1], sizeof(args[1]), "%s", option);
		argv[argc++] = args[1];
	}
	if (argument) {
		(void)snprintf(args[2], sizeof(args[2]), "%s", argument);
		argv[argc++] = args[2];
	}

	exit_status = 42;
	saved_in = redirect_(STDIN_FILENO, input, O_RDONLY);
	saved_out = redirect_(STDOUT_FILENO, BUILDDIR "/check_cmdline-out",
	    O_CREAT|O_TRUNC|O_WRONLY);
	saved_err = redirect_(STDERR_FILENO, BUILDDIR "/check_cmdline-err",
	    O_CREAT|O_TRUNC|O_WRONLY);
	ret = cmdline_parse(argc, argv, &exit_status);
	restore_(STDERR_FILENO, saved_err);
	restore_(STDOUT_FILENO, saved_out);
	restore_(STDIN_FILENO, saved_in);

	read_file_(BUILDDIR "/check_cmdline-out", out, sizeof(out));
	read_file_(BUILDDIR "/check_cmdline-err", err, sizeof(err));

	return (ret);
}

static int
compare_entries_(const void *a, const void *b)
{
	const int	*x = a, *y = b;

	return (*x - *y);
}

static void
expect_shuffled_(const char *text)
{
	int	entries[NUM_ENTRIES];
	int	i, len, num_moved = 0;

	for (i = 0; i < NUM_ENTRIES; i++) {
		ck_assert_int_eq(sscanf(text, "%d.ogg\n%n", &entries[i],
		    &len), 1);
		text += len;
		if (i != entries[i])
			num_moved++;
	}
	ck_assert_str_eq(text, "");
	ck_assert_int_gt(num_moved, 0);
	qsort(entries, NUM_ENTRIES, sizeof(entries[0]), compare_entries_);
	for (i = 0; i < NUM_ENTRIES; i++)
		ck_assert_int_eq(entries[i], i);
}

START_TEST(test_configfile)
{
	char	*argv[] =
	{
		"check_cmdline", "-c", EXAMPLESDIR "/ezstream-full.xml" , NULL
	};
	int	 argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1;
	int	 ret;

	ret = 42;
	ck_assert_int_eq(cmdline_parse(argc, argv, &ret), 0);
	ck_assert_int_eq(ret, 42);
	ck_assert_int_eq(cfg_get_program_config_type(), CFG_TYPE_XMLFILE);
	ck_assert_str_eq(cfg_get_program_config_file(),
	    EXAMPLESDIR "/ezstream-full.xml");
	ck_assert_str_eq(cfg_get_program_name(), "check_cmdline");
}
END_TEST

START_TEST(test_help)
{
	ck_assert_int_eq(parse_("-h", NULL, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 0);
	ck_assert_str_eq(out, "");
	ck_assert_str_eq(err, USAGE "\n"
	    "    -c cfgfile  use XML configuration in cfgfile\n"
	    "    -h          print this help and exit\n"
	    "    -p pidfile  write PID to pidfile\n"
	    "    -q          suppress STDERR output from external en-/decoders\n"
	    "    -r          show real-time stream information on stdout\n"
	    "    -s file     read lines from file, shuffle, print to STDOUT, then exit\n"
	    "    -V          print the version number and exit\n"
	    "    -v          increase logging verbosity\n");
}
END_TEST

START_TEST(test_pidfile)
{
	char	*argv[] =
	{
		"check_cmdline", "-p", "PIDFILE-TEST" , NULL
	};
	int	 argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1;
	int	 ret;

	ck_assert_ptr_eq(cfg_get_program_pid_file(), NULL);
	ck_assert_int_eq(cmdline_parse(argc, argv, &ret), -1);
	ck_assert_int_eq(ret, 2);
	ck_assert_str_eq(cfg_get_program_pid_file(), "PIDFILE-TEST");
}
END_TEST

START_TEST(test_quiet_stderr)
{
	char	*argv[] = { "check_cmdline", "-q", NULL };
	int	 argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1;
	int	 ret;

	ck_assert_int_eq(cfg_get_program_quiet_stderr(), 0);
	ck_assert_int_eq(cmdline_parse(argc, argv, &ret), -1);
	ck_assert_int_eq(ret, 2);
	ck_assert_int_ne(cfg_get_program_quiet_stderr(), 0);
}
END_TEST

START_TEST(test_rtstatus_output)
{
	char	*argv[] = { "check_cmdline", "-r", NULL };
	int	 argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1;
	int	 ret;

	ck_assert_int_eq(cfg_get_program_rtstatus_output(), 0);
	ck_assert_int_eq(cfg_get_program_quiet_stderr(), 0);
	ck_assert_int_eq(cmdline_parse(argc, argv, &ret), -1);
	ck_assert_int_eq(ret, 2);
	ck_assert_int_ne(cfg_get_program_rtstatus_output(), 0);
	ck_assert_int_ne(cfg_get_program_quiet_stderr(), 0);
}
END_TEST

START_TEST(test_shuffle)
{
	FILE	*fp;
	int	 i;

	fp = fopen(TEST_FILE, "w");
	ck_assert_ptr_ne(fp, NULL);
	for (i = 0; i < NUM_ENTRIES; i++)
		ck_assert_int_gt(fprintf(fp, "%d.ogg\n", i), 0);
	ck_assert_int_eq(fclose(fp), 0);

	ck_assert_int_eq(parse_("-s", TEST_FILE, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 0);
	ck_assert_str_eq(err, "");
	expect_shuffled_(out);

	ck_assert_int_eq(parse_("-s", "-", TEST_FILE), -1);
	ck_assert_int_eq(exit_status, 0);
	ck_assert_str_eq(err, "");
	expect_shuffled_(out);

	ck_assert_int_eq(unlink(TEST_FILE), 0);
	ck_assert_int_eq(parse_("-s", TEST_FILE, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 1);
	ck_assert_str_eq(out, "");
}
END_TEST

START_TEST(test_version)
{
	char	confinement[256], expected[512];

	confine_describe(confinement, sizeof(confinement));
	(void)snprintf(expected, sizeof(expected),
	    PACKAGE_NAME " version " PACKAGE_VERSION " (confinement %s)\n",
	    confinement);
	ck_assert_int_eq(parse_("-V", NULL, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 0);
	ck_assert_str_eq(out, expected);
	ck_assert_str_eq(err, "");
}
END_TEST

START_TEST(test_verbose)
{
	char	*argv[] = { "check_cmdline", "-v", NULL };
	char	*argv2[] = { "check_cmdline", "-v", "-v", NULL };
	char	*argv3[] = { "check_cmdline", "-v", "-v", "-v", NULL };
	int	 argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1;
	int	 argc2 = (int)(sizeof(argv2) / sizeof(argv2[0])) - 1;
	int	 argc3 = (int)(sizeof(argv3) / sizeof(argv3[0])) - 1;
	int	 ret;

	ck_assert_uint_eq(cfg_get_program_verbosity(), 0);
	ck_assert_int_eq(cmdline_parse(argc, argv, &ret), -1);
	ck_assert_uint_eq(cfg_get_program_verbosity(), 1);

	ck_assert_int_eq(cmdline_parse(argc2, argv2, &ret), -1);
	ck_assert_uint_eq(cfg_get_program_verbosity(), 2);

	ck_assert_int_eq(cmdline_parse(argc3, argv3, &ret), -1);
	ck_assert_uint_eq(cfg_get_program_verbosity(), 3);

	ck_assert_int_eq(ret, 2);
}
END_TEST

START_TEST(test_invalid)
{
	const char	*usage;

	ck_assert_int_eq(parse_("-x", NULL, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 2);
	ck_assert_str_eq(out, "");
	usage = strstr(err, "usage: ");
	ck_assert_ptr_ne(usage, NULL);
	ck_assert_str_eq(usage, USAGE);
}
END_TEST

START_TEST(test_empty_arguments)
{
	ck_assert_int_eq(parse_("-c", "", "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 2);
	ck_assert_str_eq(out, "");
	ck_assert_str_eq(err, "-c: argument empty\n" USAGE);

	ck_assert_int_eq(parse_("-p", "", "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 2);
	ck_assert_str_eq(out, "");
	ck_assert_str_eq(err, "-p: argument empty\n" USAGE);
}
END_TEST

START_TEST(test_no_configfile)
{
	ck_assert_int_eq(parse_(NULL, NULL, "/dev/null"), -1);
	ck_assert_int_eq(exit_status, 2);
	ck_assert_str_eq(out, "");
	ck_assert_str_eq(err, "either -c or -s must be provided\n" USAGE);
}
END_TEST

Suite *
cmdline_suite(void)
{
	Suite	*s;
	TCase	*tc_cmdline;

	s = suite_create("CmdLine");

	tc_cmdline = tcase_create("CmdLine");
	tcase_add_checked_fixture(tc_cmdline, setup_checked, teardown_checked);
	tcase_add_test(tc_cmdline, test_no_configfile);
	tcase_add_test(tc_cmdline, test_empty_arguments);
	tcase_add_test(tc_cmdline, test_configfile);
	tcase_add_test(tc_cmdline, test_help);
	tcase_add_test(tc_cmdline, test_pidfile);
	tcase_add_test(tc_cmdline, test_quiet_stderr);
	tcase_add_test(tc_cmdline, test_rtstatus_output);
	tcase_add_test(tc_cmdline, test_shuffle);
	tcase_add_test(tc_cmdline, test_version);
	tcase_add_test(tc_cmdline, test_verbose);
	tcase_add_test(tc_cmdline, test_invalid);
	suite_add_tcase(s, tc_cmdline);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init())
		ck_abort_msg("setup_checked failed");
}

void
teardown_checked(void)
{
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = cmdline_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
