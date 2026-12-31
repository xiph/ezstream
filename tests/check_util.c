#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <sys/types.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <check.h>

#include "util.h"
#include "util_private.h"
#include "xalloc.h"

#include "hooks.h"

Suite * util_suite(void);

enum std_fd_kind {
	STD_FD_CLOSED,
	STD_FD_DEVNULL,
	STD_FD_PIPE,
	STD_FD_OTHER
};

static int	fail_ftruncate_(int, off_t);
static int	fail_fprintf_(FILE *, const char *, ...);
static int	fail_fflush_(FILE *);
static int	fail_atexit_(void (*)(void));
static int	record_atexit_(void (*)(void));
static int	fail_stat_(const char *, struct stat *);
static int	fail_open_(const char *, int, ...);
static int	open_some_(const char *, int, ...);
static int	foreign_owner_stat_(const char *, struct stat *);
static void	check_pid_file_error_(const char *, int);
static void	expect_error_(const char *);
static int	read_pid_file_(const char *, long *);
static int	pid_file_lifetime_(const char *);
static void	write_program_(const char *);
static void	save_std_fds_(int *);
static void	restore_std_fds_(const int *);
static void	close_std_fds_(void);
static enum std_fd_kind
		std_fd_kind_(int);

static void	(*pid_file_cleanup)(void);
static int	num_opens;

static int
fail_ftruncate_(int fd, off_t length)
{
	(void)fd;
	(void)length;
	errno = EIO;
	return (-1);
}

static int
fail_fprintf_(FILE *fp, const char *fmt, ...)
{
	(void)fp;
	(void)fmt;
	errno = ENOSPC;
	return (-1);
}

static int
fail_fflush_(FILE *fp)
{
	(void)fp;
	errno = EFBIG;
	return (EOF);
}

static int
fail_atexit_(void (*function)(void))
{
	(void)function;
	errno = ENOMEM;
	return (-1);
}

static int
record_atexit_(void (*function)(void))
{
	pid_file_cleanup = function;
	return (0);
}

static int
fail_stat_(const char *path, struct stat *sb)
{
	(void)path;
	(void)sb;
	errno = EIO;
	return (-1);
}

static int
fail_open_(const char *path, int flags, ...)
{
	(void)path;
	(void)flags;
	errno = ENOENT;
	return (-1);
}

static int
foreign_owner_stat_(const char *path, struct stat *sb)
{
	int	ret;

	ret = stat(path, sb);
	sb->st_uid = geteuid() + 1;
	return (ret);
}

static void
write_program_(const char *path)
{
	FILE	*fp;

	(void)unlink(path);
	fp = fopen(path, "w");
	ck_assert_ptr_ne(fp, NULL);
	ck_assert_int_ge(fputs("#!/bin/sh\nexit 0\n", fp), 0);
	ck_assert_int_eq(fclose(fp), 0);
	ck_assert_int_eq(chmod(path, 0755), 0);
}

static void
save_std_fds_(int *saved)
{
	int	fd;

	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++)
		saved[fd] = fcntl(fd, F_DUPFD, STDERR_FILENO + 1);
}

static void
restore_std_fds_(const int *saved)
{
	int	fd;

	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++) {
		if (-1 == saved[fd]) {
			(void)close(fd);
			continue;
		}
		(void)dup2(saved[fd], fd);
		(void)close(saved[fd]);
	}
}

static void
close_std_fds_(void)
{
	int	fd;

	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++)
		(void)close(fd);
}

static enum std_fd_kind
std_fd_kind_(int fd)
{
	struct stat	sb, null_sb;
	int		flags;

	if (-1 == (flags = fcntl(fd, F_GETFL)))
		return (STD_FD_CLOSED);
	if (0 > fstat(fd, &sb))
		return (STD_FD_OTHER);
	if (S_ISFIFO(sb.st_mode))
		return (STD_FD_PIPE);
	if (0 == stat("/dev/null", &null_sb) &&
	    sb.st_dev == null_sb.st_dev && sb.st_ino == null_sb.st_ino &&
	    O_RDWR == (flags & O_ACCMODE))
		return (STD_FD_DEVNULL);
	return (STD_FD_OTHER);
}

static void
check_pid_file_error_(const char *path, int error)
{
	errno = 0;
	ck_assert_int_eq(util_write_pid_file(path), -1);
	ck_assert_int_eq(errno, error);
	ck_assert_int_ne(access(path, F_OK), 0);
}

static void
expect_error_(const char *reason)
{
	const char	*logged = hooks_logged();

	ck_assert_ptr_ne(logged, NULL);
	ck_assert_uint_ge(strlen(logged), strlen(reason));
	ck_assert_str_eq(logged + strlen(logged) - strlen(reason), reason);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}

