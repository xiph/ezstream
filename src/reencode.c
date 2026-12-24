/*
 * Copyright (C) 2007 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "reencode.h"
#include "util.h"
#include "xalloc.h"

/* The smallest Linux limit for a single exec argument, NUL included. */
#define REENCODE_CMD_SIZE_MAX	(128UL * 1024UL)

static cfg_encoder_t
		reencode_encoder_(cfg_stream_t);
static cfg_decoder_t
		reencode_decoder_(cfg_encoder_t, const char *);
static int	reencode_uses_title_(cfg_encoder_t, cfg_decoder_t);
static char *	reencode_quote_(const char *);
static char *	reencode_songinfo_(mdata_t, int);
static char *	reencode_expand_(const char *, const char *, mdata_t, int);
static char *	reencode_limit_(char *, const char *);

static cfg_encoder_t
reencode_encoder_(cfg_stream_t s)
{
	return (cfg_encoder_list_find(cfg_get_encoders(),
	    cfg_stream_get_encoder(s)));
}

/* Returns NULL if there is none, or if the encoder doesn't need one. */
static cfg_decoder_t
reencode_decoder_(cfg_encoder_t encoder, const char *extension)
{
	if (cfg_encoder_reads_files(encoder))
		return (NULL);

	return (cfg_decoder_list_findext(cfg_get_decoders(), extension));
}

static int
reencode_uses_title_(cfg_encoder_t encoder, cfg_decoder_t decoder)
{
	return (NULL != strstr(cfg_encoder_get_program(encoder),
	    PLACEHOLDER_TITLE) ||
	    (NULL != decoder && NULL != strstr(cfg_decoder_get_program(decoder),
	    PLACEHOLDER_TITLE)));
}

static char *
reencode_quote_(const char *value)
{
	char	*str, *quoted;

	str = util_utf82char(value);
	quoted = util_shellquote(str);
	xfree(str);

	return (quoted);
}

static char *
reencode_songinfo_(mdata_t md, int uses_title)
{
	const char	*format = cfg_get_metadata_format_str();
	char		*str, *quoted;

	if (NULL == cfg_get_metadata_program() && uses_title)
		return (util_shellquote(""));
	if (NULL == cfg_get_metadata_program() || NULL == format)
		return (reencode_quote_(mdata_get_songinfo(md)));

	str = mdata_format(md, format);
	quoted = reencode_quote_(str);
	xfree(str);

	return (quoted);
}

static char *
reencode_expand_(const char *program, const char *filename, mdata_t md,
    int uses_title)
{
	struct util_dict	 dicts[6];
	char			*artist, *album, *title, *track, *songinfo;
	char			*cmd;

	artist = reencode_quote_(mdata_get_artist(md));
	album = reencode_quote_(mdata_get_album(md));
	title = reencode_quote_(mdata_get_title(md));
	track = util_shellquote(filename);
	songinfo = reencode_songinfo_(md, uses_title);

	memset(dicts, 0, sizeof(dicts));
	dicts[0].from = PLACEHOLDER_ARTIST;
	dicts[0].to = artist;
	dicts[1].from = PLACEHOLDER_ALBUM;
	dicts[1].to = album;
	dicts[2].from = PLACEHOLDER_TITLE;
	dicts[2].to = title;
	dicts[3].from = PLACEHOLDER_TRACK;
	dicts[3].to = track;
	dicts[4].from = PLACEHOLDER_METADATA;
	dicts[4].to = songinfo;
	cmd = util_expand_words(program, dicts);

	xfree(artist);
	xfree(album);
	xfree(title);
	xfree(track);
	xfree(songinfo);

	return (cmd);
}

static char *
reencode_limit_(char *cmd, const char *filename)
{
	if (REENCODE_CMD_SIZE_MAX > strlen(cmd))
		return (cmd);
	log_error("cannot reencode: %s: command longer than %lu bytes",
	    filename, REENCODE_CMD_SIZE_MAX - 1);
	xfree(cmd);

	return (NULL);
}

char *
reencode_build_decoder(const char *extension, const char *filename,
    cfg_stream_t cfg_stream, mdata_t md)
{
	const cfg_encoder_t	encoder = reencode_encoder_(cfg_stream);
	const cfg_decoder_t	decoder = reencode_decoder_(encoder,
				    extension);

	if (NULL == decoder) {
		log_error("cannot decode: %s: unsupported file extension %s",
		    filename, extension);
		return (NULL);
	}

	return (reencode_limit_(reencode_expand_(
	    cfg_decoder_get_program(decoder), filename, md,
	    reencode_uses_title_(encoder, decoder)), filename));
}

char *
reencode_build_encoder(const char *extension, const char *filename,
    cfg_stream_t cfg_stream, mdata_t md)
{
	const cfg_encoder_t	encoder = reencode_encoder_(cfg_stream);
	const cfg_decoder_t	decoder = reencode_decoder_(encoder,
				    extension);

	if (cfg_encoder_reads_files(encoder) &&
	    !cfg_encoder_extsupport(encoder, extension)) {
		log_error("cannot encode: %s: unsupported file extension %s",
		    filename, extension);
		return (NULL);
	}

	return (reencode_limit_(reencode_expand_(
	    cfg_encoder_get_program(encoder), filename, md,
	    reencode_uses_title_(encoder, decoder)), filename));
}

char *
reencode_build_cmd(const char *extension, const char *filename,
    cfg_stream_t cfg_stream, mdata_t md)
{
	char	*decoder, *encoder, *cmd = NULL;
	size_t	 size;

	if (cfg_encoder_reads_files(reencode_encoder_(cfg_stream)))
		return (reencode_build_encoder(extension, filename,
		    cfg_stream, md));

	decoder = reencode_build_decoder(extension, filename, cfg_stream, md);
	if (NULL == decoder)
		return (NULL);
	encoder = reencode_build_encoder(extension, filename, cfg_stream, md);
	if (NULL != encoder) {
		size = strlen(decoder) + strlen(" | ") + strlen(encoder) + 1;
		cmd = xmalloc(size);
		(void)snprintf(cmd, size, "%s | %s", decoder, encoder);
		cmd = reencode_limit_(cmd, filename);
	}
	xfree(decoder);
	xfree(encoder);

	return (cmd);
}
