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

#ifndef EZ_SCRIPT_H
#define EZ_SCRIPT_H

#include <check.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "attributes.h"

/*
 * Runs a loop around poll() against a scripted other end. Time is virtual:
 * it passes only while there is nothing to do, or in script_pass().
 */
struct script_step {
	const char	*when;		/* in ms, or an event */
	const char	*what;
};

struct script {
	void	(*act)(const char *);	/* does what a step says */
	void	(*look)(void);		/* calls script_event() for news */
	void	(*hang_up)(void);	/* ends a loop that waits in vain */
};

void	script_start(const struct script *, const struct script_step *);
void	script_note(const char *, ...)
    ATTRIBUTE_FORMAT(printf, 1, 2);
void	script_event(const char *);
void	script_later(long, const char *);
void	script_pass(long);
const char *
	script_trace(void);
long	script_now(void);

int	script_poll(struct pollfd *, nfds_t, int);
int	script_clock_gettime(clockid_t, struct timespec *);
void	script_vsyslog(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

/*
 * Like ck_assert_int_eq() and ck_assert_str_eq(), which write a message each
 * time they pass: too slow for what happens at every turn of a loop.
 */
#define script_int_eq(X, Y) \
	do { \
		const intmax_t	 script_x = (X), script_y = (Y); \
		if (script_x != script_y) \
			ck_abort_msg("Assertion '%s == %s' failed: " \
			    "%jd, not %jd", #X, #Y, script_x, script_y); \
	} while (0)
#define script_str_eq(X, Y) \
	do { \
		const char	*const script_x = (X), *const script_y = (Y); \
		if (0 != strcmp(script_x, script_y)) \
			ck_abort_msg("Assertion '%s == %s' failed: " \
			    "\"%s\", not \"%s\"", #X, #Y, script_x, script_y); \
	} while (0)

#endif /* EZ_SCRIPT_H */