static int
read_pid_file_(const char *path, long *pid)
{
	FILE	*fp;
	char	 end;
	int	 ret;

	if (NULL == (fp = fopen(path, "r")))
		return (-1);
	ret = 2 == fscanf(fp, "%ld%c", pid, &end) && '\n' == end &&
	    EOF == fgetc(fp) ? 0 : -1;
	(void)fclose(fp);

	return (ret);
}

static int
pid_file_lifetime_(const char *path)
{
	pid_t	other;
	long	pid;
	int	status;

	util_libc.atexit = record_atexit_;
	if (0 != util_write_pid_file(path) || NULL == pid_file_cleanup)
		return (1);
	if (0 > read_pid_file_(path, &pid) || (long)getpid() != pid)
		return (2);

	if (0 == (other = fork())) {
		pid_file_cleanup();
		_exit(0);
	}
	if (0 > other || other != waitpid(other, &status, 0) || 0 != status)
		return (3);
	if (0 != access(path, F_OK))
		return (4);

	pid_file_cleanup();
	if (0 == access(path, F_OK))
		return (5);

	return (0);
}

START_TEST(test_util_get_progname)
{
	/* Platform-dependent test might fail: */
	ck_assert_str_ne(util_get_progname(NULL), "");
}
END_TEST

START_TEST(test_util_open_std_fds_all_open)
{
	int			saved[3], pfd[2], prepared, ret;
	int			next_before, next_after, fd;
	enum std_fd_kind	kinds[3];

	save_std_fds_(saved);
	close_std_fds_();
	prepared = 0 == pipe(pfd) && STDIN_FILENO == pfd[0] &&
	    STDOUT_FILENO == pfd[1] && STDERR_FILENO == dup(STDIN_FILENO);
	next_before = dup(STDIN_FILENO);
	(void)close(next_before);
	ret = util_open_std_fds();
	next_after = dup(STDIN_FILENO);
	(void)close(next_after);
	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++)
		kinds[fd] = std_fd_kind_(fd);
	restore_std_fds_(saved);

	ck_assert(prepared);
	ck_assert_int_eq(ret, 0);
	ck_assert_int_eq(next_after, next_before);
	ck_assert_int_eq(kinds[STDIN_FILENO], STD_FD_PIPE);
	ck_assert_int_eq(kinds[STDOUT_FILENO], STD_FD_PIPE);
	ck_assert_int_eq(kinds[STDERR_FILENO], STD_FD_PIPE);
}
END_TEST

START_TEST(test_util_open_std_fds_closed)
{
	int			saved[3], pfd[2], prepared, ret, fd;
	enum std_fd_kind	kinds[3];

	save_std_fds_(saved);
	close_std_fds_();
	prepared = 0 == pipe(pfd) && STDIN_FILENO == pfd[0] &&
	    STDOUT_FILENO == pfd[1] && 0 == close(STDIN_FILENO);
	ret = util_open_std_fds();
	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++)
		kinds[fd] = std_fd_kind_(fd);
	restore_std_fds_(saved);

	ck_assert(prepared);
	ck_assert_int_eq(ret, 0);
	ck_assert_int_eq(kinds[STDIN_FILENO], STD_FD_DEVNULL);
	ck_assert_int_eq(kinds[STDOUT_FILENO], STD_FD_PIPE);
	ck_assert_int_eq(kinds[STDERR_FILENO], STD_FD_DEVNULL);
}
END_TEST

START_TEST(test_util_open_std_fds_error)
{
	int			saved[3], ret, error;
	enum std_fd_kind	kind;

	util_libc.open = fail_open_;
	save_std_fds_(saved);
	close_std_fds_();
	errno = 0;
	ret = util_open_std_fds();
	error = errno;
	kind = std_fd_kind_(STDIN_FILENO);
	restore_std_fds_(saved);

	ck_assert_int_eq(ret, -1);
	ck_assert_int_eq(error, ENOENT);
	ck_assert_int_eq(kind, STD_FD_CLOSED);
}
END_TEST

START_TEST(test_util_open_null)
{
	int	fd;

	fd = util_open_null();
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(std_fd_kind_(fd), STD_FD_DEVNULL);
	ck_assert_int_eq(fcntl(fd, F_GETFD), FD_CLOEXEC);
	ck_assert_int_eq(close(fd), 0);

	util_libc.open = fail_open_;
	ck_assert_int_eq(util_open_null(), -1);
	ck_assert_int_eq(errno, ENOENT);
}
END_TEST

