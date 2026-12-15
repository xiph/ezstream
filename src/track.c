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

#include <ctype.h>
#include <string.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "track.h"
#include "xalloc.h"

char *
track_ext(const char *filename)
{
	const char	*name, *dot;
	char		*extension;
	unsigned char	*p;

	name = strrchr(filename, '/');
	if (NULL == name)
		name = filename;
	dot = strrchr(name, '.');
	if (NULL == dot) {
		log_error("%s: cannot determine file type", filename);
		return (NULL);
	}

	extension = xstrdup(dot);
	for (p = (unsigned char *)extension; *p != '\0'; p++)
		*p = (unsigned char)tolower(*p);

	return (extension);
}

mdata_t
track_mdata(const char *filename)
{
	mdata_t	md;

	md = mdata_create();
	mdata_set_normalize_strings(md,
	    cfg_get_metadata_normalize_strings());
	if (cfg_get_metadata_program()) {
		if (0 > mdata_run_program(md, cfg_get_metadata_program(),
			filename))
			mdata_destroy(&md);
	} else {
		if (0 > mdata_parse_file(md, filename))
			mdata_destroy(&md);
	}

	return (md);
}
