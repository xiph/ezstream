/*
 *  ezstream - source client for Icecast with external en-/decoder support
 *  Copyright (C) 2003 - 2006 Ed Zaleski <oddsock@oddsock.org>
 *  Copyright (C) 2007 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2 as
 *  published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "compat.h"

#include <sys/types.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "util.h"
#include "util_private.h"
#include "xalloc.h"

#ifndef BUFSIZ
# define BUFSIZ 1024
#endif

#ifndef EZ_TEST_HOOKS
static const
#endif
struct util_libc	 util_libc = {
	ftruncate,
	fprintf,
	fflush,
	atexit,
	stat,
	nl_langinfo,
	open,
#ifdef HAVE_ICONV
	iconv
#endif
};

static char		*pidfile_path;
static FILE		*pidfile_file;
static pid_t		 pidfile_pid;
static unsigned int	 pidfile_numlocks;

static char *	util_iconvert_(const char *, const char *, const char *);
static int	util_others_can_modify_(const struct stat *);
static int	util_check_trusted_(const char *, struct stat *);
static struct util_dict *
		util_dict_match_(const char *, struct util_dict[]);

static char *
util_iconvert_(const char *in_str, const char *from, const char *to)
{
#ifdef HAVE_ICONV
	iconv_t 		 cd;
	ICONV_CONST char	*input, *ip;
	size_t			 input_len;
	char			*output;
	size_t			 output_size;
	char			 buf[BUFSIZ], *bp;
	size_t			 bufavail;
	size_t			 out_pos;
	char			*tocode;
	int			 at_end;

	if (NULL == in_str)
		return (xstrdup(""));

	tocode = xstrdup(to);
	if ((cd = iconv_open(tocode, from)) == (iconv_t)-1 &&
	    (cd = iconv_open("", from)) == (iconv_t)-1 &&
	    (cd = iconv_open(tocode, "")) == (iconv_t)-1) {
		xfree(tocode);
		log_syserr(ERROR, errno, "iconv_open");
		return (xstrdup(in_str));
	}

	ip = input = (ICONV_CONST char *)in_str;
	input_len = strlen(input);
	output_size = 1;
	output = xcalloc(output_size, sizeof(char));
	out_pos = 0;
	output[out_pos] = '\0';
	do {
		char	*op;
		size_t	 count;

		buf[0] = '\0';
		bp = buf;
		bufavail = sizeof(buf) - 1;

		at_end = 0 == input_len;
		if (at_end)
			(void)util_libc.iconv(cd, NULL, NULL, &bp, &bufavail);
		else if (util_libc.iconv(cd, &ip, &input_len, &bp, &bufavail) ==
		    (size_t)-1 &&
		    errno != E2BIG && 0 < bufavail) {
			*bp++ = '?';
			ip++;
			input_len--;
			bufavail--;
		}
		*bp = '\0';

		count = sizeof(buf) - bufavail - 1;

		output_size += count;
		op = output = xreallocarray(output, output_size, sizeof(char));
		op += out_pos;
		memcpy(op, buf, count);
		out_pos += count;
		op += count;
		*op = '\0';
	} while (!at_end);

	if (iconv_close(cd) == -1) {
		log_syserr(ERROR, errno, "iconv_close");
		xfree(output);
		xfree(tocode);
		return (xstrdup(in_str));
	}

	xfree(tocode);
	return (output);
#else
	(void)from;
	(void)to;

	if (NULL == in_str)
		return (xstrdup(""));

	return (xstrdup(in_str));
#endif /* HAVE_ICONV */
}

static int
util_others_can_modify_(const struct stat *st)
{
	if (S_ISDIR(st->st_mode) && (st->st_mode & S_ISVTX))
		return (0);

	return ((st->st_mode & S_IWOTH) != 0);
}

static int
util_check_trusted_(const char *path, struct stat *st)
{
	if (0 > util_libc.stat(path, st)) {
		log_error("%s: %s", path, strerror(errno));
		return (-1);
	}
	if (0 != st->st_uid && geteuid() != st->st_uid) {
		log_error("%s: not owned by root or the current user", path);
		return (-1);
	}
	if (util_others_can_modify_(st)) {
		log_error("%s: world writeable", path);
		return (-1);
	}

	return (0);
}

static struct util_dict *
util_dict_match_(const char *s, struct util_dict dicts[])
{
	struct util_dict	*d;

	for (d = dicts; d && d->from; d++) {
		if (d->from[0] && 0 == strncmp(s, d->from, strlen(d->from)))
			return (d);
	}

	return (NULL);
}

