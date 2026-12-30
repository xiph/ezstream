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

#ifndef EZ_TAGS_H
#define EZ_TAGS_H

#include <sys/types.h>

#include <imsg.h>

#include "mdata.h"

/*
 * The type of the answer, a track's tags as from mdata_pack(). If ezstream is
 * upgraded while it runs, the new version answers the old one.
 */
#define TAGS_ANSWER	1

/* The exit status of a process that couldn't be confined, and has said so */
#define TAGS_NOT_CONFINED	2

int	tags_start(const char *, const char *, pid_t *);

/* 0 if there is more of the answer to come. NULL stands for no tags. */
int	tags_receive(struct imsgbuf *, mdata_t *);

int	tags_is_requested(int, char *[]);
int	tags_run(char *[]);

#endif /* EZ_TAGS_H */
