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

#ifndef EZ_PROGRESS_H
#define EZ_PROGRESS_H

#include <time.h>

#include "streamer.h"

struct imsg;
struct imsgbuf;

struct progress_wait {
	char		*what;		/* or NULL */
	struct timespec  since;
	int		 is_late;
};

/*
 * What the intake and the stream process wait for, as far as they have told
 * the worker. If neither of them says anything, they wait for each other,
 * which is the last one.
 */
struct progress {
	struct progress_wait	waits[STREAMER_NONE + 1];
};

void	progress_report(struct imsgbuf *, int, const char *, const char *);

void	progress_start(struct progress *);
int	progress_receive(struct progress *, enum streamer_role,
	    struct imsg *);
void	progress_note_end(struct progress *, enum streamer_role);
int	progress_timeout(const struct progress *);
void	progress_check(struct progress *);
void	progress_stop(struct progress *);

#endif /* EZ_PROGRESS_H */
