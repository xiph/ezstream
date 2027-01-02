#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include "child.h"
#include "child_private.h"
#include "log.h"
#include "log_private.h"
#include "process.h"
#include "util.h"

#include "hooks.h"

#define TEST_TIMEOUT_S	60
#define CHILD_LIMIT_S	50
#define NUM_FDS 	64
#define LOG		BUILDDIR "/check_child-messages"
#define ROLE_ENV	"CHECK_CHILD_ROLE"
#define MAX_TRIES	200

Suite * child_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static void	report_log_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);
static int	no_memory_(struct imsgbuf *, int);
static int	no_message_(struct imsgbuf *, uint32_t, uint32_t, pid_t, int,
		    const void *, size_t);
static int	flush_refused_(struct imsgbuf *);
static int	write_refused_(struct imsgbuf *);
static int	note_pause_(const struct timespec *, struct timespec *);
static pid_t	waitpid_interrupted_(pid_t, int *, int);
static int	stand_in_(int, char *[]);
static int	open_fds_(void);
static void	start_(struct child *, const char *, const char *const []);
static void	expect_message_(struct child *, const char *);
static void	expect_logged_(const char *);
static void	expect_start_logged_(const struct child *, const char *);
static void	expect_end_(const char *, int, const char *);
static void	expect_nothing_left_(void);
static void	open_channel_(struct imsgbuf *, struct imsgbuf *);
static void	close_channel_(struct imsgbuf *);

static const char		*role = "parent";
static char			*self;
static struct child_libc	 saved_libc;
static int			 num_fds, num_waits, was_open;
static int			 num_refusals, refusal, num_flushes;
static long			 paused_ms;
static struct child		 killed;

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
no_message_(struct imsgbuf *buf, uint32_t type, uint32_t id, pid_t pid, int fd,
    const void *data, size_t len)
{
	(void)type;
	(void)id;
	(void)pid;
	(void)data;
	(void)len;

	return (no_memory_(buf, fd));
}

static int
flush_refused_(struct imsgbuf *buf)
{
	if (num_refusals < ++num_flushes)
		return (imsgbuf_flush(buf));
	errno = refusal;

	return (-1);
}

static int
write_refused_(struct imsgbuf *buf)
{
	if (num_refusals < ++num_flushes)
		return (imsgbuf_write(buf));
	errno = refusal;

	return (-1);
}

static int
note_pause_(const struct timespec *pause, struct timespec *left)
{
	(void)left;
	paused_ms += (long)pause->tv_sec * 1000 + pause->tv_nsec / 1000000;
	errno = EINTR;

	return (-1);
}

/* What a system may do when SIGCHLD is caught, with any status. */
static pid_t
waitpid_interrupted_(pid_t pid, int *status, int options)
{
	if (0 < num_waits++)
		return (waitpid(pid, status, options));
	if (NULL != status)
		*status = 77 << 8;
	errno = EINTR;

	return (-1);
}

static int
stand_in_(int argc, char *argv[])
{
	const char	*what = getenv(ROLE_ENV);
	char		 text[256], input[16], old[] = "0.0";
	struct imsgbuf	 channel;
	ssize_t 	 n;
	int		 ret;

	role = "child";
	log_libc.vsyslog = report_log_;
	(void)alarm(CHILD_LIMIT_S);

	if (0 == strcmp(what, "no channel"))
		(void)close(PROCESS_PARENT_CHANNEL);
	if (0 == strcmp(what, "no socket"))
		(void)dup2(open("/dev/null", O_RDWR), PROCESS_PARENT_CHANNEL);
	if (0 == strcmp(what, "old"))
		argv[2] = old;
	if (0 == strcmp(what, "no memory"))
		child_libc.imsgbuf_init = no_memory_;
	ret = child_init(argv, &channel);
	if (0 != ret)
		return (-1 == ret ? 5 : 6);

	if (0 == strncmp(what, "exit ", 5)) {
		imsgbuf_clear(&channel);
		return (atoi(&what[5]));
	}
	if (0 == strncmp(what, "raise ", 6))
		(void)raise(atoi(&what[6]));

	n = read(STDIN_FILENO, input, sizeof(input) - 1);
	input[0 < n ? n : 0] = '\0';
	(void)snprintf(text, sizeof(text), "%d, %s, %s, %s, %s, %s, %s, %d",
	    argc, argv[0], argv[1], argv[2], 3 < argc ? argv[3] : "",
	    4 < argc ? argv[4] : "", input,
	    FD_CLOEXEC == fcntl(channel.fd, F_GETFD));
	if (0 == strcmp(what, "no message"))
		child_libc.imsg_compose = no_message_;
	if (0 == strcmp(what, "refused")) {
		child_libc.imsgbuf_flush = flush_refused_;
		child_libc.nanosleep = note_pause_;
		num_refusals = MAX_TRIES;
		refusal = EMFILE;
	}
	child_send(&channel, 1, 2, -1, text, strlen(text) + 1);
	(void)signal(SIGTERM, SIG_IGN);
	for (;;)
		(void)pause();
}

