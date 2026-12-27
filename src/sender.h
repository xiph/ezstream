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

#ifndef EZ_SENDER_H
#define EZ_SENDER_H

#include <stdint.h>

#include "mdata.h"
#include "stream.h"

struct imsgbuf;

/*
 * Every track that comes with a descriptor gets one answer: it has ended, the
 * server has refused its metadata, or the connection was lost. A track
 * without one goes on with the same data. The answer says when the next track
 * is due, and a track when it starts: in ms by CLOCK_MONOTONIC, or 0 if that
 * isn't known, as after a file without a playing time, or if it was cut off
 * within a WebM or Matroska file.
 *
 * The ID of a track is 0 if the stream process has to keep its connection. It
 * says otherwise for how many ms that may have had nothing to send until the
 * track starts: after that, the server may have dropped it, which libshout
 * doesn't tell. So the stream process connects anew then, and also if it was
 * cut off within a WebM or Matroska file, because libshout takes the next one's
 * beginning for the rest of a frame.
 *
 * Asked during a track, a stream process says once that it is on time, as soon
 * as no audio is waiting that is due, or that it is short, if none is waiting.
 * The ID says then in how many ms the next piece is due.
 */
enum sender_msg {
	SENDER_TRACK,
	SENDER_METADATA,
	SENDER_SKIP,
	SENDER_ASK,
	SENDER_CONNECTED,
	SENDER_ENDED,
	SENDER_REFUSED,
	SENDER_LOST,
	SENDER_ON_TIME,
	SENDER_SHORT
};

int	sender_compose_track(struct imsgbuf *, int, uint32_t, long long,
	    const char *, mdata_t);
void	sender_compose_metadata(struct imsgbuf *, mdata_t);

int	sender_run(stream_t, struct imsgbuf *, struct imsgbuf *);

#endif /* EZ_SENDER_H */
