/*
 * Copyright (C) 2026        Moritz Grimm <mgrimm@mrsserver.net>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>
#include <sys/stat.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "cfg_server.h"
#include "confine.h"
#include "confine_private.h"
#include "landlock_private.h"
#include "seccomp_private.h"

#include "hooks.h"

#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
# define HAVE_PROMISES	1
#elif defined(HAVE_LANDLOCK) && defined(SECCOMP_ARCH)
# define HAVE_BOTH	1
# include <linux/filter.h>
# include <sys/prctl.h>
# include <sys/syscall.h>
#endif

#define TRACK	BUILDDIR "/check_confine-track.ogg"
#define FOLDER	BUILDDIR "/check_confine-folder"
/* For unveil(2), a replaced file is the same one, for Landlock it isn't. */
#ifdef HAVE_PROMISES
# define FILES_BY_NAME		1
# define CERT_IN(directory)	FOLDER directory "/cert.pem"
#else
# define FILES_BY_NAME		0
# define CERT_IN(directory)	FOLDER directory
#endif
#define CONFIG	"/etc/radio.xml"
#define PROGRAM "/usr/local/bin/ezstream"
#define PIDFILE "/var/run/radio.pid"

Suite * confine_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static int	tags_(void);
static int	programme_(void);
static int	stream_(void);
static int	control_(void);
static int	worker_(void);
static void	make_folder_(void);

static int	(*const processes[])(void) = {
	confine_watcher, confine_parser, tags_, programme_, stream_, control_,
	worker_
};
#define NUM_PROCESSES	(int)(sizeof(processes) / sizeof(processes[0]))
/* On Linux, the last two keep everything. */
#define NUM_CONFINED	5
static cfg_server_t	server;

/* Directories, a file, and links with their targets */
static const struct {
	const char	*path, *target;
}	folder[] = {
	{ FOLDER, NULL },
	{ FOLDER "/real", NULL },
	{ FOLDER "/link", NULL },
	{ FOLDER "/hashed", NULL },
	{ FOLDER "/other", NULL },
	{ FOLDER "/other/below", NULL },
	{ FOLDER "/a:b", NULL },
	{ FOLDER "/real/cert.pem", "" },
	{ FOLDER "/a:b/cert.pem", "" },
	{ FOLDER "/link/cert.pem", "../real/cert.pem" },
	{ FOLDER "/hashed/0a1b2c3d.0", "../real/cert.pem" },
	{ FOLDER "/hashed/directory", "../other/below" },
	{ FOLDER "/hashed/gone", "nowhere" }
};
#define NUM_ENTRIES	(int)(sizeof(folder) / sizeof(folder[0]))

/* By locale(7), iconv(1), hostname(7) and openssl-env(7) */
static const struct {
	const char	*name;
	int		 is_list;
}	variables[] = {
	{ "LOCPATH", 1 },
	{ "GCONV_PATH", 1 },
	{ "HOSTALIASES", 0 },
	{ "OPENSSL_CONF", 0 },
	{ "OPENSSL_CONF_INCLUDE", 0 },
	{ "OPENSSL_ENGINES", 0 },
	{ "OPENSSL_MODULES", 0 },
	{ "SSL_CERT_DIR", 1 },
	{ "SSL_CERT_FILE", 0 }
};
#define NUM_VARIABLES	(int)(sizeof(variables) / sizeof(variables[0]))

static int
tags_(void)
{
	return (confine_tags(TRACK));
}

static int
programme_(void)
{
	return (confine_programme(CONFIG));
}

static int
stream_(void)
{
	return (confine_stream("radio", server));
}

static int
control_(void)
{
	return (confine_control(PROGRAM, PIDFILE));
}

static int
worker_(void)
{
	return (confine_worker(PROGRAM, CONFIG));
}

static void
make_folder_(void)
{
	FILE	*file;
	int	 i;

	for (i = 0; i < NUM_ENTRIES; i++) {
		if (NULL == folder[i].target)
			ck_assert(0 == mkdir(folder[i].path, 0700) ||
			    EEXIST == errno);
		else if ('\0' != folder[i].target[0])
			ck_assert(0 == symlink(folder[i].target,
			    folder[i].path) || EEXIST == errno);
		else {
			file = fopen(folder[i].path, "w");
			ck_assert_ptr_ne(file, NULL);
			ck_assert_int_eq(fclose(file), 0);
		}
	}
}

#ifdef HAVE_PROMISES
# define MAX_PATHS	32