static int
open_fds_(void)
{
	int	fd, num = 0;

	for (fd = 0; fd < NUM_FDS; fd++)
		num += (-1 != fcntl(fd, F_GETFD));

	return (num);
}

static void
start_(struct child *c, const char *what, const char *const args[])
{
	int	in[2];

	ck_assert_int_eq(setenv(ROLE_ENV, what, 1), 0);
	(void)unlink(LOG);
	num_fds = open_fds_();
	ck_assert_int_eq(pipe(in), 0);
	ck_assert_int_eq(write(in[1], "input", 5), 5);
	(void)fflush(NULL);
	ck_assert_int_eq(child_start(c, self, "test", "-t", args, in[0]), 0);
	ck_assert_int_eq(close(in[0]), 0);
	ck_assert_int_eq(close(in[1]), 0);
}

static void
expect_message_(struct child *c, const char *expected)
{
	struct imsg	msg;
	char		text[256];

	ck_assert_int_eq(imsgbuf_read(&c->channel), 1);
	ck_assert_int_eq(imsgbuf_get(&c->channel, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), 1);
	ck_assert_uint_eq(imsg_get_id(&msg), 2);
	ck_assert_uint_eq(imsg_get_len(&msg), strlen(expected) + 1);
	ck_assert_int_eq(imsg_get_data(&msg, text, imsg_get_len(&msg)), 0);
	ck_assert_str_eq(text, expected);
	imsg_free(&msg);
}

