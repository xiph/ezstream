#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <check.h>

#include "log.h"

#include "hooks.h"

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

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
