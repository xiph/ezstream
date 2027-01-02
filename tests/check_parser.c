#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "child_private.h"
#include "log.h"
#include "log_private.h"
#include "parser.h"
#include "parser_private.h"
#include "process.h"
#include "xalloc.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define PARSER_LIMIT_S	50
#define NUM_FDS 	64
#define CONFIG		BUILDDIR "/check_parser.xml"
#define LOG		BUILDDIR "/check_parser-messages"
#define ROLE_ENV	"CHECK_PARSER_ROLE"
#define EMPTY		"<ezstream></ezstream>\n"
#define SERVER		"<ezstream><servers><server><hostname>host" \
			    "</hostname><password>secret</password>" \
			    "</server></servers></ezstream>\n"
#define STREAMS 	"<ezstream><servers><server><hostname>host" \
			    "</hostname><password>secret</password>" \
			    "</server></servers><streams><stream><name>a" \
			    "</name><mountpoint>/a</mountpoint><format>Ogg" \
			    "</format></stream><stream><name>b</name>" \
			    "<mountpoint>/b</mountpoint><format>Ogg</format>" \
			    "</stream></streams></ezstream>\n"
#define INVALID 	"worker: 3: parser process sent invalid settings\n"

Suite * parser_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	no_memory_(struct imsgbuf *, int);
static int	refuse_once_(struct imsgbuf *);
static int	no_socket_(int, char *[]);
static void	send_settings_(int);
static void	send_unknown_(void);
static int	stand_in_(char *[]);
static int	poll_late_(struct pollfd *, nfds_t, int);
static int	clock_late_(clockid_t, struct timespec *);
static int	open_fds_(void);
static int	load_(const char *, const char *, const char *);
static void	expect_(const char *, const char *, int, const char *);
static void	expect_logged_(const char *);
static void	expect_error_(const char *, int);
static void	expect_passwords_(const char *);

static const char		*role = "worker";
static char			*self;
static struct parser_libc	 saved_libc;
static int			 num_polls, num_clocks, num_passwords;
static pid_t			 stopped;

static void
report_log_(int priority, const char *fmt, va_list ap)
{
	FILE	*file = fopen(LOG, "a");

	if (NULL == file)
		abort();
	(void)fprintf(file, "%s: %d: ", role, priority);
	(void)vfprintf(file, fmt, ap);
	(void)fprintf(file, "\n");
	(void)fclose(file);
}

static int
no_memory_(struct imsgbuf *buf, int fd)
{
	(void)buf;
	(void)fd;
	errno = ENOMEM;

	return (-1);
}

static int
refuse_once_(struct imsgbuf *buf)
{
	child_libc.imsgbuf_flush = imsgbuf_flush;
	(void)buf;
	errno = EMFILE;

	return (-1);
}

static int
no_socket_(int fd, char *argv[])
{
	(void)close(PROCESS_PARENT_CHANNEL);
	if (0 <= fd)
		(void)dup2(fd, PROCESS_PARENT_CHANNEL);

	return (parser_run(argv));
}

static void
send_settings_(int times)
{
	struct imsgbuf	buf;

	if (0 > imsgbuf_init(&buf, PROCESS_PARENT_CHANNEL))
		_exit(100);
	while (0 < times--)
		cfg_msg_compose(&buf);
	(void)imsgbuf_flush(&buf);
	imsgbuf_clear(&buf);
}

static void
send_unknown_(void)
{
	struct imsgbuf	buf;

	if (0 > imsgbuf_init(&buf, PROCESS_PARENT_CHANNEL))
		_exit(100);
	(void)imsg_compose(&buf, UINT16_MAX, 0, 0, -1, NULL, 0);
	(void)imsgbuf_flush(&buf);
	imsgbuf_clear(&buf);
}