static void
expect_logged_(const char *expected)
{
	char	 text[4096];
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
expect_start_logged_(const struct child *c, const char *args)
{
	char	 expected[4096];
	char	*path = util_shellquote(self);

	(void)snprintf(expected, sizeof(expected),
	    "parent: 7: started test process %ld: %s '-t' '" PACKAGE_VERSION
	    "'%s\n", (long)c->pid, path, args);
	free(path);
	expect_logged_(expected);
}

static void
expect_nothing_left_(void)
{
	ck_assert_int_eq(open_fds_(), num_fds);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(errno, ECHILD);
}

static void
expect_end_(const char *what, int status, const char *logged)
{
	struct child	c;

	start_(&c, what, NULL);
	ck_assert_int_eq(child_end(&c), status);
	expect_nothing_left_();
	expect_logged_(logged);
}

START_TEST(test_child_start)
{
	const char	*const one[] = { "argument", NULL };
	const char	*const two[] = { "argument", "another", NULL };
	struct child	 c;

	log_set_verbosity(3);
	start_(&c, "", one);
	expect_message_(&c, "4, ezstream: test, -t, " PACKAGE_VERSION
	    ", argument, , input, 1");
	expect_start_logged_(&c, " 'argument'");
	child_kill(&c);
	expect_nothing_left_();

	start_(&c, "", two);
	expect_message_(&c, "5, ezstream: test, -t, " PACKAGE_VERSION
	    ", argument, another, input, 1");
	expect_start_logged_(&c, " 'argument' 'another'");
	child_kill(&c);
	expect_nothing_left_();

	start_(&c, "", NULL);
	expect_message_(&c, "3, ezstream: test, -t, " PACKAGE_VERSION
	    ", , , input, 1");
	expect_start_logged_(&c, "");
	child_kill(&c);
	expect_nothing_left_();
}
END_TEST

START_TEST(test_child_start_fails)
{
	struct child	c;
	char		expected[256];

	log_set_verbosity(3);
	(void)unlink(LOG);
	num_fds = open_fds_();
	ck_assert_int_eq(child_start(&c, BUILDDIR "/check_child-missing",
	    "test", "-t", NULL, STDIN_FILENO), -1);
	expect_nothing_left_();
	(void)snprintf(expected, sizeof(expected),
	    "parent: 3: cannot start the test process: %s\n",
	    strerror(ENOENT));
	expect_logged_(expected);
}
END_TEST

START_TEST(test_child_end)
{
	expect_end_("exit 0", 0, "");
	expect_end_("exit 3", 3, "");
	expect_end_("raise 9", -9, "");
}
END_TEST

START_TEST(test_child_end_interrupted)
{
	struct child	c;

	child_libc.waitpid = waitpid_interrupted_;
	num_waits = 0;
	expect_end_("exit 3", 3, "");
	ck_assert_int_eq(num_waits, 2);

	num_waits = 0;
	start_(&c, "", NULL);
	child_kill(&c);
	expect_nothing_left_();
	ck_assert_int_eq(num_waits, 2);
}
END_TEST

START_TEST(test_child_end_asked)
{
	const int	signals[] = { SIGTERM, SIGINT };
	char		what[16];
	pid_t		pid;
	int		i, status;

	for (i = 0; i < 2; i++) {
		(void)snprintf(what, sizeof(what), "raise %d", signals[i]);
		(void)fflush(NULL);
		pid = fork();
		ck_assert_int_ge(pid, 0);
		if (0 == pid) {
			(void)signal(signals[i], SIG_DFL);
			expect_end_(what, -1, "");
			_exit(0);
		}
		ck_assert_int_eq(waitpid(pid, &status, 0), pid);
		ck_assert(WIFSIGNALED(status));
		ck_assert_int_eq(WTERMSIG(status), signals[i]);
		expect_logged_("");
	}
}
END_TEST

START_TEST(test_child_end_status_unknown)
{
	void	(*previous)(int);

	previous = signal(SIGCHLD, SIG_IGN);
	expect_end_("exit 3", 0, "");
	(void)signal(SIGCHLD, previous);
}
END_TEST

START_TEST(test_child_init_fails)
{
	const char	internal[] =
			    "child: 3: -t: only ezstream itself uses this"
			    " option\n";
	char		expected[256];

	expect_end_("no channel", 5, internal);
	expect_end_("no socket", 5, internal);
	expect_end_("old", 5, "child: 3: this is ezstream " PACKAGE_VERSION
	    ", but ezstream 0.0 started it; start ezstream again\n");
	(void)snprintf(expected, sizeof(expected),
	    "child: 1: imsgbuf_init: %s\n", strerror(ENOMEM));
	expect_end_("no memory", 1, expected);
	(void)snprintf(expected, sizeof(expected),
	    "child: 1: imsg_compose: %s\n", strerror(ENOMEM));
	expect_end_("no message", 1, expected);
}
END_TEST

static pid_t
waitpid_watch_(pid_t pid, int *status, int options)
{
	was_open = -1 != fcntl(killed.channel.fd, F_GETFD);

	return (waitpid(pid, status, options));
}

/* A child that gets killed must not have the time to complain. */
START_TEST(test_child_kill)
{
	start_(&killed, "", NULL);
	child_libc.waitpid = waitpid_watch_;
	child_kill(&killed);
	ck_assert_int_eq(was_open, 1);
	ck_assert_int_eq(waitpid(-1, NULL, WNOHANG), -1);
	ck_assert_int_eq(open_fds_(), num_fds);
}
END_TEST

static void
open_channel_(struct imsgbuf *from, struct imsgbuf *to)
{
	int	pair[2];

	(void)unlink(LOG);
	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	ck_assert_int_eq(imsgbuf_init(from, pair[0]), 0);
	ck_assert_int_eq(imsgbuf_init(to, pair[1]), 0);
	imsgbuf_allow_fdpass(from);
	imsgbuf_allow_fdpass(to);
}

static void
close_channel_(struct imsgbuf *channel)
{
	imsgbuf_clear(channel);
	ck_assert_int_eq(close(channel->fd), 0);
}

START_TEST(test_child_compose)
{
	struct imsgbuf	from, to;
	struct imsg	msg;
	struct pollfd	fds;

	open_channel_(&from, &to);
	fds.fd = to.fd;
	fds.events = POLLIN;

	child_compose(&from, 1, 2, -1, "a", 2);
	ck_assert_int_eq(poll(&fds, 1, 0), 0);
	child_send(&from, 3, 4, -1, NULL, 0);
	ck_assert_uint_eq(imsgbuf_queuelen(&from), 0);
	ck_assert_int_eq(imsgbuf_read(&to), 1);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), 1);
	ck_assert_uint_eq(imsg_get_id(&msg), 2);
	ck_assert_uint_eq(imsg_get_len(&msg), 2);
	imsg_free(&msg);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), 3);
	imsg_free(&msg);

	close_channel_(&from);
	close_channel_(&to);
}
END_TEST

