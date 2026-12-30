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

#ifndef EZ_PROGRAM_H
#define EZ_PROGRAM_H

#include <stddef.h>

#include "mdata.h"
#include "streamer.h"

struct imsgbuf;

enum program_state {
	PROGRAM_NONE,		/* or refused, or not started */
	PROGRAM_ASKED,
	PROGRAM_RUNNING,
	PROGRAM_ENDED
};

/* An external program, as far as the worker has told the intake process. */
struct program {
	enum program_state	 state;
	int			 status;	/* as from waitpid() */
	int			 output;	/* a descriptor, or -1 */
	char			*command;
	char			*line;
	size_t			 len;
	size_t			 size;

	/* Only for the process that reads a file's tags */
	int			 is_tags;
	int			 error;		/* if it couldn't start */
	struct imsgbuf		*channel;
	int			 has_answer;
	mdata_t 		 tags;		/* or NULL without any */
};

struct programs {
	struct imsgbuf	*worker;
	struct program	*asked;
	size_t		 num_unanswered;	/* that nobody waits for */
	struct program	*kinds;		/* as numbered by streamer_kind */
	size_t		 num;
};

void	program_init(struct programs *, struct imsgbuf *, size_t);
void	program_exit(struct programs *);

int	program_ask_decoder(struct programs *, mdata_t);
int	program_ask_encoder(struct programs *, size_t, mdata_t, int);
void	program_ask_metadata(struct programs *, enum mdata_request);
void	program_ask_playlist(struct programs *);
void	program_ask_tags(struct programs *, const char *);
void	program_let_query_go(struct programs *);
int	program_is_asking(const struct programs *);

/* 0 if the worker is gone, -1 if it sent nonsense, -2 if the log says why. */
int	program_receive(struct programs *);

void	program_read(struct program *);
int	program_is_done(const struct program *);
const char *
	program_line(const struct program *);

/* -2 if ezstream is to end, and -1 if the cause says what is wrong. */
int	program_check_tags(const struct program *, char *, size_t);
void	program_forget(struct program *);

#endif /* EZ_PROGRAM_H */
