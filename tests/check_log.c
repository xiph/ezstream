#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>
#include <wchar.h>

#include <check.h>

#include "attributes.h"
#include "log.h"
#include "log_private.h"

#include "hooks.h"

static void	note_out_of_memory_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

Suite * log_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

START_TEST(test_log)
{
	unsigned int	verbosity;

	ck_assert_int_eq(log_syserr(ALERT, 0, "alert"), 0);

	verbosity = 0;
	log_set_verbosity(verbosity);
	ck_assert_int_ne(log_alert("alert"), 0);
	ck_assert_int_ne(log_syserr(ALERT, EINVAL, "alert"), 0);
	ck_assert_int_ne(log_syserr(ALERT, EINVAL, NULL), 0);
	ck_assert_int_ne(log_error("error"), 0);
	ck_assert_int_ne(log_syserr(ERROR, EINVAL, "error"), 0);
	ck_assert_int_ne(log_warning("warning"), 0);
	ck_assert_int_ne(log_syserr(WARNING, EINVAL, "warning"), 0);

	ck_assert_int_eq(log_notice("notice"), 0);
	ck_assert_int_eq(log_syserr(NOTICE, EINVAL, "notice"), 0);
	log_set_verbosity(++verbosity);
	ck_assert_int_ne(log_notice("notice"), 0);
	ck_assert_int_ne(log_syserr(NOTICE, EINVAL, "notice"), 0);

	ck_assert_int_eq(log_info("info"), 0);
	ck_assert_int_eq(log_syserr(INFO, EINVAL, "info"), 0);
	log_set_verbosity(++verbosity);
	ck_assert_int_ne(log_info("info"), 0);
	ck_assert_int_ne(log_syserr(INFO, EINVAL, "info"), 0);

	ck_assert_int_eq(log_debug("debug"), 0);
	ck_assert_int_eq(log_syserr(DEBUG, EINVAL, "debug"), 0);
	log_set_verbosity(++verbosity);
	ck_assert_int_ne(log_debug("debug"), 0);
	ck_assert_int_ne(log_syserr(DEBUG, EINVAL, "debug"), 0);
}
END_TEST

START_TEST(test_log_messages)
{
	const struct {
		int		 (*log)(const char *, ...);
		enum log_levels	 level;
		int		 priority;
		unsigned int	 verbosity;
	}		 levels[] = {
		{ log_alert, ALERT, LOG_ALERT, 0 },
		{ log_error, ERROR, LOG_ERR, 0 },
		{ log_warning, WARNING, LOG_WARNING, 0 },
		{ log_notice, NOTICE, LOG_NOTICE, 1 },
		{ log_info, INFO, LOG_INFO, 2 },
		{ log_debug, DEBUG, LOG_DEBUG, 3 }
	};
	char		 expected[BUFSIZ];
	size_t		 i;

	for (i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
		hooks_capture_log();
		if (0 < levels[i].verbosity) {
			log_set_verbosity(levels[i].verbosity - 1);
			ck_assert_int_eq(levels[i].log("%s", "quiet"), 0);
			ck_assert_int_eq(log_syserr(levels[i].level, EINVAL,
			    "quiet"), 0);
		}
		log_set_verbosity(levels[i].verbosity);
		ck_assert_int_eq(log_syserr(levels[i].level, 0, "none"), 0);
		ck_assert_ptr_eq(hooks_logged(), NULL);

		ck_assert_int_eq(levels[i].log("%s %d", "test", 1), 1);
		ck_assert_str_eq(hooks_logged(), "test 1");
		ck_assert_int_eq(hooks_logged_priority(), levels[i].priority);

		ck_assert_int_eq(log_syserr(levels[i].level, EINVAL, "test"),
		    1);
		(void)snprintf(expected, sizeof(expected), "test: %s",
		    strerror(EINVAL));
		ck_assert_str_eq(hooks_logged(), expected);
		ck_assert_int_eq(hooks_logged_priority(), levels[i].priority);

		ck_assert_int_eq(log_syserr(levels[i].level, EINVAL, NULL), 1);
		ck_assert_str_eq(hooks_logged(), strerror(EINVAL));
		hooks_restore();
	}
}
END_TEST