START_TEST(test_util_check_poll)
{
	const struct {
		int		 num, error, ret;
		const char	*logged;
	}		cases[] = {
		{ 1, EINVAL, 0, NULL },
		{ 0, EINVAL, 0, NULL },
		{ -1, EINTR, 0, NULL },
		{ -1, EAGAIN, 0, NULL },
		{ -1, EINVAL, -1, strerror(EMFILE) },
		{ -1, ENOMEM, -1, strerror(ENOMEM) }
	};
	char		expected[256];
	size_t		i;

	hooks_capture_log();
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		errno = cases[i].error;
		ck_assert_int_eq(util_check_poll(cases[i].num), cases[i].ret);
		if (NULL == cases[i].logged) {
			ck_assert_ptr_eq(hooks_logged(), NULL);
			continue;
		}
		(void)snprintf(expected, sizeof(expected), "poll: %s",
		    cases[i].logged);
		ck_assert_str_eq(hooks_logged(), expected);
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	}
}
END_TEST

static int
open_some_(const char *path, int flags, ...)
{
	if (0 == num_opens--) {
		errno = ENFILE;
		return (-1);
	}

	return (open(path, flags));
}

START_TEST(test_util_count_free_files)
{
	const int	next = hooks_next_fd();
	int		i;

	util_libc.open = open_some_;
	for (i = 0; i <= 3; i++) {
		num_opens = i;
		errno = 0;
		ck_assert_uint_eq(util_count_free_files(3), (size_t)i);
		ck_assert_int_eq(errno, 3 > i ? ENFILE : 0);
		ck_assert_int_eq(num_opens, 3 > i ? -1 : 0);
		ck_assert_int_eq(hooks_next_fd(), next);
	}
}
END_TEST

START_TEST(test_util_pid_file_lifetime)
{
	const char	*path = BUILDDIR "/check_util-pid_file_lifetime.pid";
	pid_t		 owner;
	int		 status;

	if (0 == (owner = fork()))
		_exit(pid_file_lifetime_(path));
	ck_assert_int_gt(owner, 0);
	ck_assert_int_eq(waitpid(owner, &status, 0), owner);
	(void)unlink(path);
	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), 0);
}
END_TEST

START_TEST(test_util_write_pid_file)
{
	FILE	*pidfile_2;
	int	 fd;

	ck_assert_int_eq(util_write_pid_file(NULL), 0);
	ck_assert_int_eq(util_write_pid_file("/nonexistent/path/check_util-write_pid_file.pid"), -1);
	ck_assert_int_eq(errno, ENOENT);

	pidfile_2 = fopen(BUILDDIR "/check_util-write_pid_file2.pid", "w");
	ck_assert_ptr_ne(pidfile_2, NULL);
	ck_assert_int_eq(flock(fileno(pidfile_2), LOCK_EX), 0);
	ck_assert_int_eq(util_write_pid_file(BUILDDIR "/check_util-write_pid_file2.pid"), -1);
	ck_assert_int_eq(errno, EWOULDBLOCK);
	ck_assert_int_eq(access(BUILDDIR "/check_util-write_pid_file2.pid", F_OK), 0);
	ck_assert_int_eq(fseek(pidfile_2, 0L, SEEK_END), 0);
	ck_assert_int_eq(ftell(pidfile_2), 0);
	ck_assert_int_eq(flock(fileno(pidfile_2), LOCK_UN), 0);
	ck_assert_int_eq(fclose(pidfile_2), 0);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-write_pid_file2.pid"), 0);

	unlink(BUILDDIR "/check_util-write_pid_file.pid");
	fd = hooks_next_fd();
	ck_assert_int_eq(util_write_pid_file(BUILDDIR "/check_util-write_pid_file.pid"), 0);
	ck_assert_int_eq(fcntl(fd, F_GETFD), FD_CLOEXEC);
	ck_assert_int_eq(util_write_pid_file(BUILDDIR "/check_util-write_pid_file.pid"), 0);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-write_pid_file.pid"), 0);
	ck_assert_int_ne(access(BUILDDIR "/check_util-write_pid_file.pid", F_OK), 0);
}
END_TEST

