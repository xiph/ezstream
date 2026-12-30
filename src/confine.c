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

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "confine.h"
#include "confine_private.h"
#include "landlock.h"
#include "log.h"
#include "seccomp.h"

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
	int		 state;		/* 1, 0 if it is missing, or -1 */
	int		 error;
};

static void	confine_(struct confine_part *, const char *const [], int);
static void	confine_log_(const struct confine_part *);

static void
confine_(struct confine_part *parts, const char *const readable[],
    int may_signal)
{
	/* The log needs the time zone, whose file may be out of reach later. */
	tzset();

	parts[0].name = "Landlock";
	parts[0].state = landlock_confine(readable, may_signal);
	parts[0].error = errno;
	parts[1].name = "seccomp";
	parts[1].state = seccomp_confine(may_signal);
	parts[1].error = errno;
}

static void
confine_log_(const struct confine_part *parts)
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
		log_warning("confinement %s: %s",
		    0 < num_working ? "degraded" : "failed", text);
}

int
confine_watcher(void)
{
	static const char *const	nothing[] = { NULL };
	struct confine_part		parts[CONFINE_NUM_PARTS];

	confine_(parts, nothing, 1);

	return (0);
}

int
confine_parser(void)
{
	/* libxml2 converts encodings with what the C library loads there. */
	static const char *const	libraries[] = {
		"/usr", "/lib", "/lib64", NULL
	};
	struct confine_part		parts[CONFINE_NUM_PARTS];

	confine_(parts, libraries, 0);
	confine_log_(parts);

	return (0);
}

int
confine_tags(const char *filename)
{
	const char *const	track[] = { filename, NULL };
	struct confine_part	parts[CONFINE_NUM_PARTS];

	confine_(parts, track, 0);

	return (0);
}

int
confine_programme(void)
{
	struct confine_part	parts[CONFINE_NUM_PARTS];

	/* A playlist may name any file. */
	confine_(parts, NULL, 0);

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
