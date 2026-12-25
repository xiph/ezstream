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

#include <check.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script.h"

#define SCRIPT_FOREVER	1000000000L
#define SCRIPT_PATIENCE	10000000L
#define SCRIPT_TIMERS	16

static void	script_reach_(long);
static void	script_step_(void);
static int	script_advance_(long);

static const struct script	*script;
static const struct script_step	*script_steps;
static char			 script_text[262144];
static size_t			 script_len;
static long			 script_ms;
static long			 script_acted;	/* the last time */
static const char		*script_last = "";
static struct {
	long		 at;
	const char	*what;
}				 script_timers[SCRIPT_TIMERS];

void
script_start(const struct script *s, const struct script_step *steps)
{
	int	i;

	for (i = 0; i < SCRIPT_TIMERS; i++)
		script_timers[i].at = LONG_MAX;
	script = s;
	script_steps = steps;
	script_text[0] = '\0';
	script_len = 0;
	script_ms = 0;
	script_acted = 0;
	script_last = "";
}

void
script_note(const char *fmt, ...)
{
	const size_t	size = sizeof(script_text);
	va_list 	ap;

	script_len += (size_t)snprintf(&script_text[script_len],
	    size - script_len, "%ld ", script_ms);
	if (script_len >= size)
		abort();
	va_start(ap, fmt);
	script_len += (size_t)vsnprintf(&script_text[script_len],
	    size - script_len, fmt, ap);
	va_end(ap);
	if (script_len + 1 >= size)
		abort();
	script_text[script_len++] = '\n';
	script_text[script_len] = '\0';
}

void
script_event(const char *event)
{
	script_last = event;
}

const char *
script_trace(void)
{
	return (script_text);
}

long
script_now(void)
{
	return (script_ms);
}

void
script_later(long ms, const char *what)
{
	int	i = 0;

	while (LONG_MAX != script_timers[i].at) {
		if (SCRIPT_TIMERS == ++i)
			abort();
	}
	script_timers[i].at = script_ms + ms;
	script_timers[i].what = what;
}

static void
script_reach_(long at)
{
	if (script_ms < at)
		script_ms = at;
}

static void
script_step_(void)
{
	const char	*what = script_steps->what;

	script_last = "";
	script_acted = script_ms;
	script_steps++;
	script_note("> %s", what);
	script->act(what);
}

static int
script_advance_(long until)
{
	const char	*when = script_steps->when;
	long		 at = LONG_MAX;
	int		 i, first = 0;

	if (NULL != when && isdigit((unsigned char)when[0]))
		at = atol(when);
	else if (NULL != when && 0 == strcmp(when, script_last)) {
		script_step_();
		return (1);
	}
	for (i = 1; i < SCRIPT_TIMERS; i++) {
		if (script_timers[i].at < script_timers[first].at)
			first = i;
	}
	if (until < at && until < script_timers[first].at)
		return (0);
	if (at <= script_timers[first].at) {
		script_reach_(at);
		script_step_();
	} else {
		script_reach_(script_timers[first].at);
		script_timers[first].at = LONG_MAX;
		script->act(script_timers[first].what);
	}

	return (1);
}

void
script_pass(long ms)
{
	const long	end = script_ms + ms;

	script->look();
	while (script_advance_(end))
		;
	script_ms = end;
}

int
script_poll(struct pollfd *fds, nfds_t num, int timeout)
{
	const long	end = 0 > timeout ? SCRIPT_FOREVER :
			    script_ms + timeout;
	int		ret;

	for (;;) {
		script->look();
		while (script_advance_(script_ms))
			;
		if (0 != (ret = poll(fds, num, 0)))
			return (ret);
		if (script_advance_(end))
			continue;
		if (0 <= timeout && script_acted + SCRIPT_PATIENCE > end) {
			script_ms = end;
			return (0);
		}
		script_note("stuck");
		script_acted = script_ms;
		if (NULL == script_steps->when)
			script->hang_up();
		else
			script_steps++;
	}
}

int
script_clock_gettime(clockid_t id, struct timespec *ts)
{
	ck_assert_int_eq((int)id, (int)CLOCK_MONOTONIC);
	ts->tv_sec = 100 + script_ms / 1000;
	ts->tv_nsec = script_ms % 1000 * 1000000L;

	return (0);
}

/* The text after "error" is libshout's. */
void
script_vsyslog(int priority, const char *fmt, va_list ap)
{
	char	 text[1024], *end;

	(void)vsnprintf(text, sizeof(text), fmt, ap);
	if (0 == strncmp(text, "stream: ", 8) &&
	    NULL != (end = strstr(text, ": error ")))
		*end = '\0';
	script_note("log %d: %s", priority, text);
}