/* What it shows can't control the terminal, and everything else stays. */
START_TEST(test_log_control_characters)
{
	const struct {
		const char	*text;
		const char	*logged;
	}		 texts[] = {
		{ "\033[31mred\033]0;title\007",
		    "\\033[31mred\\033]0;title\\007" },
		{ "one\ntwo\tthree\r", "one\\012two\\011three\\015" },
		{ "\001\037 ~\177", "\\001\\037 ~\\177" },
		{ "\302\200\302\233\302\237",
		    "\\302\\200\\302\\233\\302\\237" },
		{ "\302\177", "\302\\177" },
		{ "\302\240", "\302\240" },
		{ "\303\204\303\233 \342\200\223",
		    "\303\204\303\233 \342\200\223" },
		{ "\304\233\302", "\304\233\302" },
		{ "%s%n\033%d", "%s%n\\033%d" },
		{ "C:\\033\\", "C:\\033\\" },
		{ "", "" }
	};
	char		 text[5001], expected[4 * sizeof(text)];
	size_t		 i;

	hooks_capture_log();
	for (i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
		ck_assert_int_eq(log_error("%s", texts[i].text), 1);
		ck_assert_str_eq(hooks_logged(), texts[i].logged);
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	}
	ck_assert_int_eq(log_warning("%s (%d): %s", "\033", 5, "\n"), 1);
	ck_assert_str_eq(hooks_logged(), "\\033 (5): \\012");
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
	ck_assert_int_eq(log_syserr(ALERT, EINVAL, "\033"), 1);
	ck_assert_int_eq(strncmp(hooks_logged(), "\\033: ", 6), 0);

	memset(text, '\033', sizeof(text) - 1);
	text[sizeof(text) - 1] = '\0';
	for (i = 0; i < sizeof(text) - 1; i++)
		memcpy(&expected[4 * i], "\\033", 5);
	ck_assert_int_eq(log_error("%s", text), 1);
	ck_assert_int_eq(strcmp(hooks_logged(), expected), 0);
}
END_TEST

static int	num_logged;

static void
count_log_(int priority, const char *fmt, va_list ap)
{
	(void)fmt;
	(void)ap;
	ck_assert_int_eq(priority, LOG_ALERT);
	num_logged++;
}

/* libc can't format it, and may say so. */
START_TEST(test_log_invalid_text)
{
	const wchar_t	invalid[] = { 0x7ffffff0, 0 };

	hooks_capture_log();
	log_libc.vsyslog = count_log_;
	num_logged = 0;
	ck_assert_int_eq(log_alert("%ls", invalid), 1);
	ck_assert_int_eq(num_logged, 1);
}
END_TEST

static void *
no_memory_(size_t num, size_t size)
{
	(void)num;
	(void)size;

	return (NULL);
}

static void
note_out_of_memory_(int priority, const char *fmt, va_list ap)
{
	char	text[32];

	(void)vsnprintf(text, sizeof(text), fmt, ap);
	if (LOG_ALERT != priority || 0 != strcmp(text, "out of memory"))
		_exit(3);
	num_logged++;
}

static void
expect_one_(void)
{
	if (1 != num_logged)
		_exit(2);
}

START_TEST(test_log_out_of_memory)
{
	hooks_capture_log();
	log_libc.calloc = no_memory_;
	log_libc.vsyslog = note_out_of_memory_;
	num_logged = 0;
	ck_assert_int_eq(atexit(expect_one_), 0);
	(void)log_error("%s", "another text");
}
END_TEST

Suite *
log_suite(void)
{
	Suite	*s;
	TCase	*tc_log;

	s = suite_create("Log");

	tc_log = tcase_create("Log");
	tcase_add_checked_fixture(tc_log, setup_checked, teardown_checked);
	tcase_add_test(tc_log, test_log);
	tcase_add_test(tc_log, test_log_messages);
	tcase_add_test(tc_log, test_log_control_characters);
	tcase_add_test(tc_log, test_log_invalid_text);
	suite_add_tcase(s, tc_log);

	return (s);
}

void
setup_checked(void)
{
	if (0 < log_init("check_log"))
		ck_abort_msg("setup_checked failed");
}

void
teardown_checked(void)
{
	log_set_verbosity(0);
	hooks_restore();
	log_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = log_suite();
	sr = srunner_create(s);
	if (CK_NOFORK != srunner_fork_status(sr)) {
		TCase	*tc_exit;

		tc_exit = tcase_create("LogExit");
		tcase_add_exit_test(tc_exit, test_log_out_of_memory, 1);
		suite_add_tcase(s, tc_exit);
	}

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