static int
stand_in_(char *argv[])
{
	const char	*what = getenv(ROLE_ENV);
	char		 old[] = "0.0", noise[64];
	ssize_t 	 n;

	role = "parser";
	log_libc.vsyslog = report_log_;
	(void)alarm(PARSER_LIMIT_S);
	(void)signal(SIGPIPE, SIG_IGN);
	memset(noise, 'x', sizeof(noise));

	if (0 == strcmp(what, "arguments")) {
		log_error("%s, %s, %s, %s", argv[0], argv[1], argv[2],
		    argv[3]);
		return (1);
	}
	if (0 == strcmp(what, "old")) {
		argv[2] = old;
		return (parser_run(argv));
	}
	if (0 == strcmp(what, "no channel"))
		return (no_socket_(-1, argv));
	if (0 == strcmp(what, "no socket"))
		return (no_socket_(open("/dev/null", O_RDWR), argv));
	if (0 == strcmp(what, "no memory"))
		child_libc.imsgbuf_init = no_memory_;
	if (0 == strcmp(what, "refused"))
		child_libc.imsgbuf_flush = refuse_once_;
	if (0 == strcmp(what, "no worker"))
		(void)shutdown(PROCESS_PARENT_CHANNEL, SHUT_WR);
	if (0 == strcmp(what, "stop"))
		(void)kill(getpid(), SIGSTOP);

	if (0 == strcmp(what, "exit"))
		return (0);
	if (0 == strcmp(what, "raise"))
		(void)raise(SIGKILL);
	if (0 == strcmp(what, "raise TERM"))
		(void)raise(SIGTERM);
	if (0 == strcmp(what, "raise INT"))
		(void)raise(SIGINT);
	if (0 == strcmp(what, "raise in between")) {
		n = write(PROCESS_PARENT_CHANNEL, noise, 1);
		(void)n;
		(void)raise(SIGKILL);
	}
	if (0 == strcmp(what, "raise at the end")) {
		send_settings_(1);
		(void)raise(SIGKILL);
	}
	if (0 == strcmp(what, "fail at the end")) {
		send_settings_(1);
		return (1);
	}
	if (0 == strcmp(what, "noise")) {
		n = write(PROCESS_PARENT_CHANNEL, noise, sizeof(noise));
		(void)n;
		for (;;)
			(void)pause();
	}
	if (0 == strcmp(what, "unknown")) {
		send_unknown_();
		for (;;)
			(void)pause();
	}
	if (0 == strcmp(what, "twice")) {
		send_settings_(2);
		return (0);
	}

	/* What an earlier call has left behind is no error. */
	errno = EDOM;

	return (parser_run(argv));
}

/* The parser has stopped itself; nothing arrives until it continues. */
static int
poll_late_(struct pollfd *fds, nfds_t num, int timeout)
{
	struct stat	st;
	int		status;

	switch (num_polls++) {
	case 0:
		stopped = waitpid(-1, &status, WUNTRACED);
		if (!WIFSTOPPED(status))
			return (-1);
		if (0 > fstat(fds->fd, &st) || !S_ISSOCK(st.st_mode) ||
		    1 != num || POLLIN != fds->events)
			return (-1);
		return (10000 == timeout ? 0 : -1);
	case 1:
		if (-1 != timeout)
			return (-1);
		(void)kill(stopped, SIGCONT);
		break;
	default:
		break;
	}

	return (poll(fds, num, timeout));
}

static int
clock_late_(clockid_t id, struct timespec *now)
{
	ck_assert_int_eq(id, CLOCK_MONOTONIC);
	now->tv_sec = 0 == num_clocks++ ? 100 : 112;
	now->tv_nsec = 0;

	return (0);
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static int
load_(const char *path, const char *what, const char *config)
{
	FILE	*file = fopen(CONFIG, "w");
	int	 fd, num_fds, ret;

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fputs(config, file), 0);
	ck_assert_int_eq(fclose(file), 0);
	ck_assert_int_eq(setenv(ROLE_ENV, what, 1), 0);
	(void)unlink(LOG);
	ck_assert_int_eq(cfg_init(), 0);

	num_fds = open_fds_();
	fd = open(CONFIG, O_RDONLY);
	ck_assert_int_ge(fd, 0);
	(void)fflush(NULL);
	ret = parser_load(path, fd);
	ck_assert_int_eq(open_fds_(), num_fds + num_passwords);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);

	return (ret);
}

static void
expect_logged_(const char *expected)
{
	char	 text[1024];
	size_t	 len = 0;
	FILE	*file = fopen(LOG, "r");

	if (NULL != file) {
		len = fread(text, 1, sizeof(text) - 1, file);
		(void)fclose(file);
	}
	text[len] = '\0';
	ck_assert_str_eq(text, expected);
}

static void
expect_error_(const char *text, int error)
{
	char	expected[256];

	(void)snprintf(expected, sizeof(expected), "%s: %s\n", text,
	    strerror(error));
	expect_logged_(expected);
}

static void
expect_(const char *what, const char *config, int expected,
    const char *expected_log)
{
	ck_assert_int_eq(load_(self, what, config), expected);
	expect_logged_(expected_log);
}