const char *
util_get_progname(const char *argv0)
{
#ifdef HAVE___PROGNAME
	extern char	*__progname;

	(void)argv0;

	return (__progname);
#else
	if (argv0 == NULL) {
		return (UTIL_DEFAULT_PROGNAME);
	} else {
		const char	*p = strrchr(argv0, '/');

		if (p == NULL)
			p = argv0;
		else
			p++;

		return (p);
	}
#endif /* HAVE___PROGNAME */
}

int
util_open_std_fds(void)
{
	int	fd;

	for (fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++) {
		if (-1 != fcntl(fd, F_GETFD))
			continue;
		/* open() returns the lowest free descriptor, which is fd. */
		if (fd != util_libc.open("/dev/null", O_RDWR))
			return (-1);
	}

	return (0);
}

int
util_open_null(void)
{
	const int	fd = util_libc.open("/dev/null", O_RDWR);

	if (0 <= fd)
		(void)fcntl(fd, F_SETFD, FD_CLOEXEC);

	return (fd);
}

size_t
util_count_free_files(size_t max)
{
	int	*fds = xcalloc(max, sizeof(*fds));
	size_t	 num = 0, i;
	int	 error;

	while (num < max && 0 <= (fds[num] = util_open_null()))
		num++;
	error = errno;
	for (i = 0; i < num; i++)
		(void)close(fds[i]);
	xfree(fds);
	errno = error;

	return (num);
}

int
util_check_poll(int num)
{
	if (0 <= num || EINTR == errno || EAGAIN == errno)
		return (0);
	/* By POSIX, there are more entries than the process may open files. */
	log_syserr(ERROR, EINVAL == errno ? EMFILE : errno, "poll");

	return (-1);
}

int
util_write_pid_file(const char *path)
{
	int	 save_errno = 0;
	pid_t	 pid;

	if (NULL == path)
		return (0);

	xfree(pidfile_path);
	pidfile_path = xstrdup(path);

	if (NULL != pidfile_file)
		fclose(pidfile_file);
	if (NULL == (pidfile_file = fopen(pidfile_path, "a+"))) {
		xfree(pidfile_path);
		pidfile_path = NULL;
		return (-1);
	}

	(void)fcntl(fileno(pidfile_file), F_SETFD, FD_CLOEXEC);
	if (0 > flock(fileno(pidfile_file), LOCK_EX | LOCK_NB)) {
		save_errno = errno;
		(void)fclose(pidfile_file);
		pidfile_file = NULL;
		xfree(pidfile_path);
		pidfile_path = NULL;
		errno = save_errno;
		return (-1);
	}

	pid = getpid();
	if (0 > util_libc.ftruncate(fileno(pidfile_file), 0) ||
	    0 >= util_libc.fprintf(pidfile_file, "%ld\n", (long)pid) ||
	    0 > util_libc.fflush(pidfile_file))
		goto error;

	if (0 == pidfile_numlocks) {
		pidfile_pid = pid;
		if (0 != util_libc.atexit(util_remove_pid_file))
			goto error;
		pidfile_numlocks++;
	}

	return (0);

error:
	save_errno = errno;
	(void)unlink(pidfile_path);
	xfree(pidfile_path);
	pidfile_path = NULL;
	(void)fclose(pidfile_file);
	pidfile_file = NULL;
	pidfile_pid = 0;
	errno = save_errno;

	return (-1);
}

void
util_unlink_pid_file(void)
{
	if (NULL != pidfile_path && getpid() == pidfile_pid)
		(void)unlink(pidfile_path);
}

void
util_remove_pid_file(void)
{
	if (NULL != pidfile_path && getpid() == pidfile_pid) {
		util_unlink_pid_file();
		xfree(pidfile_path);
		pidfile_path = NULL;
		(void)fclose(pidfile_file);
		pidfile_file = NULL;
	}
}

int
util_strrcmp(const char *s, const char *sub)
{
	size_t	slen = strlen(s);
	size_t	sublen = strlen(sub);

	if (sublen > slen)
		return (1);

	return (!!memcmp(s + slen - sublen, sub, sublen));
}