static int	pledge_(const char *, const char *);
static int	unveil_(const char *, const char *);
static int	unveil_never_(const char *, const char *);
static int	may_read_(const char *);
static void	again_(void);

static struct {
	int		 pledge_error;
	int		 failing_unveil;	/* which call, or -1 */
	int		 unveil_error;
	const char	*promises;
	char		 unveiled[4096];	/* a line for each path */
	int		 num_unveiled, num_readable;
	ino_t		 readable[MAX_PATHS];
}	kernel;

static int
pledge_(const char *promises, const char *execpromises)
{
	ck_assert_ptr_eq(execpromises, NULL);
	ck_assert_ptr_eq(kernel.promises, NULL);
	kernel.promises = promises;
	errno = kernel.pledge_error;

	return (0 == kernel.pledge_error ? 0 : -1);
}

static int
unveil_(const char *path, const char *permissions)
{
	const size_t	len = strlen(kernel.unveiled);
	struct stat	st;

	/* It would change nothing any more. */
	ck_assert_ptr_eq(kernel.promises, NULL);
	(void)snprintf(kernel.unveiled + len, sizeof(kernel.unveiled) - len,
	    "%s %s\n", permissions, path);
	if (0 == strcmp(permissions, "r") && 0 == stat(path, &st)) {
		ck_assert_int_lt(kernel.num_readable, MAX_PATHS);
		kernel.readable[kernel.num_readable++] = st.st_ino;
	}
	if (kernel.failing_unveil != kernel.num_unveiled++)
		return (0);
	errno = kernel.unveil_error;

	return (-1);
}

static int
unveil_never_(const char *path, const char *permissions)
{
	(void)path;
	(void)permissions;
	errno = ENOENT;

	return (-1);
}

static int
may_read_(const char *path)
{
	struct stat	st;
	int		i;

	ck_assert_int_eq(stat(path, &st), 0);
	for (i = 0; i < kernel.num_readable; i++)
		if (kernel.readable[i] == st.st_ino)
			return (1);

	return (0);
}

/* In the order of processes[]. An empty permission hides the file. */
static const struct {
	const char	*promises, *unveiled;
	int		 num_unveiled;
}	needs[NUM_PROCESSES] = {
	{ "stdio proc", "", 0 },
	{ "stdio sendfd", "", 0 },
	{ "stdio rpath wpath", "r " TRACK "\n", 1 },
	{ "stdio rpath sendfd recvfd", "r /\n " CONFIG "\n", 2 },
	{ "stdio rpath inet dns recvfd",
	    "r /etc/ssl\nr /usr/share/locale\n", 2 },
	{ "stdio rpath wpath cpath proc exec",
	    "rx " PROGRAM "\nrw /dev/null\nc " PIDFILE "\n", 3 },
	{ "stdio rpath wpath proc exec sendfd recvfd",
	    "r /\n " CONFIG "\nrw /dev/null\nrx /bin/sh\nrx " PROGRAM
	    "\n", 5 }
};