START_TEST(test_parser_is_requested)
{
	char	 name[] = "ezstream", option[] = "-P", other[] = "-c";
	char	 text[] = "text";
	char	*argv[6];

	argv[0] = name;
	argv[1] = option;
	argv[2] = argv[3] = argv[4] = text;
	argv[5] = NULL;
	ck_assert_int_eq(parser_is_requested(4, argv), 1);
	ck_assert_int_eq(parser_is_requested(3, argv), 0);
	ck_assert_int_eq(parser_is_requested(5, argv), 0);
	argv[1] = other;
	ck_assert_int_eq(parser_is_requested(4, argv), 0);
}
END_TEST

START_TEST(test_parser_settings)
{
	const char	 start[] = "<ezstream><metadata><format_str>";
	const char	 end[] = "</format_str><refresh_interval>7"
			    "</refresh_interval></metadata></ezstream>\n";
	const size_t	 len = 1000000;
	char		*config;
	cfg_server_t	 server;

	ck_assert_int_eq(cfg_set_program_verbosity(2, NULL), 0);
	expect_("", SERVER, 0, "");
	ck_assert_uint_eq(cfg_get_program_verbosity(), 2);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 1);
	server = cfg_server_list_find(cfg_get_servers(), CFG_DEFAULT);
	ck_assert_ptr_ne(server, NULL);
	ck_assert_str_eq(cfg_server_get_hostname(server), "host");
	ck_assert_ptr_eq(cfg_server_get_password(server), NULL);

	config = xmalloc(sizeof(start) + len + sizeof(end));
	memcpy(config, start, sizeof(start));
	memset(&config[strlen(start)], 'x', len);
	memcpy(&config[strlen(start) + len], end, sizeof(end));
	expect_("", config, 0, "");
	xfree(config);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);
	ck_assert_int_eq(cfg_get_metadata_refresh_interval(), 7);
	ck_assert_ptr_ne(cfg_get_metadata_format_str(), NULL);
	ck_assert_uint_eq(strlen(cfg_get_metadata_format_str()), len);

	expect_("", EMPTY, 0, "");
	ck_assert_ptr_eq(cfg_get_metadata_format_str(), NULL);
}
END_TEST

static void
expect_passwords_(const char *what)
{
	cfg_server_t	server;

	num_passwords = 2;
	expect_(what, STREAMS, 0, "");
	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), 2);
	server = cfg_server_list_find(cfg_get_servers(), CFG_DEFAULT);
	ck_assert_ptr_ne(server, NULL);
	ck_assert_ptr_eq(cfg_server_get_password(server), NULL);
	ck_assert_int_eq(cfg_msg_read_passwords(), 0);
	ck_assert_str_eq(cfg_server_get_password(server), "secret");
}

START_TEST(test_parser_passwords)
{
	expect_passwords_("");
}
END_TEST

START_TEST(test_parser_send_refused)
{
	expect_passwords_("refused");
}
END_TEST

START_TEST(test_parser_arguments)
{
	expect_("arguments", EMPTY, -1, "parser: 3: ezstream: parser, -P, "
	    PACKAGE_VERSION ", " CONFIG "\n");
}
END_TEST

START_TEST(test_parser_bad_config)
{
	expect_("", "<ezstream>", -1, "parser: 3: " CONFIG
	    ": not well-formed XML\n");
	expect_("", "<ezstream><surprise/></ezstream>", 0, "parser: 4: " CONFIG
	    "[1]: unknown element in document root: surprise\n");
}
END_TEST

START_TEST(test_parser_dies)
{
	const char	expected[] =
			    "worker: 3: " CONFIG
			    ": parser process ended by signal 9\n";

	expect_("raise", EMPTY, -1, expected);
	expect_("raise in between", EMPTY, -1, expected);
	expect_("raise at the end", EMPTY, -1, expected);
}
END_TEST

START_TEST(test_parser_status_unknown)
{
	void	(*previous)(int);

	previous = signal(SIGCHLD, SIG_IGN);
	expect_("", SERVER, 0, "");
	expect_("raise", EMPTY, -1, INVALID);
	(void)signal(SIGCHLD, previous);
}
END_TEST