START_TEST(test_util_unlink_pid_file)
{
	const char	*path = BUILDDIR "/check_util-unlink_pid_file.pid";
	int		 fd;
	pid_t		 pid;

	util_remove_pid_file();
	util_unlink_pid_file();
	fd = hooks_next_fd();
	ck_assert_int_eq(util_write_pid_file(path), 0);
	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		util_unlink_pid_file();
		_exit(0);
	}
	ck_assert_int_eq(waitpid(pid, NULL, 0), pid);
	ck_assert_int_eq(access(path, F_OK), 0);
	util_unlink_pid_file();
	ck_assert_int_ne(access(path, F_OK), 0);
	ck_assert_int_gt(hooks_next_fd(), fd);
	util_remove_pid_file();
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_util_remove_pid_file)
{
	const char	*path = BUILDDIR "/check_util-remove_pid_file.pid";
	int		 fd, other;

	util_remove_pid_file();
	fd = hooks_next_fd();
	ck_assert_int_eq(util_write_pid_file(path), 0);
	util_remove_pid_file();
	ck_assert_int_ne(access(path, F_OK), 0);
	ck_assert_int_eq(hooks_next_fd(), fd);

	other = open(path, O_CREAT | O_WRONLY, 0600);
	ck_assert_int_ge(other, 0);
	ck_assert_int_eq(close(other), 0);
	util_remove_pid_file();
	ck_assert_int_eq(access(path, F_OK), 0);

	ck_assert_int_eq(util_write_pid_file(path), 0);
	util_remove_pid_file();
	ck_assert_int_ne(access(path, F_OK), 0);
}
END_TEST

START_TEST(test_util_write_pid_file_errors)
{
	const char		*path = BUILDDIR "/check_util-write_pid_file3.pid";
	const struct util_libc	 libc = util_libc;

	util_libc.ftruncate = fail_ftruncate_;
	check_pid_file_error_(path, EIO);
	util_libc = libc;
	util_libc.fprintf = fail_fprintf_;
	check_pid_file_error_(path, ENOSPC);
	util_libc = libc;
	util_libc.fflush = fail_fflush_;
	check_pid_file_error_(path, EFBIG);
	util_libc = libc;
	util_libc.atexit = fail_atexit_;
	check_pid_file_error_(path, ENOMEM);
	util_libc = libc;

	ck_assert_int_eq(util_write_pid_file(path), 0);
	ck_assert_int_eq(unlink(path), 0);
}
END_TEST

START_TEST(test_util_strrcmp)
{
	ck_assert_int_ne(util_strrcmp(".m3u", "playlist.m3u"), 0);
	ck_assert_int_ne(util_strrcasecmp(".m3u", "playlist.m3u"), 0);

	ck_assert_int_ne(util_strrcmp("playlist.m3u", ".MEU"), 0);
	ck_assert_int_ne(util_strrcasecmp("playlist.m3u", ".MEU"), 0);

	ck_assert_int_ne(util_strrcmp("playlist.m3u", ".M3u"), 0);
	ck_assert_int_eq(util_strrcasecmp("playlist.m3u", ".M3u"), 0);

	ck_assert_int_eq(util_strrcmp("playlist.m3u", ".m3u"), 0);
	ck_assert_int_eq(util_strrcmp(".m3u", ".m3u"), 0);
	ck_assert_int_ne(util_strrcmp(".m3u", ".txt"), 0);
	ck_assert_int_eq(util_strrcasecmp("playlist.m3u", ".m3u"), 0);

	ck_assert_int_eq(util_strrcasecmp("\xc3\x9c\xc3\xbc.M3U", ".m3u"), 0);
	ck_assert_int_eq(util_strrcasecmp("playlist.\xc3\x9c", ".\xc3\x9c"), 0);
	ck_assert_int_ne(util_strrcasecmp("playlist.\xc3\x9c", ".\xc3\xbc"), 0);
}
END_TEST

START_TEST(test_util_utf8sanity)
{
	const char	*test_str = "TESTing\t1234 !@#{}\n";
	char		*str;

	hooks_codeset("UTF-8");
	str = util_char2utf8(test_str);
	ck_assert_str_eq(str, test_str);
	xfree(str);

	str = util_utf82char(test_str);
	ck_assert_str_eq(str, test_str);
	xfree(str);
}
END_TEST

START_TEST(test_util_charset_unknown)
{
	char	*str;

	hooks_capture_log();
	hooks_codeset("check_util-unknown");
	str = util_char2utf8("test");
	ck_assert_str_eq(str, "test");
	xfree(str);
	str = util_utf82char("test");
	ck_assert_str_eq(str, "test");
	xfree(str);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_util_utf82char_chunk_boundary)
{
	char	 in[BUFSIZ + 2];
	char	 expected[sizeof(in)];
	char	*str;

	hooks_codeset("UTF-8");
	memset(in, 'a', BUFSIZ - 1);
	memcpy(in + BUFSIZ - 1, "\xff" "t", sizeof("\xff" "t"));
	memcpy(expected, in, sizeof(in));
#ifdef HAVE_ICONV
	expected[BUFSIZ - 1] = '?';
#endif

	str = util_utf82char(in);
	ck_assert_str_eq(str, expected);
	xfree(str);
}
END_TEST