START_TEST(test_confine_promises)
{
	ck_assert_int_eq(processes[_i](), 0);
	ck_assert_str_eq(kernel.promises, needs[_i].promises);
	ck_assert_str_eq(kernel.unveiled, needs[_i].unveiled);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

/* unveil(2) doesn't say whether it follows a link. */
START_TEST(test_confine_hides_target)
{
	char	real[PATH_MAX], text[PATH_MAX + 32];

	ck_assert_ptr_ne(realpath(FOLDER "/real/cert.pem", real), NULL);
	(void)snprintf(text, sizeof(text), "r /\n %s\n", real);
	ck_assert_int_eq(confine_programme(FOLDER "/link/cert.pem"), 0);
	ck_assert_str_eq(kernel.unveiled, text);
}
END_TEST

/* Then nothing can be read, and that is no failure of ezstream. */
START_TEST(test_confine_track_gone)
{
	kernel.failing_unveil = 0;
	kernel.unveil_error = ENOENT;
	ck_assert_int_eq(confine_tags(TRACK), 0);
	ck_assert_str_eq(kernel.unveiled, "r " TRACK "\n /\n");
	ck_assert_str_eq(kernel.promises, "stdio rpath wpath");
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_confine_track_gone_failed)
{
	char	text[256];

	(void)snprintf(text, sizeof(text), "confinement failed: unveil: %s",
	    strerror(ENOENT));
	confine_libc.unveil = unveil_never_;
	ck_assert_int_eq(confine_tags(TRACK), -1);
	ck_assert_ptr_eq(kernel.promises, NULL);
	ck_assert_str_eq(hooks_logged(), text);
}
END_TEST

START_TEST(test_confine_no_pidfile)
{
	ck_assert_int_eq(confine_control(PROGRAM, NULL), 0);
	ck_assert_str_eq(kernel.unveiled, "rx " PROGRAM "\nrw /dev/null\n");
	ck_assert_str_eq(kernel.promises, needs[5].promises);
}
END_TEST

START_TEST(test_confine_pledge_failed)
{
	char	text[256];

	kernel.pledge_error = EINVAL;
	(void)snprintf(text, sizeof(text),
	    "%sconfinement failed: pledge: %s",
	    stream_ == processes[_i] ? "stream: radio: " : "",
	    strerror(EINVAL));
	ck_assert_int_eq(processes[_i](), -1);
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}
END_TEST

START_TEST(test_confine_unveil_failed)
{
	char	text[256];
	int	i;

	(void)snprintf(text, sizeof(text),
	    "%sconfinement failed: unveil: %s",
	    stream_ == processes[_i] ? "stream: radio: " : "",
	    strerror(EPERM));
	for (i = 0; i < needs[_i].num_unveiled; i++) {
		kernel.num_unveiled = 0;
		kernel.failing_unveil = i;
		ck_assert_int_eq(processes[_i](), -1);
		ck_assert_int_eq(kernel.num_unveiled, i + 1);
		ck_assert_ptr_eq(kernel.promises, NULL);
		ck_assert_str_eq(hooks_logged(), text);
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	}
}
END_TEST
#endif /* HAVE_PROMISES */

#ifdef HAVE_BOTH
# define MAX_RULES	64
# define MAX_PORTS	4

static int	open_(const char *, int, ...);
static int	open_last_(const char *, int, ...);
static long	system_(long, ...);
static int	prctl_(int, ...);
static int	was_asked_(const char *);
static int	may_read_(const char *);
static void	again_(void);

static struct {
	int		landlock, file_error, ports_error, seccomp; /* or 0 */
	int		num_rules, num_rulesets, num_lists, num_ports;
	uint64_t	ports[MAX_PORTS];
	uint64_t	fs, scoped;
	ino_t		readable[MAX_RULES];
	unsigned short	len;
	char		asked[4096];		/* a line for each path */
}	kernel;

/* Not every path is on every system. */
static int
open_(const char *path, int flags, ...)
{
	(void)strlcat(kernel.asked, path, sizeof(kernel.asked));
	(void)strlcat(kernel.asked, "\n", sizeof(kernel.asked));

	return (open(path, flags));
}

/* The ruleset has got the last descriptor. */
static int
open_last_(const char *path, int flags, ...)
{
	(void)path;
	(void)flags;
	errno = EMFILE;

	return (-1);
}

static long
system_(long number, ...)
{
	struct __attribute__((packed)) {
		uint64_t	allowed;
		int32_t 	fd;
	}		 rule;
	uint64_t	 rights[3];
	const void	*data;
	struct stat	 st;
	va_list 	 ap;

	va_start(ap, number);
	if (SYS_landlock_create_ruleset == number) {
		data = va_arg(ap, const void *);
		if (NULL != data) {
			kernel.num_rulesets++;
			memcpy(rights, data, sizeof(rights));
			kernel.fs = rights[0];
			kernel.scoped = rights[2];
		}
	} else if (SYS_landlock_add_rule == number) {
		(void)va_arg(ap, int);
		if (2 == va_arg(ap, int)) {
			memcpy(rights, va_arg(ap, const void *),
			    2 * sizeof(rights[0]));
			va_end(ap);
			ck_assert_int_lt(kernel.num_ports, MAX_PORTS);
			kernel.ports[kernel.num_ports++] = rights[1];
			errno = kernel.ports_error;
			return (0 == kernel.ports_error ? 0 : -1);
		}
		memcpy(&rule, va_arg(ap, const void *), sizeof(rule));
		ck_assert_int_lt(kernel.num_rules, MAX_RULES);
		ck_assert_int_eq(fstat(rule.fd, &st), 0);
		kernel.readable[kernel.num_rules++] = st.st_ino;
		if (0 != kernel.file_error) {
			va_end(ap);
			errno = kernel.file_error;
			return (-1);
		}
	}
	va_end(ap);
	if (0 != kernel.landlock) {
		errno = kernel.landlock;
		return (-1);
	}
	if (SYS_landlock_create_ruleset != number)
		return (0);

	return (NULL == data ? 7 : dup(STDERR_FILENO));
}

static int
prctl_(int option, ...)
{
	const struct sock_fprog *program = NULL;
	va_list 		 ap;

	va_start(ap, option);
	if (PR_SET_SECCOMP == option) {
		(void)va_arg(ap, unsigned long);
		program = va_arg(ap, const struct sock_fprog *);
	}
	va_end(ap);
	if (PR_SET_SECCOMP != option)
		return (0);
	if (NULL != program) {
		kernel.num_lists++;
		kernel.len = program->len;
		return (0);
	}
	errno = 0 != kernel.seccomp ? kernel.seccomp : EFAULT;

	return (-1);
}

static int
was_asked_(const char *path)
{
	char	line[PATH_MAX];

	(void)snprintf(line, sizeof(line), "\n%s\n", path);

	return (NULL != strstr(kernel.asked, line));
}

static int
may_read_(const char *path)
{
	struct stat	st;
	int		i;

	ck_assert_int_eq(stat(path, &st), 0);
	for (i = 0; i < kernel.num_rules; i++)
		if (kernel.readable[i] == st.st_ino)
			return (1);

	return (0);
}

START_TEST(test_confine_watcher)
{
	unsigned short	len;

	ck_assert_int_eq(confine_watcher(), 0);
	ck_assert_int_eq(kernel.num_rules, 0);
	ck_assert_uint_eq(kernel.scoped, 0x1);
	ck_assert_int_eq(kernel.num_lists, 1);
	len = kernel.len;

	/* The others' list has the signals, too. */
	ck_assert_int_eq(confine_tags(TRACK), 0);
	ck_assert_uint_lt(len, kernel.len);
}
END_TEST

START_TEST(test_confine_parser)
{
	ck_assert_int_eq(confine_parser(), 0);
	ck_assert_str_eq(kernel.asked,
	    "\n/usr\n/lib\n/lib64\n/nix/store\n/gnu/store\n");
	ck_assert_int_eq(may_read_("/usr"), 1);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
}
END_TEST

START_TEST(test_confine_tags)
{
	ck_assert_int_eq(confine_tags(TRACK), 0);
	ck_assert_int_eq(kernel.num_rules, 1);
	ck_assert_int_eq(may_read_(TRACK), 1);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
}
END_TEST

/* A playlist may name any file. */
START_TEST(test_confine_programme)
{
	ck_assert_int_eq(programme_(), 0);
	ck_assert_int_eq(kernel.num_rulesets, 1);
	ck_assert_int_eq(kernel.num_rules, 0);
	ck_assert_uint_eq(kernel.fs & 0xe, 0x2);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
}
END_TEST

START_TEST(test_confine_stream)
{
	static const char *const	system[] = {
		"/usr", "/lib", "/lib64", "/nix/store", "/gnu/store", "/etc",
		"/proc/sys/crypto"
	};
	char				resolver[PATH_MAX];
	unsigned short			len;
	int				i;

	ck_assert_int_eq(confine_stream("radio", server), 0);
	for (i = 0; i < 7; i++)
		ck_assert_int_eq(was_asked_(system[i]), 1);
	ck_assert_int_eq(may_read_("/etc"), 1);
	if (NULL != realpath("/etc/resolv.conf", resolver))
		ck_assert_int_eq(may_read_(dirname(resolver)), 1);
	ck_assert_int_eq(may_read_("/"), 0);
	ck_assert_uint_eq(kernel.fs & 0xe, 0xe);
	ck_assert_uint_eq(kernel.scoped, 0x3);
	ck_assert_int_eq(kernel.num_lists, 1);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	len = kernel.len;

	/* Its list has no sockets. */
	ck_assert_int_eq(programme_(), 0);
	ck_assert_uint_lt(len, kernel.len);
}
END_TEST

START_TEST(test_confine_stream_ports)
{
	static const struct {
		const char	*protocol, *port;
		int		 num;
		uint64_t	 ports[MAX_PORTS];
	}	servers[] = {
		{ "HTTP", "8000", 2, { 53, 8000 } },
		{ "HTTPS", "443", 2, { 53, 443 } },
		{ "HTTP", "65535", 2, { 53, 65535 } },
		{ "ICY", "8000", 3, { 53, 8000, 8001 } },
		{ "ICY", "65535", 2, { 53, 65535 } }
	};
	size_t	i;
	int	port;

	for (i = 0; i < sizeof(servers) / sizeof(servers[0]); i++) {
		kernel.num_ports = 0;
		ck_assert_int_eq(cfg_server_set_protocol(server, NULL,
		    servers[i].protocol, NULL), 0);
		ck_assert_int_eq(cfg_server_set_port(server, NULL,
		    servers[i].port, NULL), 0);
		ck_assert_int_eq(confine_stream("radio", server), 0);
		ck_assert_int_eq(kernel.num_ports, servers[i].num);
		for (port = 0; port < servers[i].num; port++)
			ck_assert_uint_eq(kernel.ports[port],
			    servers[i].ports[port]);
	}
}
END_TEST

/* Every program would inherit what is refused. */
START_TEST(test_confine_keeps_all)
{
	ck_assert_int_eq(processes[_i](), 0);
	ck_assert_int_eq(kernel.num_rulesets, 0);
	ck_assert_int_eq(kernel.num_lists, 0);
}
END_TEST

/* What fails for all has been logged by the parser. */
START_TEST(test_confine_stream_failed)
{
	static const struct {
		int		 landlock, ports_error, seccomp;
		const char	*first;
		int		 error;
		const char	*rest;
	}	streams[] = {
		{ EPERM, 0, 0, NULL, 0, NULL },
		{ ENOSYS, 0, 0, NULL, 0, NULL },
		{ 0, 0, EPERM, NULL, 0, NULL },
		{ 0, EINVAL, 0, "degraded: Landlock: ", EINVAL, "" },
		{ 0, EINVAL, EINVAL, "failed: Landlock: ", EINVAL,
		    ", seccomp missing" }
	};
	char	text[512];

	kernel.landlock = streams[_i].landlock;
	kernel.ports_error = streams[_i].ports_error;
	kernel.seccomp = streams[_i].seccomp;
	ck_assert_int_eq(confine_stream("radio", server), 0);
	if (NULL == streams[_i].first) {
		ck_assert_ptr_eq(hooks_logged(), NULL);
		return;
	}
	(void)snprintf(text, sizeof(text), "stream: radio: confinement %s%s%s",
	    streams[_i].first, strerror(streams[_i].error), streams[_i].rest);
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
}
END_TEST

static const struct {
	int		 landlock, seccomp;
	const char	*result, *first;
	int		 first_error;
	const char	*second;
	int		 second_error;
}	failures[] = {
	{ EPERM, 0, "degraded", "Landlock: ", EPERM, "", 0 },
	{ 0, EPERM, "degraded", "seccomp: ", EPERM, "", 0 },
	{ EPERM, EACCES, "failed", "Landlock: ", EPERM, ", seccomp: ", EACCES },
	{ E2BIG, EINVAL, "failed", "Landlock: ", E2BIG, ", seccomp missing",
	    0 },
	{ ENOSYS, EPERM, "failed", "Landlock missing", 0, ", seccomp: ",
	    EPERM },
};
# define NUM_FAILURES	(int)(sizeof(failures) / sizeof(failures[0]))

START_TEST(test_confine_failed)
{
	const int	a = failures[_i].first_error;
	const int	b = failures[_i].second_error;
	char		text[512];

	kernel.landlock = failures[_i].landlock;
	kernel.seccomp = failures[_i].seccomp;
	(void)snprintf(text, sizeof(text), "confinement %s: %s%s",
	    failures[_i].result, failures[_i].first, a ? strerror(a) : "");
	(void)snprintf(text + strlen(text), sizeof(text) - strlen(text),
	    "%s%s", failures[_i].second, b ? strerror(b) : "");

	/* The others fail the same way. */
	ck_assert_int_eq(confine_watcher(), 0);
	ck_assert_int_eq(confine_tags(TRACK), 0);
	ck_assert_int_eq(programme_(), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(confine_parser(), 0);
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
}
END_TEST

/*
 * A rule that other processes don't have, and a lack of memory or descriptors,
 * may concern one process alone.
 */
START_TEST(test_confine_failed_alone)
{
	static const struct {
		int		(*process)(void);
		const char	*name;
		int		 has_files;
	}	alone[] = {
		{ confine_watcher, "", 0 },
		{ tags_, TRACK ": ", 1 },
		{ programme_, "", 0 },
		{ stream_, "stream: radio: ", 1 }
	};
	static const int	errors[] = { ENOMEM, EMFILE, ENFILE };
	const int		num = (int)(sizeof(alone) / sizeof(alone[0]));
	const char		*name = alone[_i % num].name;
	const int		error = errors[_i / num];
	char			 text[512];

	kernel.file_error = EINVAL;
	ck_assert_int_eq(alone[_i % num].process(), 0);
	(void)snprintf(text, sizeof(text),
	    "%sconfinement degraded: Landlock: %s", name, strerror(EINVAL));
	if (alone[_i % num].has_files)
		ck_assert_str_eq(hooks_logged(), text);
	else
		ck_assert_ptr_eq(hooks_logged(), NULL);

	kernel.file_error = 0;
	kernel.landlock = error;
	ck_assert_int_eq(alone[_i % num].process(), 0);
	(void)snprintf(text, sizeof(text),
	    "%sconfinement degraded: Landlock: %s", name, strerror(error));
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);

	kernel.landlock = 0;
	kernel.seccomp = error;
	ck_assert_int_eq(alone[_i % num].process(), 0);
	(void)snprintf(text, sizeof(text),
	    "%sconfinement degraded: seccomp: %s", name, strerror(error));
	ck_assert_str_eq(hooks_logged(), text);

	kernel.landlock = error;
	ck_assert_int_eq(alone[_i % num].process(), 0);
	(void)snprintf(text, sizeof(text), "%sconfinement failed: Landlock: "
	    "%s, seccomp: %s", name, strerror(error), strerror(error));
	ck_assert_str_eq(hooks_logged(), text);
}
END_TEST

START_TEST(test_confine_no_descriptor)
{
	char	text[512];

	landlock_libc.open = open_last_;
	(void)snprintf(text, sizeof(text), TRACK
	    ": confinement degraded: Landlock: %s", strerror(EMFILE));
	ck_assert_int_eq(confine_tags(TRACK), 0);
	ck_assert_int_eq(kernel.num_rulesets, 1);
	ck_assert_int_eq(kernel.num_lists, 1);
	ck_assert_str_eq(hooks_logged(), text);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);
}
END_TEST

