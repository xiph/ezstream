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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <errno.h>
#include <imsg.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "child.h"
#include "log.h"
#include "mdata.h"
#include "playlist.h"
#include "program.h"
#include "streamer.h"
#include "xalloc.h"

static void	program_close_(struct program *);
static void	program_ask_(struct programs *, size_t, enum streamer_msg,
		    uint32_t, int, const char *, size_t);
static int	program_ask_codec_(struct programs *, size_t,
		    enum streamer_msg, uint32_t, mdata_t, int);
static void	program_ask_for_line_(struct programs *, enum streamer_msg,
		    uint32_t, size_t);
static void	program_log_command_(const struct programs *, const char *);
static int	program_note_start_(struct programs *, struct imsg *);
static void	program_note_failure_(struct programs *, struct imsg *);
static void	program_note_end_(struct program *, struct imsg *);
static int	program_note_(struct programs *, struct imsg *);

void
program_init(struct programs *p, struct imsgbuf *worker, size_t num_streams)
{
	size_t	i;

	memset(p, 0, sizeof(*p));
	p->worker = worker;
	p->num = STREAMER_ENCODER + num_streams;
	p->kinds = xcalloc(p->num, sizeof(*p->kinds));
	for (i = 0; i < p->num; i++)
		p->kinds[i].output = -1;
}

void
program_exit(struct programs *p)
{
	size_t	i;

	for (i = 0; i < p->num; i++)
		program_forget(&p->kinds[i]);
	xfree(p->kinds);
}

static void
program_close_(struct program *p)
{
	if (0 <= p->output)
		(void)close(p->output);
	p->output = -1;
}

/* The worker lets the previous program with this number go. */
static void
program_ask_(struct programs *p, size_t number, enum streamer_msg type,
    uint32_t id, int fd, const char *data, size_t len)
{
	p->asked = &p->kinds[number];
	program_forget(p->asked);
	p->asked->state = PROGRAM_ASKED;
	child_compose(p->worker, type, id, fd, data, len);
}

static void
program_ask_for_line_(struct programs *p, enum streamer_msg type,
    uint32_t id, size_t size)
{
	program_ask_(p, STREAMER_QUERY, type, id, -1, NULL, 0);
	p->asked->line = xcalloc(size, sizeof(char));
	p->asked->size = size;
}

static int
program_ask_codec_(struct programs *p, size_t number, enum streamer_msg type,
    uint32_t id, mdata_t md, int fd)
{
	char	*data;
	size_t	 len;

	data = mdata_pack(md, &len);
	if (STREAMER_MSG_MAX < len) {
		log_error("cannot reencode: %s: metadata longer than %d bytes",
		    mdata_get_filename(md), STREAMER_MSG_MAX);
		xfree(data);
		return (-1);
	}
	program_ask_(p, number, type, id, fd, data, len);
	xfree(data);

	return (0);
}

/* Returns -1 if there is too much metadata. */
int
program_ask_decoder(struct programs *p, mdata_t md)
{
	return (program_ask_codec_(p, STREAMER_DECODER, STREAMER_DECODE, 0,
	    md, -1));
}

/*
 * Asks for the encoder of a stream, counted from 0. Takes over the descriptor
 * of its input, which is -1 if it reads the file itself. Returns -1 if there
 * is too much metadata.
 */
int
program_ask_encoder(struct programs *p, size_t stream, mdata_t md, int input)
{
	const int	ret = program_ask_codec_(p, STREAMER_ENCODER + stream,
			    STREAMER_ENCODE, (uint32_t)stream, md, input);

	if (0 > ret && 0 <= input)
		(void)close(input);

	return (ret);
}

/* Which program runs is up to the worker's configuration. */
void
program_ask_metadata(struct programs *p, enum mdata_request request)
{
	program_ask_for_line_(p, STREAMER_METADATA, request, MDATA_LINE_SIZE);
}