START_TEST(test_util_charset_conversion)
{
#ifdef HAVE_ICONV
	const char	*utf8_from_latin1 = "caf\xc3\xa9";
	const char	*latin1_from_utf8 = "caf\xe9";
	const char	*utf8_from_invalid = "caf?";
#else
	const char	*utf8_from_latin1 = "caf\xe9";
	const char	*latin1_from_utf8 = "caf\xc3\xa9";
	const char	*utf8_from_invalid = "caf\xe9";
#endif
	char		*str;

	hooks_codeset("ISO-8859-1");
	str = util_char2utf8("caf\xe9");
	ck_assert_str_eq(str, utf8_from_latin1);
	xfree(str);
	str = util_utf82char("caf\xc3\xa9");
	ck_assert_str_eq(str, latin1_from_utf8);
	xfree(str);

	hooks_codeset("UTF-8");
	str = util_char2utf8("caf\xe9");
	ck_assert_str_eq(str, utf8_from_invalid);
	xfree(str);
}
END_TEST

#ifdef HAVE_ICONV
static int	num_conversions;

static size_t
copy_iconv_(iconv_t cd, ICONV_CONST char **in, size_t *in_left, char **out,
    size_t *out_left)
{
	(void)cd;
	num_conversions++;
	if (NULL == in)
		return (0);
	for (; 0 < *in_left && '!' != **in; (*in)++, (*in_left)--) {
		if (0 == *out_left) {
			errno = E2BIG;
			return ((size_t)-1);
		}
		*(*out)++ = **in;
		(*out_left)--;
	}
	if (0 == *in_left)
		return (0);
	errno = EILSEQ;

	return ((size_t)-1);
}

START_TEST(test_util_charset_conversion_invalid_when_full)
{
	char	 in[BUFSIZ + 2] = "", expected[BUFSIZ + 2] = "";
	char	*str;

	hooks_codeset("UTF-8");
	util_libc.iconv = copy_iconv_;
	memset(in, 'a', BUFSIZ - 1);
	memset(expected, 'a', BUFSIZ - 1);
	memcpy(&in[BUFSIZ - 1], "!b", 2);
	memcpy(&expected[BUFSIZ - 1], "?b", 2);
	num_conversions = 0;
	str = util_char2utf8(in);
	ck_assert_uint_eq(strlen(str), strlen(expected));
	ck_assert(0 == strcmp(str, expected));
	ck_assert_int_eq(num_conversions, 4);
	xfree(str);
}
END_TEST

/* A stateful conversion holds a character back until it knows the next one. */
static size_t
hold_back_iconv_(iconv_t cd, ICONV_CONST char **in, size_t *in_left,
    char **out, size_t *out_left)
{
	static char	held;

	(void)cd;
	if (NULL == in) {
		if ('\0' != held) {
			*(*out)++ = held;
			(*out_left)--;
		}
		held = '\0';
		return (0);
	}
	for (; 0 < *in_left; (*in)++, (*in_left)--) {
		if ('\0' != held) {
			if (0 == *out_left) {
				errno = E2BIG;
				return ((size_t)-1);
			}
			*(*out)++ = held;
			(*out_left)--;
		}
		held = **in;
	}

	return (0);
}

START_TEST(test_util_charset_conversion_holds_back)
{
	const size_t	 lengths[] = {
				0, 1, 2, BUFSIZ - 1, BUFSIZ, BUFSIZ + 1
			 };
	char		 in[BUFSIZ + 2] = "";
	char		*str;
	size_t		 i;

	hooks_codeset("UTF-8");
	util_libc.iconv = hold_back_iconv_;
	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		memset(in, 'a', lengths[i]);
		str = util_char2utf8(in);
		ck_assert_uint_eq(strlen(str), lengths[i]);
		ck_assert(0 == strcmp(str, in));
		xfree(str);
	}
}
END_TEST
#endif /* HAVE_ICONV */

START_TEST(test_util_charset_conversion_long)
{
	char		 latin1[2 * BUFSIZ + 1];
	char		 utf8[2 * (sizeof(latin1) - 1) + 1];
	const char	*utf8_from_latin1, *latin1_from_utf8;
	char		*str;
	size_t		 i;

	memset(latin1, '\xe9', sizeof(latin1) - 1);
	latin1[sizeof(latin1) - 1] = '\0';
	for (i = 0; i < sizeof(latin1) - 1; i++)
		memcpy(utf8 + 2 * i, "\xc3\xa9", 2);
	utf8[sizeof(utf8) - 1] = '\0';
#ifdef HAVE_ICONV
	utf8_from_latin1 = utf8;
	latin1_from_utf8 = latin1;
#else
	utf8_from_latin1 = latin1;
	latin1_from_utf8 = utf8;
#endif

	hooks_codeset("ISO-8859-1");
	str = util_char2utf8(latin1);
	ck_assert_uint_eq(strlen(str), strlen(utf8_from_latin1));
	ck_assert(0 == strcmp(str, utf8_from_latin1));
	xfree(str);
	str = util_utf82char(utf8);
	ck_assert_uint_eq(strlen(str), strlen(latin1_from_utf8));
	ck_assert(0 == strcmp(str, latin1_from_utf8));
	xfree(str);
}
END_TEST