START_TEST(test_confine_describe)
{
	static const struct {
		int		 landlock, seccomp;
		const char	*text;
		int		 first_error;
		const char	*rest;
		int		 second_error;
	}	answers[] = {
		{ 0, 0, "enabled: Landlock, seccomp", 0, "", 0 },
		{ ENOSYS, 0, "degraded: Landlock missing, seccomp", 0, "", 0 },
		{ EOPNOTSUPP, 0, "degraded: Landlock missing, seccomp", 0, "",
		    0 },
		{ EPERM, 0, "degraded: Landlock failed, seccomp", 0, "", 0 },
		{ 0, EINVAL, "degraded: Landlock, seccomp missing", 0, "", 0 },
		{ 0, EPERM, "degraded: Landlock, seccomp failed", 0, "", 0 },
		{ EPERM, EINVAL, "failed: Landlock: ", EPERM,
		    ", seccomp missing", 0 },
		{ ENOSYS, EPERM, "failed: Landlock missing", 0, ", seccomp: ",
		    EPERM },
		{ EPERM, EACCES, "failed: Landlock: ", EPERM, ", seccomp: ",
		    EACCES },
		{ ENOSYS, EINVAL, "n/a", 0, "", 0 }
	};
	size_t	i;
	int	a, b;
	char	expected[512], text[512];

	for (i = 0; i < sizeof(answers) / sizeof(answers[0]); i++) {
		a = answers[i].first_error;
		b = answers[i].second_error;
		(void)snprintf(expected, sizeof(expected), "%s%s",
		    answers[i].text, a ? strerror(a) : "");
		(void)snprintf(expected + strlen(expected),
		    sizeof(expected) - strlen(expected), "%s%s",
		    answers[i].rest, b ? strerror(b) : "");
		kernel.landlock = answers[i].landlock;
		kernel.seccomp = answers[i].seccomp;
		confine_describe(text, sizeof(text));
		ck_assert_str_eq(text, expected);
	}
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(kernel.num_rulesets, 0);
	ck_assert_int_eq(kernel.num_lists, 0);
}
END_TEST

