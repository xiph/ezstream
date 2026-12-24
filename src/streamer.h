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

struct imsgbuf;

/* In the order of their start. */
enum streamer_role {
	STREAMER_INTAKE,
	STREAMER_STREAM,
	STREAMER_NONE
};

/* One program of each kind may run, besides those that were let go. */
enum streamer_kind {
	STREAMER_DECODER,
	STREAMER_ENCODER,
	STREAMER_QUERY,
	STREAMER_NUM_KINDS
};

/* Far more than any command that a system runs. */
#define STREAMER_MSG_MAX	(1024 * 1024)

/* A descriptor that comes with a request is the program's standard input. */
enum streamer_msg {
	STREAMER_PEER,
	STREAMER_DECODE,
	STREAMER_ENCODE,
	STREAMER_METADATA,
	STREAMER_PLAYLIST,
	STREAMER_WAITS,
	STREAMER_REFUSED,
	STREAMER_FAILED,
	STREAMER_STARTED,
	STREAMER_ENDED
};

int	streamer_run(const char *);

enum streamer_role
	streamer_requested(int, char *[]);
int	streamer_init(char *[], struct imsgbuf *, struct imsgbuf *);

#endif /* EZ_STREAMER_H */