static void
expand_eq_(const char *in, const char *artist, const char *expected)
{
	struct util_dict	 dicts[] = {
		{ "@a@", artist },
		{ "@t@", "Title" },
		{ "@T@", "/path/to/track.ogg" },
		{ NULL, NULL }
	};
	char			*out;

	out = util_expand_words(in, dicts);
	ck_assert_str_eq(out, expected);
	xfree(out);
}

START_TEST(test_util_expand_words)
{
	struct util_dict	 dicts[] = { { "@a@", NULL }, { NULL, NULL } };
	struct util_dict	 unnamed[] = { { "", "X" }, { NULL, NULL } };
	char			 value[9001], expected[2 * sizeof(value)];
	char			*out;

	ck_assert_ptr_eq(util_expand_words("", NULL), NULL);
	out = util_expand_words("text", NULL);
	ck_assert_str_eq(out, "text");
	xfree(out);

	expand_eq_("no placeholders", "Artist", "no placeholders");
	expand_eq_("@a@", "Artist", "Artist");
	expand_eq_("@a@", "1234", "1234");
	expand_eq_("@a@ - @t@", "Artist", "Artist - Title");
	expand_eq_("[@a@]", "Artist", "[Artist]");
	expand_eq_("@a@@t@", "Artist", "ArtistTitle");
	expand_eq_("@a@ @a@", "Artist", "Artist Artist");
	expand_eq_("@T@ @t@", "Artist", "/path/to/track.ogg Title");
	expand_eq_("@@a@", "Artist", "@Artist");
	expand_eq_("@a@@", "Artist", "Artist@");
	expand_eq_("user@example.org", "Artist", "user@example.org");
	expand_eq_("@ @@ @x@ @A@ @a a@", "Artist", "@ @@ @x@ @A@ @a a@");
	expand_eq_("[@a@]", "", "[]");
	expand_eq_("[@a@]", "@t@", "[@t@]");
	expand_eq_("@a@", "@t@", "@t@");
	expand_eq_("@@a@", "t@x", "@t@x");
	expand_eq_("@t@@a@", "t@!", "Titlet@!");

	out = util_expand_words("ab", unnamed);
	ck_assert_str_eq(out, "ab");
	xfree(out);
	expand_eq_("\303\204@a@\303\226", "Bj\303\266rk",
	    "\303\204Bj\303\266rk\303\226");

	memset(value, 'x', sizeof(value) - 1);
	value[sizeof(value) - 1] = '\0';
	snprintf(expected, sizeof(expected), "%s|%s", value, value);
	dicts[0].to = value;
	out = util_expand_words("@a@|@a@", dicts);
	ck_assert_uint_eq(strlen(out), strlen(expected));
	ck_assert(0 == strcmp(out, expected));
	xfree(out);
}
END_TEST

START_TEST(test_util_shellquote)
{
	char	*str;

	str = util_shellquote("");
	ck_assert_str_eq(str, "''");
	xfree(str);

	str = util_shellquote("testing 1 2 3");
	ck_assert_str_eq(str, "'testing 1 2 3'");
	xfree(str);

	str = util_shellquote("foo'bar");
	ck_assert_str_eq(str, "'foo'\\''bar'");
	xfree(str);

	str = util_shellquote("foo\\bar");
	ck_assert_str_eq(str, "'foo\\bar'");
	xfree(str);

	str = util_shellquote("''''");
	ck_assert_str_eq(str, "''\\'''\\'''\\'''\\'''");
	xfree(str);

	str = util_shellquote("$(echo TEST)");
	ck_assert_str_eq(str, "'$(echo TEST)'");
	xfree(str);

	str = util_shellquote("`echo TEST`");
	ck_assert_str_eq(str, "'`echo TEST`'");
	xfree(str);
}
END_TEST

START_TEST(test_util_shellquote_long)
{
	char	 in[16384];
	char	 expected[4 * sizeof(in)];
	char	*p;
	char	*str;
	size_t	 i;

	memset(in, 'a', sizeof(in) - 1);
	in[sizeof(in) - 1] = '\0';
	(void)snprintf(expected, sizeof(expected), "'%s'", in);
	str = util_shellquote(in);
	ck_assert_uint_eq(strlen(str), strlen(expected));
	ck_assert_str_eq(str, expected);
	xfree(str);

	memset(in, '\'', sizeof(in) - 1);
	p = expected;
	*p++ = '\'';
	for (i = 0; i < sizeof(in) - 1; i++) {
		memcpy(p, "'\\''", 4);
		p += 4;
	}
	*p++ = '\'';
	*p = '\0';
	str = util_shellquote(in);
	ck_assert_uint_eq(strlen(str), strlen(expected));
	ck_assert_str_eq(str, expected);
	xfree(str);
}
END_TEST

