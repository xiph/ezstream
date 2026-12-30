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

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cfg_server.h"
#include "confine.h"
#include "confine_private.h"
#include "landlock.h"
#include "log.h"
#include "seccomp.h"
#include "xalloc.h"

struct confine_paths {
	char	**names;		/* up to a NULL */
	size_t	  num;
};

static void	confine_add_(struct confine_paths *, const char *);
static void	confine_add_around_(struct confine_paths *, const char *);
static void	confine_add_file_(struct confine_paths *, const char *);
static void	confine_add_path_(struct confine_paths *, const char *);
static void	confine_add_variable_(struct confine_paths *, const char *,
		    const char *);
static void	confine_find_paths_(struct confine_paths *,
		    const char *const [], cfg_server_t);
static void	confine_forget_paths_(struct confine_paths *);

static void
confine_add_(struct confine_paths *paths, const char *name)
{
	paths->names = xreallocarray(paths->names, paths->num + 2,
	    sizeof(paths->names[0]));
	paths->names[paths->num++] = xstrdup(name);
	paths->names[paths->num] = NULL;
}

/* The file may be replaced, or a link to it. */
static void
confine_add_around_(struct confine_paths *paths, const char *file)
{
	char	named[PATH_MAX], real[PATH_MAX];

	if (NULL == realpath(file, real))
		return;
	(void)strlcpy(named, file, sizeof(named));
	confine_add_(paths, dirname(named));
	confine_add_(paths, dirname(real));
}

/* A directory of certificates may have links to files elsewhere. */
static void
confine_add_path_(struct confine_paths *paths, const char *path)
{
	DIR		*dir = opendir(path);
	struct dirent	*entry;
	struct stat	 st;
	char		 file[PATH_MAX];

	if (NULL == dir) {
		confine_add_file_(paths, path);
		return;
	}
	confine_add_(paths, path);
	while (NULL != (entry = readdir(dir))) {
		(void)snprintf(file, sizeof(file), "%s/%s", path,
		    entry->d_name);
		if (0 == stat(file, &st) && S_ISREG(st.st_mode))
			confine_add_around_(paths, file);
	}
	(void)closedir(dir);
}

static void
confine_add_variable_(struct confine_paths *paths, const char *variable,
    const char *separators)
{
	const char	*value = getenv(variable);
	char		*list, *path;

	if (NULL == value)
		return;
	list = xstrdup(value);
	for (path = strtok(list, separators); NULL != path;
	    path = strtok(NULL, separators))
		confine_add_path_(paths, path);
	xfree(list);
}

/* What a stream reads: these directories, and what leads it to others */
static void
confine_find_paths_(struct confine_paths *paths, const char *const system[],
    cfg_server_t server)
{
	/* By the manuals of the C library and OpenSSL */
	static const char *const	lists[] = {
		"LOCPATH", "GCONV_PATH", "SSL_CERT_DIR", NULL
	};
	static const char *const	single[] = {
		"HOSTALIASES", "OPENSSL_CONF", "OPENSSL_CONF_INCLUDE",
		"OPENSSL_ENGINES", "OPENSSL_MODULES", "SSL_CERT_FILE", NULL
	};
	const char *const		certificates[] = {
		cfg_server_get_ca_file(server), cfg_server_get_ca_dir(server),
		cfg_server_get_client_cert(server)
	};
	size_t				i;

	for (i = 0; NULL != system[i]; i++)
		confine_add_(paths, system[i]);
	for (i = 0; NULL != lists[i]; i++)
		confine_add_variable_(paths, lists[i], ":");
	for (i = 0; NULL != single[i]; i++)
		confine_add_variable_(paths, single[i], "");
	for (i = 0; i < sizeof(certificates) / sizeof(certificates[0]); i++)
		if (NULL != certificates[i])
			confine_add_path_(paths, certificates[i]);
}

static void
confine_forget_paths_(struct confine_paths *paths)
{
	size_t	i;

	for (i = 0; i < paths->num; i++)
		xfree(paths->names[i]);
	xfree(paths->names);
}

#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
# ifndef EZ_TEST_HOOKS
static const
# endif
struct confine_libc	confine_libc = {
	pledge,
	unveil
};

static int	confine_fail_(const char *, const char *);
static int	confine_unveil_(const char *, const char *, const char *);
static int	confine_pledge_(const char *, const char *);
static int	confine_hide_(const char *);

/* unveil(2) remembers a file by its name, so it may be replaced. */
static void
confine_add_file_(struct confine_paths *paths, const char *file)
{
	char	real[PATH_MAX];

	if (NULL == realpath(file, real))
		return;
	confine_add_(paths, file);
	confine_add_(paths, real);
}

static int
confine_fail_(const char *stream, const char *call)
{
	log_error("%s%s%sconfinement failed: %s: %s",
	    NULL != stream ? "stream: " : "", NULL != stream ? stream : "",
	    NULL != stream ? ": " : "", call, strerror(errno));

	return (-1);
}

static int
confine_unveil_(const char *stream, const char *path, const char *permissions)
{
	return (0 > confine_libc.unveil(path, permissions) ?
	    confine_fail_(stream, "unveil") : 0);
}

