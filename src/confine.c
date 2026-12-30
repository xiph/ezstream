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

#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
# ifndef EZ_TEST_HOOKS
static const
# endif
struct confine_libc	confine_libc = {
	pledge,
	unveil
};

static int	confine_fail_(const char *);
static int	confine_(const char *, const char *);

static int
confine_fail_(const char *call)
{
	log_error("confinement failed: %s: %s", call, strerror(errno));

	return (-1);
}

static int
confine_(const char *promises, const char *readable)
{
	if (NULL != readable && 0 > confine_libc.unveil(readable, "r"))
		return (confine_fail_("unveil"));
	if (0 > confine_libc.pledge(promises, NULL))
		return (confine_fail_("pledge"));

	return (0);
}

int
confine_watcher(void)
{
	return (confine_("stdio proc", NULL));
}

int
confine_parser(void)
{
	return (confine_("stdio sendfd", NULL));
}

/*
 * TagLib tries to open the file for writing first. Without wpath, pledge(2)
 * ends the process for that; with it, unveil(2) refuses it.
 */
int
confine_tags(const char *filename)
{
	return (confine_("stdio rpath wpath", filename));
}

int
confine_stream(const char *name, cfg_server_t server)
{
	(void)name;
	(void)server;

	return (0);
}

int
confine_programme(void)
{
	return (0);
}

void
confine_describe(char *text, size_t size)
{
	(void)snprintf(text, size, "enabled: pledge, unveil");
}
#else
# define CONFINE_NUM_PARTS	2

struct confine_part {
	const char	*name;
	int		 state;		/* 1, 0 if it is missing, or less */
	int		 error;
};

struct confine_paths {
	char	**names;		/* up to a NULL */
	size_t	  num;
};

/* The C library also loads conversions of encodings from there. */
static const char *const	confine_libraries[] = {
	"/usr", "/lib", "/lib64", "/nix/store", "/gnu/store", NULL
};

static void	confine_(struct confine_part *, const char *const [],
		    const unsigned short [], int);
static void	confine_log_(const char *, const struct confine_part *);
static void	confine_add_(struct confine_paths *, const char *);
static void	confine_add_around_(struct confine_paths *, const char *);
static void	confine_add_path_(struct confine_paths *, const char *);
static void	confine_add_variable_(struct confine_paths *, const char *);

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

static void
confine_log_(const char *stream, const struct confine_part *parts)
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
		log_warning("%s%s%sconfinement %s: %s",
		    NULL != stream ? "stream: " : "",
		    NULL != stream ? stream : "", NULL != stream ? ": " : "",
		    0 < num_working ? "degraded" : "failed", text);
}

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
		confine_add_around_(paths, path);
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
confine_add_variable_(struct confine_paths *paths, const char *variable)
{
	const char	*value = getenv(variable);
	char		*list, *path;

	if (NULL == value)
		return;
	list = xstrdup(value);
	for (path = strtok(list, ":"); NULL != path; path = strtok(NULL, ":"))
		confine_add_path_(paths, path);
	xfree(list);
}

int
confine_watcher(void)
{
	static const char *const	nothing[] = { NULL };
	struct confine_part		parts[CONFINE_NUM_PARTS];

	confine_(parts, nothing, NULL, 1);

	return (0);
}

int
confine_parser(void)
{
	struct confine_part	parts[CONFINE_NUM_PARTS];

	confine_(parts, confine_libraries, NULL, 0);
	confine_log_(NULL, parts);

	return (0);
}

int
confine_tags(const char *filename)
{
	const char *const	track[] = { filename, NULL };
	struct confine_part	parts[CONFINE_NUM_PARTS];

	confine_(parts, track, NULL, 0);

	return (0);
}

int
confine_programme(void)
{
	struct confine_part	parts[CONFINE_NUM_PARTS];

	/* A playlist may name any file. */
	confine_(parts, NULL, NULL, 0);

	return (0);
}

int
confine_stream(const char *name, cfg_server_t server)
{
	/* OpenSSL looks in the last one whether the system wants FIPS mode. */
	static const char *const	settings[] = {
		"/etc", "/proc/sys/crypto", NULL
	};
	/* They lead the C library and OpenSSL to files. */
	static const char *const	variables[] = {
		"LOCPATH", "GCONV_PATH", "HOSTALIASES", "OPENSSL_CONF",
		"SSL_CERT_DIR", "SSL_CERT_FILE", NULL
	};
	const char *const		certificates[] = {
		cfg_server_get_ca_file(server), cfg_server_get_ca_dir(server),
		cfg_server_get_client_cert(server)
	};
	struct confine_paths		paths = { NULL, 0 };
	struct confine_part		parts[CONFINE_NUM_PARTS];
	unsigned short			ports[] = { 0, 0, 0 };
	size_t				i;

	for (i = 0; NULL != confine_libraries[i]; i++)
		confine_add_(&paths, confine_libraries[i]);
	for (i = 0; NULL != settings[i]; i++)
		confine_add_(&paths, settings[i]);
	confine_add_around_(&paths, "/etc/resolv.conf");
	for (i = 0; NULL != variables[i]; i++)
		confine_add_variable_(&paths, variables[i]);
	for (i = 0; i < sizeof(certificates) / sizeof(certificates[0]); i++)
		if (NULL != certificates[i])
			confine_add_path_(&paths, certificates[i]);

	ports[0] = (unsigned short)cfg_server_get_port(server);
	/* libshout sends the stream to the next one. */
	if (CFG_PROTO_ICY == cfg_server_get_protocol(server) &&
	    USHRT_MAX > ports[0])
		ports[1] = (unsigned short)(ports[0] + 1);

	confine_(parts, (const char *const *)paths.names, ports, 0);
	if (-2 == parts[0].state)
		confine_log_(name, parts);

	for (i = 0; i < paths.num; i++)
		xfree(paths.names[i]);
	xfree(paths.names);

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