START_TEST(test_confine_missing)
{
	static const struct {
		int	landlock, seccomp;
	}	missing[] = {
		{ ENOSYS, 0 }, { EOPNOTSUPP, 0 }, { 0, EINVAL },
		{ ENOSYS, EINVAL }
	};

	kernel.landlock = missing[_i].landlock;
	kernel.seccomp = missing[_i].seccomp;
	ck_assert_int_eq(confine_parser(), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(kernel.num_lists, 0 == missing[_i].seccomp);
}
END_TEST
#endif /* HAVE_BOTH */

#if defined(HAVE_PROMISES) || defined(HAVE_BOTH)
/* As if another process did it */
static void
again_(void)
{
# ifdef HAVE_PROMISES
	kernel.promises = NULL;
# else
	kernel.num_ports = 0;
# endif
}

/*
 * A certificate may be replaced, or a link to it. FOLDER/link leads to
 * FOLDER/real, and in FOLDER/hashed one leads there, one to a directory, and
 * one nowhere.
 */
START_TEST(test_confine_stream_certificates)
{
	static const struct {
		int		(*set)(cfg_server_t, cfg_server_list_t,
				    const char *, const char **);
		const char	*path, *readable[2];
	}	certificates[] = {
		{ cfg_server_set_ca_file, FOLDER "/real/cert.pem",
		    { CERT_IN("/real"), CERT_IN("/real") } },
		{ cfg_server_set_client_cert, FOLDER "/real/cert.pem",
		    { CERT_IN("/real"), CERT_IN("/real") } },
		{ cfg_server_set_ca_file, FOLDER "/link/cert.pem",
		    { CERT_IN("/link"), CERT_IN("/real") } },
		{ cfg_server_set_client_cert, FOLDER "/link/cert.pem",
		    { CERT_IN("/link"), CERT_IN("/real") } },
		{ cfg_server_set_ca_dir, FOLDER "/hashed",
		    { FOLDER "/hashed", FOLDER "/real" } }
	};

	ck_assert_int_eq(stream_(), 0);
	ck_assert_int_eq(may_read_(FOLDER "/real"), 0);
	again_();

	ck_assert_int_eq(certificates[_i].set(server, NULL,
	    certificates[_i].path, NULL), 0);
	ck_assert_int_eq(stream_(), 0);
	ck_assert_int_eq(may_read_(certificates[_i].readable[0]), 1);
	ck_assert_int_eq(may_read_(certificates[_i].readable[1]), 1);
	ck_assert_int_eq(may_read_(FOLDER), 0);
	ck_assert_int_eq(may_read_(FOLDER "/other"), 0);
	ck_assert_int_eq(may_read_(FOLDER "/real"), FILES_BY_NAME && 4 > _i ?
	    0 : 1);
}
END_TEST

START_TEST(test_confine_stream_environment)
{
	const char	*name = variables[_i].name;
	const int	 is_list = variables[_i].is_list;

	ck_assert_int_eq(setenv(name, FOLDER "/real/cert.pem", 1), 0);
	ck_assert_int_eq(stream_(), 0);
	ck_assert_int_eq(may_read_(CERT_IN("/real")), 1);
	ck_assert_int_eq(may_read_(FOLDER "/link"), 0);
	again_();

	ck_assert_int_eq(setenv(name, FOLDER "/nowhere::" FOLDER "/link:"
	    FOLDER "/other", 1), 0);
	ck_assert_int_eq(stream_(), 0);
	ck_assert_int_eq(may_read_(FOLDER "/link"), is_list);
	ck_assert_int_eq(may_read_(FOLDER "/other"), is_list);
	ck_assert_int_eq(may_read_(FOLDER), 0);
	again_();

	ck_assert_int_eq(setenv(name, FOLDER "/a:b/cert.pem", 1), 0);
	ck_assert_int_eq(stream_(), 0);
	ck_assert_int_eq(may_read_(CERT_IN("/a:b")), !is_list);
	ck_assert_int_eq(unsetenv(name), 0);
}
END_TEST

#endif /* HAVE_PROMISES || HAVE_BOTH */

START_TEST(test_confine_works)
{
	ck_assert_int_eq(processes[_i](), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

#ifndef HAVE_BOTH
START_TEST(test_confine_describe_other)
{
	char	text[512];

	confine_describe(text, sizeof(text));
# if defined(WITHOUT_CONFINEMENT)
	ck_assert_str_eq(text, "disabled");
# elif defined(HAVE_PROMISES)
	ck_assert_str_eq(text, "enabled: pledge, unveil");
	ck_assert_ptr_eq(kernel.promises, NULL);
# elif !defined(HAVE_LANDLOCK) && !defined(SECCOMP_ARCH)
	ck_assert_str_eq(text, "n/a");
# endif
}
END_TEST
#endif

#ifdef HAVE_BOTH
/* The log reads the time zone, which may be out of reach later. */
START_TEST(test_confine_time_zone)
{
	ck_assert_int_eq(setenv("TZ", "ABC-1", 1), 0);
	tzset();
	ck_assert_int_eq(setenv("TZ", "XYZ-2", 1), 0);
	ck_assert_int_eq(processes[_i](), 0);
	ck_assert_str_eq(tzname[0], "XYZ");
}
END_TEST
#endif

Suite *
confine_suite(void)
{
	Suite	*s;
	TCase	*tc_confine;

	s = suite_create("Confine");

	tc_confine = tcase_create("Confine");
	tcase_add_checked_fixture(tc_confine, setup_checked, teardown_checked);
	tcase_add_loop_test(tc_confine, test_confine_works, 0,
	    NUM_PROCESSES);
#ifndef HAVE_BOTH
	tcase_add_test(tc_confine, test_confine_describe_other);
#endif
#ifdef HAVE_PROMISES
	tcase_add_loop_test(tc_confine, test_confine_promises, 0,
	    NUM_PROCESSES);
	tcase_add_test(tc_confine, test_confine_hides_target);
	tcase_add_test(tc_confine, test_confine_track_gone);
	tcase_add_test(tc_confine, test_confine_track_gone_failed);
	tcase_add_test(tc_confine, test_confine_no_pidfile);
	tcase_add_loop_test(tc_confine, test_confine_pledge_failed, 0,
	    NUM_PROCESSES);
	tcase_add_loop_test(tc_confine, test_confine_unveil_failed, 2,
	    NUM_PROCESSES);
#endif
#if defined(HAVE_PROMISES) || defined(HAVE_BOTH)
	tcase_add_loop_test(tc_confine, test_confine_stream_certificates, 0,
	    5);
	tcase_add_loop_test(tc_confine, test_confine_stream_environment, 0,
	    NUM_VARIABLES);
#endif
#ifdef HAVE_BOTH
	tcase_add_loop_test(tc_confine, test_confine_time_zone, 0,
	    NUM_CONFINED);
	tcase_add_test(tc_confine, test_confine_watcher);
	tcase_add_test(tc_confine, test_confine_parser);
	tcase_add_test(tc_confine, test_confine_tags);
	tcase_add_test(tc_confine, test_confine_programme);
	tcase_add_test(tc_confine, test_confine_stream);
	tcase_add_test(tc_confine, test_confine_stream_ports);
	tcase_add_loop_test(tc_confine, test_confine_keeps_all, NUM_CONFINED,
	    NUM_PROCESSES);
	tcase_add_loop_test(tc_confine, test_confine_stream_failed, 0, 5);
	tcase_add_test(tc_confine, test_confine_describe);
	tcase_add_loop_test(tc_confine, test_confine_failed, 0, NUM_FAILURES);
	tcase_add_loop_test(tc_confine, test_confine_failed_alone, 0, 12);
	tcase_add_test(tc_confine, test_confine_no_descriptor);
	tcase_add_loop_test(tc_confine, test_confine_missing, 0, 4);
#endif
	suite_add_tcase(s, tc_confine);

	return (s);
}

void
setup_checked(void)
{
	FILE	*file = fopen(TRACK, "w");
	int	 i;

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_eq(fclose(file), 0);
	for (i = 0; i < NUM_VARIABLES; i++)
		ck_assert_int_eq(unsetenv(variables[i].name), 0);
	hooks_capture_log();
	server = cfg_server_create("radio");
	make_folder_();
#ifdef HAVE_PROMISES
	memset(&kernel, 0, sizeof(kernel));
	kernel.failing_unveil = -1;
	kernel.unveil_error = EPERM;
	confine_libc.pledge = pledge_;
	confine_libc.unveil = unveil_;
#endif
#ifdef HAVE_BOTH
	memset(&kernel, 0, sizeof(kernel));
	(void)strlcpy(kernel.asked, "\n", sizeof(kernel.asked));
	landlock_libc.open = open_;
	landlock_libc.syscall = system_;
	landlock_libc.prctl = prctl_;
	seccomp_libc.prctl = prctl_;
#endif
}

void
teardown_checked(void)
{
	int	i;

	hooks_restore();
	(void)unsetenv("TZ");
	(void)unlink(TRACK);
	cfg_server_destroy(&server);
	for (i = NUM_ENTRIES; 0 < i; i--)
		(void)remove(folder[i - 1].path);
}

int
main(void)
{
	int	 num_failed;
	SRunner	*sr;

	sr = srunner_create(confine_suite());

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
