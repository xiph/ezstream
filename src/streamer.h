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

#include <imsg.h>
#include <stddef.h>

/* In the order of their start, with a process for each stream. */
enum streamer_role {
	STREAMER_INTAKE,
	STREAMER_STREAM,
	STREAMER_NONE
};

/*
 * A program's number. One of each may run, besides those that were let go.
 * STREAMER_ENCODER is the first stream's; those of the others follow.
 */
enum streamer_kind {
	STREAMER_QUERY,
	STREAMER_DECODER,
	STREAMER_ENCODER
};

/* Far more than any command that a system runs. */
#define STREAMER_MSG_MAX	(1024 * 1024)

/* How long a stream may go without being on time. */
#define STREAMER_LAG_S		8

/*
 * A descriptor that comes with a request is the program's standard input. The
 * process that reads a file's tags counts as a query, but unlike a program, it
 * is ended once the intake process lets it go. Once the programme is over, the
 * intake process says how ezstream has to end.
 */
enum streamer_msg {
	STREAMER_PEER,
	STREAMER_DECODE,
	STREAMER_ENCODE,
	STREAMER_METADATA,
	STREAMER_PLAYLIST,
	STREAMER_TAGS,
	STREAMER_LET_GO,
	STREAMER_WAITS,
	STREAMER_MEANWHILE,
	STREAMER_FINISHED,
	STREAMER_REFUSED,
	STREAMER_FAILED,
	STREAMER_STARTED,
	STREAMER_ENDED
};

struct streamer_peer {
	char		*stream;	/* the name of that stream */
	struct imsgbuf	 channel;
};

int	streamer_run(const char *, const char *const *, size_t);

enum streamer_role
	streamer_requested(int, char *[]);
int	streamer_init(char *[], struct imsgbuf *, struct streamer_peer **);
void	streamer_exit(struct imsgbuf *, struct streamer_peer *, int);

#endif /* EZ_STREAMER_H */
