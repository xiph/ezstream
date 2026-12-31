/*
 * Copyright (C) 2007 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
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

#include <string.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "reencode.h"
#include "util.h"
#include "xalloc.h"

/* The smallest Linux limit for a single exec argument, NUL included. */
#define REENCODE_CMD_SIZE_MAX	(128UL * 1024UL)

static int	reencode_has_title_(const char *);
static char *	reencode_quote_(const char *);
static char *	reencode_songinfo_(mdata_t, int);
static char *	reencode_expand_(const char *, const char *, mdata_t, int);
static char *	reencode_limit_(char *, const char *);
static cfg_decoder_t
		reencode_find_decoder_(const char *);

static int
reencode_has_title_(const char *program)
{
	return (NULL != strstr(program, PLACEHOLDER_TITLE));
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
	track = util_shellquote(NULL != filename ? filename : "");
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
	    NULL != filename ? filename : "standard input",
	    REENCODE_CMD_SIZE_MAX - 1);
	xfree(cmd);

	return (NULL);
}

static cfg_decoder_t
reencode_find_decoder_(const char *extension)
{
	cfg_decoder_list_t	decoders = cfg_get_decoders();

	return (NULL != extension ?
	    cfg_decoder_list_findext(decoders, extension) :
	    cfg_decoder_list_findstdin(decoders));
}

/*
 * Without an extension and a file name, this is about a live input. An encoder
 * that is NULL doesn't count.
 */
char *
reencode_build_decoder(const char *extension, const char *filename,
    const cfg_encoder_t *encoders, size_t num, mdata_t md)
{
	const cfg_decoder_t	decoder = reencode_find_decoder_(extension);
	const char		*program;
	size_t			 i;
	int			 uses_title;

	if (NULL == decoder) {
		log_error("cannot decode: %s: unsupported file extension %s",
		    filename, extension);
		return (NULL);
	}
	program = cfg_decoder_get_program(decoder);
	uses_title = reencode_has_title_(program);
	for (i = 0; i < num && !uses_title; i++)
		uses_title = NULL != encoders[i] &&
		    reencode_has_title_(cfg_encoder_get_program(encoders[i]));

	return (reencode_limit_(reencode_expand_(program, filename, md,
	    uses_title), filename));
}

char *
reencode_build_encoder(const char *extension, const char *filename,
    cfg_encoder_t encoder, mdata_t md)
{
	const int		 reads_files = cfg_encoder_reads_files(encoder);
	const char		*program = cfg_encoder_get_program(encoder);
	const cfg_decoder_t	 decoder = reads_files ? NULL :
				    reencode_find_decoder_(extension);

	if (reads_files && !cfg_encoder_extsupport(encoder, extension)) {
		log_error("cannot encode: %s: unsupported file extension %s",
		    filename, extension);
		return (NULL);
	}

	return (reencode_limit_(reencode_expand_(program, filename, md,
	    reencode_has_title_(program) || (NULL != decoder &&
	    reencode_has_title_(cfg_decoder_get_program(decoder)))),
	    filename));
}