static int
confine_pledge_(const char *stream, const char *promises)
{
	return (0 > confine_libc.pledge(promises, NULL) ?
	    confine_fail_(stream, "pledge") : 0);
}

/* Any file can be read, except this one, also if a link leads to it. */
static int
confine_hide_(const char *config)
{
	char	real[PATH_MAX];

	if (NULL == realpath(config, real))
		(void)strlcpy(real, config, sizeof(real));

	return (0 > confine_unveil_(NULL, "/", "r") ||
	    0 > confine_unveil_(NULL, real, "") ? -1 : 0);
}

int
confine_control(const char *self, const char *pidfile)
{
	if (0 > confine_unveil_(NULL, self, "rx") ||
	    0 > confine_unveil_(NULL, "/dev/null", "rw") ||
	    (NULL != pidfile && 0 > confine_unveil_(NULL, pidfile, "c")))
		return (-1);

	return (confine_pledge_(NULL, "stdio rpath wpath cpath proc exec"));
}

int
confine_worker(const char *self, const char *config)
{
	if (0 > confine_hide_(config) ||
	    0 > confine_unveil_(NULL, "/dev/null", "rw") ||
	    0 > confine_unveil_(NULL, "/bin/sh", "rx") ||
	    0 > confine_unveil_(NULL, self, "rx"))
		return (-1);

	return (confine_pledge_(NULL,
	    "stdio rpath wpath proc exec sendfd recvfd"));
}

int
confine_watcher(void)
{
	return (confine_pledge_(NULL, "stdio proc"));
}

int
confine_parser(void)
{
	return (confine_pledge_(NULL, "stdio sendfd"));
}

/*
 * TagLib tries to open the file for writing first. Without wpath, pledge(2)
 * ends the process for that; with it, unveil(2) refuses it. If the file's
 * directory has gone meanwhile, there is nothing to read.
 */
int
confine_tags(const char *filename)
{
	if (0 > confine_libc.unveil(filename, "r") &&
	    (ENOENT != errno || 0 > confine_libc.unveil("/", "")))
		return (confine_fail_(NULL, "unveil"));

	return (confine_pledge_(NULL, "stdio rpath wpath"));
}

int
confine_programme(const char *config)
{
	return (0 > confine_hide_(config) ? -1 :
	    confine_pledge_(NULL, "stdio rpath sendfd recvfd"));
}

int
confine_stream(const char *name, cfg_server_t server)
{
	static const char *const	system[] = {
		"/etc/ssl", "/usr/share/locale", NULL
	};
	struct confine_paths		paths = { NULL, 0 };
	size_t				i;
	int				ret = 0;

	confine_find_paths_(&paths, system, server);
	for (i = 0; i < paths.num && 0 == ret; i++)
		ret = confine_unveil_(name, paths.names[i], "r");
	confine_forget_paths_(&paths);

	return (0 > ret ? -1 :
	    confine_pledge_(name, "stdio rpath inet dns recvfd"));
}

void
confine_describe(char *text, size_t size)
{
	(void)snprintf(text, size, "enabled: pledge, unveil");
}
#else
# define CONFINE_NUM_PARTS	2
/* The C library also loads conversions of encodings from there. */
# define CONFINE_LIBRARIES	\
	"/usr", "/lib", "/lib64", "/nix/store", "/gnu/store"

struct confine_part {
	const char	*name;
	int		 state;		/* 1, 0 if it is missing, or less */
	int		 error;
};

static void	confine_(struct confine_part *, const char *const [],
		    const unsigned short [], int);
static int	confine_is_alone_(const struct confine_part *);
static void	confine_log_(const char *, const char *,
		    const struct confine_part *);
static void	confine_log_alone_(const char *, const char *,
		    const struct confine_part *);

/* For Landlock, a file that replaces another one is a different one. */
static void
confine_add_file_(struct confine_paths *paths, const char *file)
{
	confine_add_around_(paths, file);
}

static void
confine_(struct confine_part *parts, const char *const readable[],
    const unsigned short ports[], int may_signal)
{
	/* The log needs the time zone, whose file may be out of reach later. */
	tzset();

	parts[0].name = "Landlock";
	parts[0].state = landlock_confine(readable, ports, may_signal);
	parts[0].error = errno;
	parts[1].name = "seccomp";
	parts[1].state = seccomp_confine(NULL != ports, may_signal);
	parts[1].error = errno;
}

/* Whatever else the system refuses, it refuses for every process. */
static int
confine_is_alone_(const struct confine_part *part)
{
	return (-2 == part->state || (0 > part->state &&
	    (ENOMEM == part->error || EMFILE == part->error ||
	    ENFILE == part->error)));
}

