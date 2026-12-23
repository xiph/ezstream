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

#ifndef EZ_STREAMER_H
#define EZ_STREAMER_H

#include <stdio.h>

#include "mdata.h"

struct imsgbuf;

/* In the order of their start. */
enum streamer_role {
	STREAMER_INTAKE,
	STREAMER_STREAM,
	STREAMER_NONE
};

int	streamer_run(const char *);

enum streamer_role
	streamer_requested(int, char *[]);
int	streamer_init(char *[], struct imsgbuf *);
int	streamer_reencode(mdata_t);
void	streamer_reencode_end(void);
FILE *	streamer_metadata(const char *, enum mdata_request);
FILE *	streamer_playlist(const char *);
int	streamer_query_end(FILE *, const char *);

#endif /* EZ_STREAMER_H */