START_TEST(test_util_shellquote_program)
{
	char	 path[PATH_MAX];
	char	*str;

	str = util_shellquote_program("/usr/local/bin/meta.sh");
	ck_assert_str_eq(str, "'/usr/local/bin/meta.sh'");
	xfree(str);

	str = util_shellquote_program("scripts/meta.sh");
	ck_assert_str_eq(str, "'scripts/meta.sh'");
	xfree(str);

	str = util_shellquote_program("meta.sh");
	ck_assert_str_eq(str, "'./meta.sh'");
	xfree(str);

	str = util_shellquote_program("/a dir/x;y'z $(id)");
	ck_assert_str_eq(str, "'/a dir/x;y'\\''z $(id)'");
	xfree(str);

	memset(path, '\'', sizeof(path) - 1);
	path[0] = '/';
	path[sizeof(path) - 1] = '\0';
	str = util_shellquote_program(path);
	ck_assert_uint_eq(strlen(str), 2 + 1 + 4 * (sizeof(path) - 2));
	ck_assert_int_eq(str[strlen(str) - 1], '\'');
	xfree(str);
}
END_TEST

START_TEST(test_util_trusted_program_resolves)
{
	char	*expected;
	char	*resolved;

	write_program_(BUILDDIR "/check_util-program.sh");
	(void)unlink(BUILDDIR "/check_util-link.sh");
	ck_assert_int_eq(symlink("check_util-program.sh",
	    BUILDDIR "/check_util-link.sh"), 0);
	expected = realpath(BUILDDIR "/check_util-program.sh", NULL);
	ck_assert_ptr_ne(expected, NULL);

	resolved = util_trusted_program(BUILDDIR "/check_util-program.sh");
	ck_assert_str_eq(resolved, expected);
	xfree(resolved);

	resolved = util_trusted_program("check_util-program.sh");
	ck_assert_str_eq(resolved, expected);
	xfree(resolved);

	resolved = util_trusted_program(BUILDDIR "/check_util-link.sh");
	ck_assert_str_eq(resolved, expected);
	xfree(resolved);

	free(expected);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-link.sh"), 0);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-program.sh"), 0);
}
END_TEST

START_TEST(test_util_trusted_file)
{
	struct stat	 st;
	char		*expected;
	char		*resolved;

	write_program_(BUILDDIR "/check_util-program.sh");
	ck_assert_int_eq(chmod(BUILDDIR "/check_util-program.sh", 0644), 0);
	expected = realpath(BUILDDIR "/check_util-program.sh", NULL);
	ck_assert_ptr_ne(expected, NULL);

	resolved = util_trusted_file(BUILDDIR "/check_util-program.sh", &st);
	ck_assert_str_eq(resolved, expected);
	ck_assert_uint_eq(st.st_mode & 0777, 0644);
	xfree(resolved);
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-program.sh"),
	    NULL);

	free(expected);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-program.sh"), 0);
}
END_TEST

START_TEST(test_util_trusted_program_rejects)
{
	hooks_capture_log();
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-nonexistent"),
	    NULL);
	expect_error_(strerror(ENOENT));
	ck_assert_ptr_eq(util_trusted_program(SRCDIR "/playlist.txt"), NULL);
	expect_error_("/playlist.txt: not an executable program");

	write_program_(BUILDDIR "/check_util-program.sh");
	ck_assert_int_eq(chmod(BUILDDIR "/check_util-program.sh", 0777), 0);
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-program.sh"),
	    NULL);
	expect_error_("/check_util-program.sh: world writeable");
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-program.sh"), 0);
}
END_TEST