START_TEST(test_child_send_refused)
{
	const int	tries[] = { 1, 2, MAX_TRIES };
	struct imsgbuf	from, to;
	struct imsg	msg;
	int		i, fd;

	child_libc.imsgbuf_flush = flush_refused_;
	child_libc.nanosleep = note_pause_;
	refusal = EMFILE;
	num_fds = open_fds_();
	for (i = 0; i < 3; i++) {
		open_channel_(&from, &to);
		num_refusals = tries[i] - 1;
		num_flushes = 0;
		paused_ms = 0;
		fd = open("/dev/null", O_RDONLY);
		ck_assert_int_ge(fd, 0);
		child_send(&from, 1, 2, fd, "a", 2);
		ck_assert_int_eq(num_flushes, tries[i]);
		ck_assert_int_eq(paused_ms, 50 * num_refusals);
		ck_assert_uint_eq(imsgbuf_queuelen(&from), 0);

		ck_assert_int_eq(fcntl(to.fd, F_SETFL, O_NONBLOCK), 0);
		ck_assert_int_eq(imsgbuf_read(&to), 1);
		ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
		ck_assert_uint_eq(imsg_get_type(&msg), 1);
		ck_assert_int_eq(close(imsg_get_fd(&msg)), 0);
		imsg_free(&msg);
		ck_assert_int_eq(imsgbuf_read(&to), 1);
		ck_assert_int_eq(imsgbuf_get(&to, &msg), 0);
		close_channel_(&from);
		close_channel_(&to);
		ck_assert_int_eq(open_fds_(), num_fds);
		expect_logged_("");
	}
}
END_TEST

START_TEST(test_child_send_refused_for_good)
{
	char	expected[256];

	(void)snprintf(expected, sizeof(expected), "child: 1: sendmsg: %s\n",
	    strerror(EMFILE));
	expect_end_("refused", 1, expected);
}
END_TEST

START_TEST(test_child_send_nobody_there)
{
	const int	errors[] = { EPIPE, ECONNRESET, ENOTCONN };
	struct imsgbuf	from, to;
	int		i;

	child_libc.imsgbuf_flush = flush_refused_;
	child_libc.nanosleep = note_pause_;
	num_refusals = MAX_TRIES;
	for (i = 0; i < 3; i++) {
		open_channel_(&from, &to);
		refusal = errors[i];
		num_flushes = 0;
		child_send(&from, 1, 2, -1, NULL, 0);
		ck_assert_int_eq(num_flushes, 1);
		ck_assert_int_eq(paused_ms, 0);
		ck_assert_uint_eq(imsgbuf_queuelen(&from), 1);
		close_channel_(&from);
		close_channel_(&to);
		expect_logged_("");
	}
}
END_TEST

START_TEST(test_child_flush)
{
	struct imsgbuf	from, to;

	child_libc.imsgbuf_flush = flush_refused_;
	child_libc.nanosleep = note_pause_;
	open_channel_(&from, &to);
	child_compose(&from, 1, 2, -1, NULL, 0);
	num_refusals = MAX_TRIES;
	refusal = EMFILE;
	ck_assert_int_eq(child_flush(&from), -1);
	ck_assert_int_eq(errno, EMFILE);
	ck_assert_int_eq(num_flushes, MAX_TRIES);
	refusal = EPIPE;
	num_flushes = 0;
	ck_assert_int_eq(child_flush(&from), -1);
	ck_assert_int_eq(errno, EPIPE);
	ck_assert_int_eq(num_flushes, 1);
	num_refusals = 0;
	ck_assert_int_eq(child_flush(&from), 0);
	ck_assert_uint_eq(imsgbuf_queuelen(&from), 0);
	close_channel_(&from);
	close_channel_(&to);
	expect_logged_("");
}
END_TEST