START_TEST(test_parser_asked)
{
	const char *const	what[] = { "raise TERM", "raise INT" };
	const int		signals[] = { SIGTERM, SIGINT };
	pid_t			pid;
	int			i, status;

	for (i = 0; i < 2; i++) {
		(void)fflush(NULL);
		pid = fork();
		ck_assert_int_ge(pid, 0);
		if (0 == pid) {
			(void)signal(signals[i], SIG_DFL);
			(void)load_(self, what[i], EMPTY);
			_exit(0);
		}
		ck_assert_int_eq(waitpid(pid, &status, 0), pid);
		ck_assert(WIFSIGNALED(status));
		ck_assert_int_eq(WTERMSIG(status), signals[i]);
		expect_logged_("");
	}
}
END_TEST

START_TEST(test_parser_invalid)
{
	expect_("exit", EMPTY, -1, INVALID);
	expect_("noise", EMPTY, -1, INVALID);
	expect_("unknown", EMPTY, -1, INVALID);
	expect_("twice", EMPTY, -1, INVALID);
}
END_TEST

START_TEST(test_parser_fails)
{
	const char	internal[] =
			    "parser: 3: -P: only ezstream itself uses this"
			    " option\n";

	expect_("no channel", EMPTY, -1, internal);
	expect_("no socket", EMPTY, -1, internal);
	expect_("old", EMPTY, -1, "parser: 3: this is ezstream "
	    PACKAGE_VERSION ", but ezstream 0.0 started it; start ezstream"
	    " again\n");
	expect_("fail at the end", EMPTY, -1, "");
	ck_assert_int_eq(load_(self, "no memory", EMPTY), -1);
	expect_error_("parser: 1: imsgbuf_init", ENOMEM);
}
END_TEST

START_TEST(test_parser_without_worker)
{
	ck_assert_int_eq(load_(self, "no worker", EMPTY), -1);
	expect_error_("parser: 3: cannot send the settings", EPIPE);
}
END_TEST

START_TEST(test_parser_late)
{
	char	expected[256];

	parser_libc.poll = poll_late_;
	parser_libc.clock_gettime = clock_late_;
	ck_assert_int_eq(load_(self, "stop", SERVER), 0);
	(void)snprintf(expected, sizeof(expected),
	    "worker: 4: still waiting for parser process %ld to read %s\n"
	    "worker: 4: waited 12 seconds for parser process %ld\n",
	    (long)stopped, CONFIG, (long)stopped);
	expect_logged_(expected);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 1);
}
END_TEST

START_TEST(test_parser_start_fails)
{
	ck_assert_int_eq(load_(BUILDDIR "/check_parser-missing", "", EMPTY),
	    -1);
	expect_error_("worker: 3: cannot start the parser process", ENOENT);
}
END_TEST

Suite *
parser_suite(void)
{
	Suite	*s;
	TCase	*tc_parser;

	s = suite_create("Parser");

	tc_parser = tcase_create("Parser");
	tcase_add_checked_fixture(tc_parser, setup_checked, teardown_checked);
	tcase_set_timeout(tc_parser, TEST_TIMEOUT_S);
	tcase_add_test(tc_parser, test_parser_is_requested);
	tcase_add_test(tc_parser, test_parser_settings);
	tcase_add_test(tc_parser, test_parser_passwords);
	tcase_add_test(tc_parser, test_parser_send_refused);
	tcase_add_test(tc_parser, test_parser_arguments);
	tcase_add_test(tc_parser, test_parser_bad_config);
	tcase_add_test(tc_parser, test_parser_dies);
	tcase_add_test(tc_parser, test_parser_status_unknown);
	tcase_add_test(tc_parser, test_parser_asked);
	tcase_add_test(tc_parser, test_parser_invalid);
	tcase_add_test(tc_parser, test_parser_fails);
	tcase_add_test(tc_parser, test_parser_without_worker);
	tcase_add_test(tc_parser, test_parser_late);
	tcase_add_test(tc_parser, test_parser_start_fails);
	suite_add_tcase(s, tc_parser);

	return (s);
}

void
setup_checked(void)
{
	if (0 < log_init("check_parser") || 0 > cfg_init() ||
	    0 > cfg_set_program_config_file(CONFIG, NULL))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_libc.vsyslog = report_log_;
	saved_libc = parser_libc;
	num_polls = num_clocks = num_passwords = 0;
}

void
teardown_checked(void)
{
	parser_libc = saved_libc;
	(void)unlink(CONFIG);
	(void)unlink(LOG);
	hooks_restore();
	cfg_exit();
	log_exit();
}

int
main(int argc, char *argv[])
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	if (1 < argc)
		return (stand_in_(argv));

	self = argv[0];
	s = parser_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
