/*
 * Copyright (C) 2017 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#ifndef EZ_MDATA_H
#define EZ_MDATA_H

#include <stdio.h>

typedef struct mdata * mdata_t;

enum mdata_request {
	MDATA_ARTIST,
	MDATA_ALBUM,
	MDATA_TITLE,
	MDATA_SONGINFO,
	MDATA_NUM_REQUESTS
};

/* For the first line that a metadata program writes, with '\n' and '\0'. */
#define MDATA_LINE_SIZE BUFSIZ

mdata_t mdata_create(void);
void	mdata_destroy(mdata_t *);

void	mdata_set_normalize_strings(mdata_t, int);

int	mdata_set_file(mdata_t, const char *);
mdata_t mdata_read_tags(const char *);
void	mdata_set_tags(mdata_t, mdata_t);
int	mdata_parse_file(mdata_t, const char *);
void	mdata_set_unknown(mdata_t, const char *);
int	mdata_set_answer(mdata_t, const char *, enum mdata_request,
	    const char *, int);
char *	mdata_build_cmd(const char *, enum mdata_request);

const char *
	mdata_get_filename(mdata_t);
const char *
	mdata_get_name(mdata_t);
const char *
	mdata_get_artist(mdata_t);
const char *
	mdata_get_album(mdata_t);
const char *
	mdata_get_title(mdata_t);
const char *
	mdata_get_songinfo(mdata_t);

int	mdata_get_length(mdata_t);

char *	mdata_pack(mdata_t, size_t *);
mdata_t mdata_unpack(const char *, size_t);

char *	mdata_format(mdata_t, const char *);

#endif /* EZ_MDATA_H */
