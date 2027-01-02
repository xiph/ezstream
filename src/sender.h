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

#ifndef EZ_SENDER_H
#define EZ_SENDER_H

#include <stdint.h>

#include "mdata.h"
#include "stream.h"

struct imsgbuf;

/*
 * SENDER_TRACK is answered once, with SENDER_ENDED, SENDER_REFUSED or
 * SENDER_LOST. With SENDER_GO_ON, the stream goes on reading standard input.
 * The track says when it starts, and the answer when the next one is due: in ms
 * by CLOCK_MONOTONIC, or 0 if unknown.
 *
 * SENDER_LIVE is a SENDER_TRACK without a schedule: whatever arrives is sent at
 * once, and the answer is always 0. The ID of SENDER_ENDED is 1 if something
 * new still arrived at least a second after the beginning.
 *
 * The ID of both limits how many ms a stream may have been silent when the
 * track starts. After more, it connects anew, because libshout doesn't notice
 * that the server has dropped the connection. It also does so if the last WebM
 * or Matroska file was cut off, because libshout would read the next file as
 * the rest of a frame. With an ID of 0, it keeps its connection.
 *
 * SENDER_ASK is answered once: with SENDER_ON_TIME as soon as no audio is
 * overdue, or with SENDER_SHORT if there is none to send. SENDER_SHORT says
 * when the next piece is due, like the answers to SENDER_TRACK.
 */
enum sender_msg {
	SENDER_TRACK,
	SENDER_LIVE,
	SENDER_GO_ON,
	SENDER_METADATA,
	SENDER_SKIP,
	SENDER_ASK,
	SENDER_CONNECTED,
	SENDER_NOT_CONNECTED,
	SENDER_ENDED,
	SENDER_REFUSED,
	SENDER_LOST,
	SENDER_ON_TIME,
	SENDER_SHORT
};

int	sender_compose_track(struct imsgbuf *, int, uint32_t, long long,
	    const char *, mdata_t);
void	sender_compose_live(struct imsgbuf *, int, uint32_t, mdata_t);
void	sender_compose_metadata(struct imsgbuf *, mdata_t);

int	sender_run(stream_t, struct imsgbuf *, struct imsgbuf *);

#endif /* EZ_SENDER_H */