int
util_strrcasecmp(const char *s, const char *sub)
{
	char		*s_cpy = xstrdup(s);
	char		*sub_cpy = xstrdup(sub);
	unsigned char	*p;
	int		 ret;

	for (p = (unsigned char *)s_cpy; *p != '\0'; p++)
		*p = (unsigned char)tolower(*p);

	for (p = (unsigned char *)sub_cpy; *p != '\0'; p++)
		*p = (unsigned char)tolower(*p);

	ret = util_strrcmp(s_cpy, sub_cpy);

	xfree(s_cpy);
	xfree(sub_cpy);

	return (ret);
}

char *
util_char2utf8(const char *in_str)
{
	char	*codeset;

	setlocale(LC_CTYPE, "");
	codeset = util_libc.nl_langinfo((nl_item)CODESET);
	setlocale(LC_CTYPE, "C");

	return (util_iconvert_(in_str, codeset, "UTF-8"));
}

char *
util_utf82char(const char *in_str)
{
	char	*codeset;

	setlocale(LC_CTYPE, "");
	codeset = util_libc.nl_langinfo((nl_item)CODESET);
	setlocale(LC_CTYPE, "C");

	return (util_iconvert_(in_str, "UTF-8", codeset));
}

char *
util_expand_words(const char *in, struct util_dict dicts[])
{
	struct util_dict	*d;
	const char		*s, *piece;
	char			*out;
	size_t			 out_size, used, len;

	/* empty input string? */
	if (!in[0])
		return (NULL);

	out_size = strlen(in) + 1;
	out = xcalloc(out_size, sizeof(*out));
	used = 0;
	s = in;
	while (*s) {
		if ((d = util_dict_match_(s, dicts)) != NULL) {
			piece = d->to;
			len = strlen(d->to);
			s += strlen(d->from);
		} else {
			piece = s;
			len = 1;
			s++;
		}
		while (out_size - used <= len) {
			out = xreallocarray(out, out_size, 2);
			out_size *= 2;
		}
		memcpy(out + used, piece, len);
		used += len;
	}
	out[used] = '\0';

	return (out);
}

char *
util_shellquote(const char *in)
{
	const char	 escaped_quote[] = "'\\''";
	const size_t	 escaped_quote_len = strlen(escaped_quote);
	char		*out, *out_p;
	const char	*in_p;

	out = xreallocarray(NULL, strlen(in) + 1, escaped_quote_len);

	out_p = out;
	*out_p++ = '\'';
	for (in_p = in; '\0' != *in_p; in_p++) {
		if ('\'' == *in_p) {
			memcpy(out_p, escaped_quote, escaped_quote_len);
			out_p += escaped_quote_len;
		} else
			*out_p++ = *in_p;
	}
	*out_p++ = '\'';
	*out_p = '\0';

	return (out);
}

char *
util_shellquote_program(const char *path)
{
	const char	*prefix;
	size_t		 len;
	char		*program;
	char		*quoted;

	if (NULL == strchr(path, '/'))
		prefix = "./";
	else
		prefix = "";

	len = strlen(prefix) + strlen(path);
	program = xmalloc(len + 1);
	(void)snprintf(program, len + 1, "%s%s", prefix, path);
	quoted = util_shellquote(program);
	xfree(program);

	return (quoted);
}

char *
util_trusted_file(const char *path, struct stat *st)
{
	char		 resolved[PATH_MAX];
	char		 dir[PATH_MAX];
	char		*slash;
	struct stat	 dir_st;

	if (NULL == realpath(path, resolved)) {
		log_error("%s: %s", path, strerror(errno));
		return (NULL);
	}
	if (0 > util_check_trusted_(resolved, st))
		return (NULL);

	(void)strlcpy(dir, resolved, sizeof(dir));
	while (0 != strcmp(dir, "/")) {
		slash = strrchr(dir, '/');
		if (slash == dir)
			slash[1] = '\0';
		else
			*slash = '\0';
		if (0 > util_check_trusted_(dir, &dir_st))
			return (NULL);
	}

	return (xstrdup(resolved));
}

char *
util_trusted_program(const char *path)
{
	struct stat	 st;
	char		*resolved;

	resolved = util_trusted_file(path, &st);
	if (NULL == resolved)
		return (NULL);
	if (!(st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
		log_error("%s: not an executable program", resolved);
		xfree(resolved);
		return (NULL);
	}

	return (resolved);
}

int
util_check_status(const char *name, int status)
{
	if (WIFSIGNALED(status)) {
		log_error("%s: exited with signal %d", name, WTERMSIG(status));
		return (-1);
	}
	if (0 != WEXITSTATUS(status)) {
		log_error("%s: exited with error code %d", name,
		    WEXITSTATUS(status));
		return (-1);
	}

	return (0);
}