void
program_ask_playlist(struct programs *p)
{
	program_ask_for_line_(p, STREAMER_PLAYLIST, 0, PLAYLIST_LINE_SIZE);
}

static void
program_log_command_(const struct programs *p, const char *command)
{
	if (&p->kinds[STREAMER_QUERY] == p->asked)
		log_debug("running command: %s", command);
	else
		log_info("running command: %s", command);
}

/* Returns -1 if the output is missing. */
static int
program_note_start_(struct programs *p, struct imsg *msg)
{
	struct ibuf	command;

	p->asked->output = imsg_get_fd(msg);
	if (0 > p->asked->output)
		return (-1);
	(void)imsg_get_ibuf(msg, &command);
	p->asked->command = xstrdup(ibuf_data(&command));
	program_log_command_(p, p->asked->command);
	p->asked->state = PROGRAM_RUNNING;

	return (1);
}

/* The worker has logged why it refuses a program, and sends no command then. */
static void
program_note_failure_(struct programs *p, struct imsg *msg)
{
	struct ibuf	command;

	if (0 == imsg_get_ibuf(msg, &command)) {
		program_log_command_(p, ibuf_data(&command));
		log_error("execution error: %s: %s",
		    (char *)ibuf_data(&command),
		    strerror((int)imsg_get_id(msg)));
	}
	p->asked->state = PROGRAM_NONE;
}

/* While the worker hasn't answered, this is about the previous program. */
static void
program_note_end_(struct program *p, struct imsg *msg)
{
	if (PROGRAM_RUNNING != p->state)
		return;
	(void)imsg_get_data(msg, &p->status, sizeof(p->status));
	p->state = PROGRAM_ENDED;
}

static int
program_note_(struct programs *p, struct imsg *msg)
{
	switch (imsg_get_type(msg)) {
	case STREAMER_STARTED:
		return (program_note_start_(p, msg));
	case STREAMER_ENDED:
		program_note_end_(&p->kinds[imsg_get_id(msg)], msg);
		break;
	default:
		program_note_failure_(p, msg);
		break;
	}

	return (1);
}

/* Returns 1, 0 when the worker has gone, or -1 for an invalid message. */
int
program_receive(struct programs *p)
{
	struct imsg	msg;
	int		ret;

	ret = imsgbuf_read(p->worker);
	if (0 > ret && ECONNRESET == errno)
		return (0);
	while (0 < ret && 1 == imsgbuf_get(p->worker, &msg)) {
		ret = program_note_(p, &msg);
		imsg_free(&msg);
	}

	return (ret);
}

/*
 * Reads a piece of the output, up to the end of the first line or as much as
 * fits. Nobody waits for the end of the output, because a program may leave
 * something behind that keeps it open.
 */
void
program_read(struct program *p)
{
	ssize_t  num;
	char	*end;

	num = read(p->output, &p->line[p->len], p->size - 1 - p->len);
	if (0 < num) {
		end = memchr(&p->line[p->len], '\n', (size_t)num);
		p->len += (size_t)num;
		if (NULL != end)
			end[1] = '\0';
		else if (p->size - 1 > p->len)
			return;
	} else if (0 > num) {
		log_error("%s: output read error: %s", p->command,
		    strerror(errno));
		xfree(p->line);
		p->line = NULL;
	}
	program_close_(p);
}

/* It has ended, and nothing of its line is missing. */
int
program_is_done(const struct program *p)
{
	return (PROGRAM_NONE == p->state ||
	    (PROGRAM_ENDED == p->state && 0 > p->output));
}

/* Returns NULL if there is no answer to go by. */
const char *
program_line(const struct program *p)
{
	return (PROGRAM_ENDED == p->state ? p->line : NULL);
}

void
program_forget(struct program *p)
{
	program_close_(p);
	xfree(p->command);
	xfree(p->line);
	memset(p, 0, sizeof(*p));
	p->output = -1;
}
