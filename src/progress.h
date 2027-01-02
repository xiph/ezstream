/*
 * Copyright (C) 2026 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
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

#ifndef EZ_PROGRESS_H
#define EZ_PROGRESS_H

#include <stddef.h>
#include <time.h>

#define PROGRESS_PATIENCE_MS	10000

struct imsg;
struct imsgbuf;

struct progress_wait {
	char		*what;		/* or NULL */
	struct timespec  since;
	int		 is_late;

	char		*held;
	long long	 held_ms;
	int		 is_held_late;

	char		*last_input;
	char		*previous_input;
};

/* The last entry is the wait for the next track, while no process waits. */
struct progress {
	struct progress_wait	*waits;
	size_t			 num;
};

void	progress_report(struct imsgbuf *, int, const char *, const char *);
void	progress_report_meanwhile(struct imsgbuf *, const char *,
	    const char *);

void	progress_start(struct progress *, size_t);
int	progress_receive(struct progress *, size_t, struct imsg *);
void	progress_note_end(struct progress *, size_t);
int	progress_timeout(const struct progress *);
void	progress_check(struct progress *);
char *	progress_last_input(const struct progress *, size_t);
void	progress_stop(struct progress *);

#endif /* EZ_PROGRESS_H */