static void
confine_log_(const char *kind, const char *name,
    const struct confine_part *parts)
{
	char	text[256] = "";
	size_t	len;
	int	i, num_working = 0, num_failed = 0;

	for (i = 0; i < CONFINE_NUM_PARTS; i++) {
		if (0 < parts[i].state) {
			num_working++;
			continue;
		}
		if (0 > parts[i].state)
			num_failed++;
		len = strlen(text);
		(void)snprintf(text + len, sizeof(text) - len, "%s%s%s%s",
		    0 < len ? ", " : "", parts[i].name,
		    0 > parts[i].state ? ": " : " missing",
		    0 > parts[i].state ? strerror(parts[i].error) : "");
	}
	if (0 < num_failed)
		log_warning("%s%s%sconfinement %s: %s", kind, name,
		    '\0' != name[0] ? ": " : "",
		    0 < num_working ? "degraded" : "failed", text);
}

/* The parser warns about what fails for all of them, once for each start. */
static void
confine_log_alone_(const char *kind, const char *name,
    const struct confine_part *parts)
{
	int	i, is_alone = 0;

	for (i = 0; i < CONFINE_NUM_PARTS; i++)
		is_alone |= confine_is_alone_(&parts[i]);
	if (is_alone)
		confine_log_(kind, name, parts);
}

int
confine_control(const char *self, const char *pidfile)
{
	(void)self;
	(void)pidfile;

	return (0);
}

int
confine_worker(const char *self, const char *config)
{
	(void)self;
	(void)config;

	return (0);
}

int
confine_watcher(void)
{
	static const char *const	nothing[] = { NULL };
	struct confine_part		parts[CONFINE_NUM_PARTS];

	confine_(parts, nothing, NULL, 1);
	confine_log_alone_("", "", parts);

	return (0);
}

int
confine_parser(void)
{
	static const char *const	libraries[] = {
		CONFINE_LIBRARIES, NULL
	};
	struct confine_part		parts[CONFINE_NUM_PARTS];

	confine_(parts, libraries, NULL, 0);
	confine_log_("", "", parts);

	return (0);
}

int
confine_tags(const char *filename)
{
	const char *const	track[] = { filename, NULL };
	struct confine_part	parts[CONFINE_NUM_PARTS];

	confine_(parts, track, NULL, 0);
	confine_log_alone_("", filename, parts);

	return (0);
}

int
confine_programme(const char *config)
{
	struct confine_part	parts[CONFINE_NUM_PARTS];

	(void)config;
	/* A playlist may name any file. */
	confine_(parts, NULL, NULL, 0);
	confine_log_alone_("", "", parts);

	return (0);
}

int
confine_stream(const char *name, cfg_server_t server)
{
	/* OpenSSL looks in the last one whether the system wants FIPS mode. */
	static const char *const	system[] = {
		CONFINE_LIBRARIES, "/etc", "/proc/sys/crypto", NULL
	};
	struct confine_paths		paths = { NULL, 0 };
	struct confine_part		parts[CONFINE_NUM_PARTS];
	unsigned short			ports[] = { 0, 0, 0 };

	confine_find_paths_(&paths, system, server);
	confine_add_around_(&paths, "/etc/resolv.conf");
	ports[0] = (unsigned short)cfg_server_get_port(server);
	/* libshout sends the stream to the next one. */
	if (CFG_PROTO_ICY == cfg_server_get_protocol(server) &&
	    USHRT_MAX > ports[0])
		ports[1] = (unsigned short)(ports[0] + 1);

	confine_(parts, (const char *const *)paths.names, ports, 0);
	confine_log_alone_("stream: ", name, parts);
	confine_forget_paths_(&paths);

	return (0);
}

# ifdef WITHOUT_CONFINEMENT
void
confine_describe(char *text, size_t size)
{
	(void)snprintf(text, size, "disabled");
}
# else
void
confine_describe(char *text, size_t size)
{
	struct confine_part	parts[CONFINE_NUM_PARTS];
	const char		*detail, *error;
	size_t			 len;
	int			 i, num_working = 0, num_failed = 0;

	parts[0].name = "Landlock";
	parts[0].state = landlock_find();
	parts[0].error = errno;
	parts[1].name = "seccomp";
	parts[1].state = seccomp_find();
	parts[1].error = errno;
	for (i = 0; i < CONFINE_NUM_PARTS; i++) {
		num_working += 0 < parts[i].state;
		num_failed += 0 > parts[i].state;
	}
	if (0 == num_working && 0 == num_failed) {
		(void)snprintf(text, size, "n/a");
		return;
	}

	(void)snprintf(text, size, "%s:", 0 == num_working ? "failed" :
	    CONFINE_NUM_PARTS > num_working ? "degraded" : "enabled");
	for (i = 0; i < CONFINE_NUM_PARTS; i++) {
		detail = error = "";
		if (0 == parts[i].state)
			detail = " missing";
		else if (0 > parts[i].state && 0 < num_working)
			detail = " failed";
		else if (0 > parts[i].state) {
			detail = ": ";
			error = strerror(parts[i].error);
		}
		len = strlen(text);
		(void)snprintf(text + len, size - len, "%s %s%s%s",
		    0 < i ? "," : "", parts[i].name, detail, error);
	}
}
# endif /* WITHOUT_CONFINEMENT */
#endif /* HAVE_PLEDGE && HAVE_UNVEIL */
