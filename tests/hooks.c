#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>
#include <sys/stat.h>

#include <check.h>
#include <fcntl.h>
#include <imsg.h>
#include <langinfo.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "log_private.h"
#include "util_private.h"

#include "hooks.h"

static int	hooks_environment_stat_(const char *, struct stat *);
static void	hooks_save_util_(void);
static void	hooks_vsyslog_(int, const char *, va_list)
		    ATTRIBUTE_FORMAT(printf, 2, 0);

static struct util_libc	 hooks_saved;
static int		 hooks_saved_util;
static struct log_libc	 hooks_saved_log;
static int		 hooks_saved_logging;
static char		*hooks_logged_msg;
static int		 hooks_logged_prio;
static char		 hooks_fixtures[PATH_MAX];
static char		 hooks_codeset_name[32];

/*
 * Everything the tests create is named BUILDDIR "/check_*"; everything else
 * belongs to the build environment, which is reported as trusted.
 */
static int
hooks_environment_stat_(const char *path, struct stat *sb)
{
	if (0 > stat(path, sb))
		return (-1);

	if (0 != strncmp(path, hooks_fixtures, strlen(hooks_fixtures))) {
		sb->st_uid = geteuid();
		sb->st_mode &= (mode_t)~S_IWOTH;
	}

	return (0);
}

static void
hooks_save_util_(void)
{
	if (hooks_saved_util)
		return;
	hooks_saved = util_libc;
	hooks_saved_util = 1;
}

void
hooks_trust_environment(void)
{
	char	builddir[PATH_MAX];
	int	len;

	ck_assert_ptr_ne(realpath(BUILDDIR, builddir), NULL);
	len = snprintf(hooks_fixtures, sizeof(hooks_fixtures), "%s/check_",
	    builddir);
	ck_assert_int_ge(len, 0);
	ck_assert_int_lt(len, (int)sizeof(hooks_fixtures));

	hooks_save_util_();
	util_libc.stat = hooks_environment_stat_;
}

void
hooks_restore(void)
{
	if (hooks_saved_util) {
		util_libc = hooks_saved;
		hooks_saved_util = 0;
	}
	if (hooks_saved_logging) {
		log_libc = hooks_saved_log;
		hooks_saved_logging = 0;
	}
	free(hooks_logged_msg);
	hooks_logged_msg = NULL;
}

static char *
hooks_nl_langinfo_(nl_item item)
{
	(void)item;

	return (hooks_codeset_name);
}

void
hooks_codeset(const char *codeset)
{
	int	len;

	len = snprintf(hooks_codeset_name, sizeof(hooks_codeset_name), "%s",
	    codeset);
	ck_assert_int_ge(len, 0);
	ck_assert_int_lt(len, (int)sizeof(hooks_codeset_name));

	hooks_save_util_();
	util_libc.nl_langinfo = hooks_nl_langinfo_;
}

static void
hooks_vsyslog_(int priority, const char *fmt, va_list ap)
{
	va_list	ap2;
	int	len;

	va_copy(ap2, ap);
	len = vsnprintf(NULL, 0, fmt, ap2);
	va_end(ap2);
	ck_assert_int_ge(len, 0);

	free(hooks_logged_msg);
	hooks_logged_msg = calloc((size_t)len + 1, sizeof(char));
	ck_assert_ptr_ne(hooks_logged_msg, NULL);
	(void)vsnprintf(hooks_logged_msg, (size_t)len + 1, fmt, ap);
	hooks_logged_prio = priority;
}

void
hooks_capture_log(void)
{
	if (!hooks_saved_logging) {
		hooks_saved_log = log_libc;
		hooks_saved_logging = 1;
	}
	log_libc.vsyslog = hooks_vsyslog_;
}

const char *
hooks_logged(void)
{
	return (hooks_logged_msg);
}

int
hooks_logged_priority(void)
{
	return (hooks_logged_prio);
}

int
hooks_next_fd(void)
{
	int	fd;

	fd = open("/dev/null", O_RDONLY);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(close(fd), 0);

	return (fd);
}

FILE *
hooks_popen_fail(const char *command, const char *mode)
{
	(void)command;
	(void)mode;

	return (NULL);
}

FILE *
hooks_popen_unreadable(const char *command, const char *mode)
{
	int	 fds[2];
	FILE	*fp;

	(void)command;
	(void)mode;

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(close(fds[0]), 0);
	fp = fdopen(fds[1], "w");
	ck_assert_ptr_ne(fp, NULL);

	return (fp);
}

int
hooks_pclose_fclose(FILE *fp)
{
	return (fclose(fp));
}

int
hooks_exchange_settings(void)
{
	struct imsgbuf	from, to;
	struct imsg	msg;
	int		fds[2], ret = 0, more;

	ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
	ck_assert_int_eq(fcntl(fds[0], F_SETFL, O_NONBLOCK), 0);
	ck_assert_int_eq(fcntl(fds[1], F_SETFL, O_NONBLOCK), 0);
	ck_assert_int_eq(imsgbuf_init(&from, fds[0]), 0);
	ck_assert_int_eq(imsgbuf_init(&to, fds[1]), 0);

	cfg_msg_compose(&from);
	ck_assert_int_eq(cfg_init(), 0);
	do {
		ck_assert_int_eq(imsgbuf_write(&from), 0);
		if (0 == imsgbuf_queuelen(&from))
			(void)shutdown(from.fd, SHUT_WR);
		more = imsgbuf_read(&to);
		while (0 == ret && 1 == imsgbuf_get(&to, &msg)) {
			ret = cfg_msg_receive(&msg);
			imsg_free(&msg);
		}
	} while (0 == ret && 1 == more);

	imsgbuf_clear(&from);
	imsgbuf_clear(&to);
	ck_assert_int_eq(close(fds[0]), 0);
	ck_assert_int_eq(close(fds[1]), 0);

	return (ret);
}