START_TEST(test_child_push)
{
	const int	gone[] = { EPIPE, ECONNRESET, ENOTCONN };
	struct imsgbuf	from, to;
	char		expected[256];
	int		i, tries = 0;

	child_libc.imsgbuf_write = write_refused_;
	child_libc.nanosleep = note_pause_;
	refusal = EMFILE;
	num_refusals = 3;
	open_channel_(&from, &to);
	ck_assert_int_eq(child_push(&from, &tries), 0);
	ck_assert_int_eq(num_flushes, 0);

	child_compose(&from, 1, 2, -1, NULL, 0);
	for (i = 1; i <= 3; i++) {
		ck_assert_int_eq(child_push(&from, &tries), 1);
		ck_assert_int_eq(tries, i);
		ck_assert_uint_eq(imsgbuf_queuelen(&from), 1);
	}
	ck_assert_int_eq(child_push(&from, &tries), 0);
	ck_assert_int_eq(tries, 0);
	ck_assert_uint_eq(imsgbuf_queuelen(&from), 0);

	child_compose(&from, 1, 2, -1, NULL, 0);
	num_refusals = INT_MAX;
	for (i = 0; i < 3; i++) {
		refusal = gone[i];
		ck_assert_int_eq(child_push(&from, &tries), 0);
		ck_assert_int_eq(tries, 0);
	}
	expect_logged_("");

	refusal = EMFILE;
	for (i = 1; i < MAX_TRIES; i++)
		ck_assert_int_eq(child_push(&from, &tries), 1);
	expect_logged_("");
	ck_assert_int_eq(child_push(&from, &tries), -1);
	ck_assert_int_eq(paused_ms, 0);
	child_pause();
	ck_assert_int_eq(paused_ms, 50);
	(void)snprintf(expected, sizeof(expected), "%s: 1: sendmsg: %s\n",
	    role, strerror(EMFILE));
	expect_logged_(expected);
	close_channel_(&from);
	close_channel_(&to);
}
END_TEST

Suite *
child_suite(void)
{
	Suite	*s;
	TCase	*tc_child;

	s = suite_create("Child");

	tc_child = tcase_create("Child");
	tcase_add_checked_fixture(tc_child, setup_checked, teardown_checked);
	tcase_set_timeout(tc_child, TEST_TIMEOUT_S);
	tcase_add_test(tc_child, test_child_start);
	tcase_add_test(tc_child, test_child_start_fails);
	tcase_add_test(tc_child, test_child_end);
	tcase_add_test(tc_child, test_child_end_interrupted);
	tcase_add_test(tc_child, test_child_end_asked);
	tcase_add_test(tc_child, test_child_end_status_unknown);
	tcase_add_test(tc_child, test_child_init_fails);
	tcase_add_test(tc_child, test_child_kill);
	tcase_add_test(tc_child, test_child_compose);
	tcase_add_test(tc_child, test_child_send_refused);
	tcase_add_test(tc_child, test_child_send_refused_for_good);
	tcase_add_test(tc_child, test_child_send_nobody_there);
	tcase_add_test(tc_child, test_child_flush);
	tcase_add_test(tc_child, test_child_push);
	suite_add_tcase(s, tc_child);

	return (s);
}

void
setup_checked(void)
{
	if (0 < log_init("check_child"))
		ck_abort_msg("setup_checked failed");
	hooks_capture_log();
	log_libc.vsyslog = report_log_;
	saved_libc = child_libc;
	num_refusals = num_flushes = 0;
	paused_ms = 0;
}

void
teardown_checked(void)
{
	child_libc = saved_libc;
	(void)unlink(LOG);
	hooks_restore();
	log_set_verbosity(0);
	log_exit();
}

int
main(int argc, char *argv[])
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	if (1 < argc)
		return (stand_in_(argc, argv));

	self = argv[0];
	s = child_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
