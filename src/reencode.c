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

char *
reencode_build_cmd(const char *extension, const char *filename,
    cfg_stream_t cfg_stream, mdata_t md)
{
	cfg_decoder_t		 decoder = NULL;
	cfg_encoder_t		 encoder;
	char			*artist, *album, *title, *songinfo, *tmp;
	char			*filename_quoted;
	char			*custom_songinfo;
	struct util_dict	 dicts[6];
	char			*enc_str;
	char			*cmd_str;
	size_t			 cmd_str_size;

	encoder = cfg_encoder_list_find(cfg_get_encoders(),
	    cfg_stream_get_encoder(cfg_stream));
	if (cfg_encoder_reads_files(encoder)) {
		if (!cfg_encoder_extsupport(encoder, extension)) {
			log_error("cannot encode: %s: unsupported file extension %s",
			    filename, extension);
			return (NULL);
		}
	} else {
		decoder = cfg_decoder_list_findext(cfg_get_decoders(),
		    extension);
		if (!decoder) {
			log_error("cannot decode: %s: unsupported file extension %s",
			    filename, extension);
			return (NULL);
		}
	}

	tmp = util_utf82char(mdata_get_artist(md));
	artist = util_shellquote(tmp);
	xfree(tmp);

	tmp = util_utf82char(mdata_get_album(md));
	album = util_shellquote(tmp);
	xfree(tmp);

	tmp = util_utf82char(mdata_get_title(md));
	title = util_shellquote(tmp);
	xfree(tmp);

	tmp = util_utf82char(mdata_get_songinfo(md));
	songinfo = util_shellquote(tmp);
	xfree(tmp);

	filename_quoted = util_shellquote(filename);

	/*
	 * if (prog && format)
	 *    metatoformat
	 * else
	 *   if (!prog && title)
	 *     emptymeta
	 *   else
	 *     replacemeta
	 */
	if (cfg_get_metadata_program() &&
	    cfg_get_metadata_format_str()) {
		char	*formatted;
		char	*unquoted;

		formatted = mdata_format(md, cfg_get_metadata_format_str());
		unquoted = util_utf82char(formatted);
		xfree(formatted);
		custom_songinfo = util_shellquote(unquoted);
		xfree(unquoted);
	} else {
		if (!cfg_get_metadata_program() && decoder &&
		    strstr(cfg_decoder_get_program(decoder),
			PLACEHOLDER_TITLE) != NULL) {
			custom_songinfo = util_shellquote("");
		} else {
			custom_songinfo = xstrdup(songinfo);
		}
	}
	xfree(songinfo);

	memset(dicts, 0, sizeof(dicts));
	dicts[0].from = PLACEHOLDER_ARTIST;
	dicts[0].to = artist;
	dicts[1].from = PLACEHOLDER_ALBUM;
	dicts[1].to = album;
	dicts[2].from = PLACEHOLDER_TITLE;
	dicts[2].to = title;
	dicts[3].from = PLACEHOLDER_TRACK;
	dicts[3].to = filename_quoted;
	dicts[4].from = PLACEHOLDER_METADATA;
	dicts[4].to = custom_songinfo;

	if (!cfg_get_metadata_program() &&
	    strstr(cfg_encoder_get_program(encoder),
		PLACEHOLDER_TITLE) != NULL) {
		xfree(custom_songinfo);
		dicts[4].to = custom_songinfo = util_shellquote("");
	}

	enc_str = util_expand_words(cfg_encoder_get_program(encoder), dicts);
	if (decoder) {
		char	*dec_str;

		dec_str = util_expand_words(cfg_decoder_get_program(decoder),
		    dicts);
		cmd_str_size = strlen(dec_str) + strlen(" | ") +
		    strlen(enc_str) + 1;
		cmd_str = xcalloc(cmd_str_size, sizeof(char));
		snprintf(cmd_str, cmd_str_size, "%s | %s", dec_str, enc_str);
		xfree(enc_str);
		xfree(dec_str);
	} else {
		cmd_str_size = strlen(enc_str) + 1;
		cmd_str = enc_str;
	}

	if (cmd_str_size > REENCODE_CMD_SIZE_MAX) {
		log_error("cannot reencode: %s: command longer than %lu bytes",
		    filename, REENCODE_CMD_SIZE_MAX - 1);
		xfree(cmd_str);
		cmd_str = NULL;
	}

	xfree(artist);
	xfree(album);
	xfree(title);
	xfree(filename_quoted);
	xfree(custom_songinfo);

	return (cmd_str);
}