START_TEST(test_util_trusted_program_directories)
{
	char	*resolved;

	hooks_capture_log();
	(void)unlink(BUILDDIR "/check_util-shared/program.sh");
	(void)rmdir(BUILDDIR "/check_util-shared");
	ck_assert_int_eq(mkdir(BUILDDIR "/check_util-shared", 0700), 0);
	write_program_(BUILDDIR "/check_util-shared/program.sh");
	(void)unlink(BUILDDIR "/check_util-link.sh");
	ck_assert_int_eq(symlink("check_util-shared/program.sh",
	    BUILDDIR "/check_util-link.sh"), 0);

	ck_assert_int_eq(chmod(BUILDDIR "/check_util-shared", 0777), 0);
	ck_assert_ptr_eq(util_trusted_program(
	    BUILDDIR "/check_util-shared/program.sh"), NULL);
	expect_error_("/check_util-shared: world writeable");
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-link.sh"),
	    NULL);

	ck_assert_int_eq(chmod(BUILDDIR "/check_util-shared", 01777), 0);
	resolved = util_trusted_program(BUILDDIR "/check_util-link.sh");
	ck_assert_ptr_ne(resolved, NULL);
	xfree(resolved);

	ck_assert_int_eq(unlink(BUILDDIR "/check_util-link.sh"), 0);
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-shared/program.sh"), 0);
	ck_assert_int_eq(rmdir(BUILDDIR "/check_util-shared"), 0);
}
END_TEST

START_TEST(test_util_trusted_program_owner)
{
	const struct util_libc	 libc = util_libc;

	hooks_capture_log();
	write_program_(BUILDDIR "/check_util-program.sh");
	util_libc.stat = foreign_owner_stat_;
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-program.sh"),
	    NULL);
	expect_error_("/check_util-program.sh: "
	    "not owned by root or the current user");
	util_libc = libc;
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-program.sh"), 0);
}
END_TEST

START_TEST(test_util_trusted_program_stat_error)
{
	const struct util_libc	 libc = util_libc;

	hooks_capture_log();
	write_program_(BUILDDIR "/check_util-program.sh");
	util_libc.stat = fail_stat_;
	ck_assert_ptr_eq(util_trusted_program(BUILDDIR "/check_util-program.sh"),
	    NULL);
	expect_error_(strerror(EIO));
	util_libc = libc;
	ck_assert_int_eq(unlink(BUILDDIR "/check_util-program.sh"), 0);
}
END_TEST

START_TEST(test_util_check_status)
{
	hooks_capture_log();
	ck_assert_int_eq(util_check_status("name", system("exit 0")), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(util_check_status("name", system("exit 3")), -1);
	expect_error_("name: exited with error code 3");
	ck_assert_int_eq(util_check_status("name",
	    system("exec sh -c 'kill -9 $$'")), -1);
	expect_error_("name: exited with signal 9");
}
END_TEST

Suite *
util_suite(void)
{
	Suite	*s;
	TCase	*tc_util;

	s = suite_create("Util");

	tc_util = tcase_create("Util");
	tcase_add_checked_fixture(tc_util, hooks_trust_environment,
	    hooks_restore);
	tcase_add_test(tc_util, test_util_get_progname);
	tcase_add_test(tc_util, test_util_open_std_fds_all_open);
	tcase_add_test(tc_util, test_util_open_std_fds_closed);
	tcase_add_test(tc_util, test_util_open_std_fds_error);
	tcase_add_test(tc_util, test_util_open_null);
	tcase_add_test(tc_util, test_util_count_free_files);
	tcase_add_test(tc_util, test_util_check_poll);
	tcase_add_test(tc_util, test_util_pid_file_lifetime);
	tcase_add_test(tc_util, test_util_write_pid_file_errors);
	tcase_add_test(tc_util, test_util_unlink_pid_file);
	tcase_add_test(tc_util, test_util_remove_pid_file);
	tcase_add_test(tc_util, test_util_write_pid_file);
	tcase_add_test(tc_util, test_util_strrcmp);
	tcase_add_test(tc_util, test_util_utf8sanity);
	tcase_add_test(tc_util, test_util_charset_unknown);
	tcase_add_test(tc_util, test_util_utf82char_chunk_boundary);
	tcase_add_test(tc_util, test_util_charset_conversion);
#ifdef HAVE_ICONV
	tcase_add_test(tc_util, test_util_charset_conversion_holds_back);
	tcase_add_test(tc_util, test_util_charset_conversion_invalid_when_full);
#endif
	tcase_add_test(tc_util, test_util_charset_conversion_long);
	tcase_add_test(tc_util, test_util_expand_words);
	tcase_add_test(tc_util, test_util_shellquote);
	tcase_add_test(tc_util, test_util_shellquote_long);
	tcase_add_test(tc_util, test_util_shellquote_program);
	tcase_add_test(tc_util, test_util_trusted_program_resolves);
	tcase_add_test(tc_util, test_util_trusted_file);
	tcase_add_test(tc_util, test_util_trusted_program_rejects);
	tcase_add_test(tc_util, test_util_trusted_program_directories);
	tcase_add_test(tc_util, test_util_trusted_program_owner);
	tcase_add_test(tc_util, test_util_trusted_program_stat_error);
	tcase_add_test(tc_util, test_util_check_status);
	suite_add_tcase(s, tc_util);

	return (s);
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = util_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
