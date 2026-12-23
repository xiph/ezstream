/*
 * Copyright (C) 2017 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <taglib/tag_c.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "mdata_private.h"
#include "streamer.h"
#include "util.h"
#include "xalloc.h"

#define MDATA_NUM_PACKED	6

struct mdata {
	char	*filename;
	char	*name;
	char	*artist;
	char	*album;
	char	*title;
	char	*songinfo;
	int	 length;
	int	 normalize_strings;
};

#ifndef EZ_TEST_HOOKS
static const
#endif
struct mdata_programs	 mdata_programs = {
	streamer_metadata,
	streamer_query_end
};

static const char *const	 mdata_args[] = {
	" artist", " album", " title", ""
};

static void	mdata_clear_(struct mdata *);
static char *	mdata_name_from_path_(const char *);
static char *	mdata_get_name_from_filename_(const char *);
static void	mdata_generate_songinfo_(struct mdata *);
static void	mdata_normalize_string_(char **);
static void	mdata_normalize_strings_(struct mdata *);
static char *	mdata_run_(const char *, enum mdata_request);

static void
mdata_clear_(struct mdata *md)
{
	int	normalize_strings;

	normalize_strings = md->normalize_strings;
	xfree(md->filename);
	xfree(md->name);
	xfree(md->artist);
	xfree(md->album);
	xfree(md->title);
	xfree(md->songinfo);
	memset(md, 0, sizeof(*md));
	md->length = -1;
	md->normalize_strings = normalize_strings;
}

static char *
mdata_name_from_path_(const char *path)
{
	const char	*base;
	char		*tmp, *ext, *name;

	if (NULL == path)
		return (xstrdup(""));

	base = strrchr(path, '/');
	tmp = xstrdup(base ? base + 1 : path);
	if (NULL != (ext = strrchr(tmp, '.')))
		*ext = '\0';
	name = util_char2utf8(tmp);
	xfree(tmp);

	return (name);
}

static char *
mdata_get_name_from_filename_(const char *filename)
{
	char	*name;

	name = mdata_name_from_path_(filename);
	if ('\0' == name[0]) {
		xfree(name);
		name = xstrdup("[unknown]");
	}

	return (name);
}

void
mdata_generate_songinfo_(struct mdata *md)
{
	char	 *str;
	size_t	  str_size;

	str_size = 0;
	if (md->artist)
		str_size += strlen(md->artist);
	if (md->title) {
		if (str_size)
			str_size += strlen(" - ");
		str_size += strlen(md->title);
	}
	if (md->album) {
		if (str_size)
			str_size += strlen(" - ");
		str_size += strlen(md->album);
	}
	if (!str_size)
		return;
	str_size++;
	str = xcalloc(str_size, sizeof(*str));

	if (md->artist)
		strlcpy(str, md->artist, str_size);
	if (md->title) {
		if (strlen(str))
			strlcat(str, " - ", str_size);
		strlcat(str, md->title, str_size);
	}
	if (md->album) {
		if (strlen(str))
			strlcat(str, " - ", str_size);
		strlcat(str, md->album, str_size);
	}

	md->songinfo = str;
}

static void
mdata_normalize_string_(char **s)
{
	char	*str, *cp, *tmpstr, *tp;
	int	 is_space;

	str = *s;
	if (NULL == str)
		return;

	tmpstr = xcalloc(strlen(str) + 1, sizeof(char));

	tp = tmpstr;
	is_space = 1;
	for (cp = str; *cp != '\0'; cp++) {
		if (*cp == ' ') {
			if (!is_space)
				*tp++ = ' ';
			is_space = 1;
		} else {
			*tp++ = *cp;
			is_space = 0;
		}
	}
	if (strlen(tmpstr) > 0 && tmpstr[strlen(tmpstr) - 1] == ' ')
		tmpstr[strlen(tmpstr) - 1] = '\0';

	xfree(str);
	*s = xreallocarray(tmpstr, strlen(tmpstr) + 1, sizeof(*tmpstr));
}

static void
mdata_normalize_strings_(struct mdata *md)
{
	mdata_normalize_string_(&md->artist);
	mdata_normalize_string_(&md->album);
	mdata_normalize_string_(&md->title);
	mdata_normalize_string_(&md->songinfo);
}

static char *
mdata_run_(const char *program, enum mdata_request request)
{
	char	 buf[BUFSIZ];
	FILE	*fp;

	fp = mdata_programs.start(program, request);
	if (NULL == fp)
		return (NULL);

	memset(buf, 0, sizeof(buf));
	if (NULL == fgets(buf, (int)sizeof(buf), fp) &&
	    ferror(fp)) {
		log_alert("%s: output read error: %s", program,
		    strerror(errno));
		(void)mdata_programs.end(fp, program);
		exit(1);
	}
	if (0 > mdata_programs.end(fp, program))
		return (NULL);

	if (strlen(buf) == sizeof(buf) - 1 && buf[sizeof(buf) - 2] != '\n')
		log_warning("metadata output truncated: %s%s", program,
		    mdata_args[request]);

	buf[strcspn(buf, "\n")] = '\0';
	buf[strcspn(buf, "\r")] = '\0';

	return (xstrdup(buf));
}

struct mdata *
mdata_create(void)
{
	struct mdata	*md;

	md = xcalloc(1UL, sizeof(*md));
	md->length = -1;

	return (md);
}

void
mdata_destroy(struct mdata **md_p)
{
	struct mdata	*md = *md_p;

	if (md)
		mdata_clear_(md);
	xfree(md);
	*md_p = NULL;
}

void
mdata_set_normalize_strings(struct mdata *md, int normalize_strings)
{
	md->normalize_strings = normalize_strings ? 1 : 0;
}

int
mdata_parse_file(struct mdata *md, const char *filename)
{
	TagLib_File			*tf;
	TagLib_Tag			*tt;
	const TagLib_AudioProperties	*ta;
	char				*str;

	if (0 > access(filename, R_OK)) {
		log_error("%s: %s", filename, strerror(errno));
		return (-1);
	}

	//taglib_set_string_management_enabled(0);
#ifdef HAVE_ICONV
	taglib_set_strings_unicode(1);
#else
	taglib_set_strings_unicode(0);
#endif /* HAVE_ICONV */

	mdata_clear_(md);
	md->filename = xstrdup(filename);
	md->name = mdata_get_name_from_filename_(filename);

	if ((tf = taglib_file_new(md->filename)) == NULL) {
		log_info("%s: unable to extract metadata",
		    md->filename);
		md->songinfo = xstrdup(md->name);
		return (0);
	}

	if ((tt = taglib_file_tag(tf)) == NULL) {
		taglib_file_free(tf);
		log_info("%s: unable to extract metadata",
		    md->filename);
		md->songinfo = xstrdup(md->name);
		return (0);
	}

	str = taglib_tag_artist(tt);
	if (0 < strlen(str))
		md->artist = xstrdup(str);
	str = taglib_tag_album(tt);
	if (0 < strlen(str))
		md->album = xstrdup(str);
	str = taglib_tag_title(tt);
	if (0 < strlen(str))
		md->title = xstrdup(str);

	taglib_tag_free_strings();

	ta = taglib_file_audioproperties(tf);
	assert(NULL != ta);
	md->length = taglib_audioproperties_length(ta);

	taglib_file_free(tf);

	if (md->normalize_strings)
		mdata_normalize_strings_(md);
	mdata_generate_songinfo_(md);

	return (0);
}

int
mdata_run_program(struct mdata *md, const char *program, const char *filename)
{
	char	*artist, *album, *title, *songinfo;

	artist = album = title = songinfo = NULL;
	if (NULL == (artist   = mdata_run_(program, MDATA_ARTIST)) ||
	    NULL == (album    = mdata_run_(program, MDATA_ALBUM)) ||
	    NULL == (title    = mdata_run_(program, MDATA_TITLE)) ||
	    NULL == (songinfo = mdata_run_(program, MDATA_SONGINFO)))
		goto error;

	mdata_clear_(md);
	if (filename)
		md->filename = xstrdup(filename);
	md->name = xstrdup("[unknown]");

	if (0 == strlen(artist))
		xfree(artist);
	else
		md->artist = artist;

	if (0 == strlen(album))
		xfree(album);
	else
		md->album = album;

	if (0 == strlen(title))
		xfree(title);
	else
		md->title = title;

	if (0 == strlen(songinfo))
		xfree(songinfo);
	else
		md->songinfo = songinfo;

	if (md->normalize_strings)
		mdata_normalize_strings_(md);

	return (0);

error:
	xfree(artist);
	xfree(album);
	xfree(title);
	xfree(songinfo);

	return (-1);
}

/* Returns NULL for a program that must not run. */
char *
mdata_build_cmd(const char *program, enum mdata_request request)
{
	char	*resolved, *quoted, *command;
	size_t	 size;

	resolved = util_trusted_program(program);
	if (NULL == resolved)
		return (NULL);
	quoted = util_shellquote_program(resolved);
	xfree(resolved);
	size = strlen(quoted) + strlen(mdata_args[request]) + 1;
	command = xmalloc(size);
	(void)snprintf(command, size, "%s%s", quoted, mdata_args[request]);
	xfree(quoted);

	return (command);
}

const char *
mdata_get_filename(struct mdata *md)
{
	return (md->filename);
}

const char *
mdata_get_name(struct mdata *md)
{
	return (md->name);
}

const char *
mdata_get_artist(struct mdata *md)
{
	return (md->artist);
}

const char *
mdata_get_album(struct mdata *md)
{
	return (md->album);
}

const char *
mdata_get_title(struct mdata *md)
{
	return (md->title);
}

const char *
mdata_get_songinfo(struct mdata *md)
{
	return (md->songinfo);
}

int
mdata_get_length(struct mdata *md)
{
	return (md->length);
}

/* For another process: the length, then each string if it is set. */
char *
mdata_pack(struct mdata *md, size_t *len)
{
	const char *const	 strings[MDATA_NUM_PACKED] = {
		md->filename, md->name, md->artist, md->album, md->title,
		md->songinfo
	};
	char			*data, *p;
	int			 i;

	*len = sizeof(md->length) + MDATA_NUM_PACKED;
	for (i = 0; i < MDATA_NUM_PACKED; i++)
		*len += NULL != strings[i] ? strlen(strings[i]) + 1 : 0;
	data = p = xcalloc(*len, sizeof(*data));
	memcpy(p, &md->length, sizeof(md->length));
	p += sizeof(md->length);
	for (i = 0; i < MDATA_NUM_PACKED; i++) {
		*p++ = NULL != strings[i];
		if (NULL != strings[i]) {
			memcpy(p, strings[i], strlen(strings[i]) + 1);
			p += strlen(strings[i]) + 1;
		}
	}

	return (data);
}

/* Returns NULL for anything else than mdata_pack() has made. */
struct mdata *
mdata_unpack(const char *data, size_t len)
{
	const char	*end = data + len, *terminator;
	struct mdata	*md = mdata_create();
	char		**strings[MDATA_NUM_PACKED];
	int		 i;

	strings[0] = &md->filename;
	strings[1] = &md->name;
	strings[2] = &md->artist;
	strings[3] = &md->album;
	strings[4] = &md->title;
	strings[5] = &md->songinfo;
	if (sizeof(md->length) > len)
		goto invalid;
	memcpy(&md->length, data, sizeof(md->length));
	data += sizeof(md->length);
	for (i = 0; i < MDATA_NUM_PACKED; i++) {
		if (data == end || 1 < (unsigned char)*data)
			goto invalid;
		if ('\0' == *data++)
			continue;
		terminator = memchr(data, '\0', (size_t)(end - data));
		if (NULL == terminator)
			goto invalid;
		*strings[i] = xstrdup(data);
		data = terminator + 1;
	}
	if (data == end)
		return (md);

invalid:
	mdata_destroy(&md);

	return (NULL);
}

char *
mdata_format(struct mdata *md, const char *format)
{
	struct util_dict	 dicts[7];
	char			*track, *name;
	char			*str;

	track = util_char2utf8(mdata_get_filename(md));
	name = mdata_name_from_path_(mdata_get_filename(md));
	memset(dicts, 0, sizeof(dicts));
	dicts[0].from = PLACEHOLDER_ARTIST;
	dicts[0].to = mdata_get_artist(md) ? mdata_get_artist(md) : "";
	dicts[1].from = PLACEHOLDER_ALBUM;
	dicts[1].to = mdata_get_album(md) ? mdata_get_album(md) : "";
	dicts[2].from = PLACEHOLDER_TITLE;
	dicts[2].to = mdata_get_title(md) ? mdata_get_title(md) : "";
	dicts[3].from = PLACEHOLDER_TRACK;
	dicts[3].to = track;
	dicts[4].from = PLACEHOLDER_STRING;
	dicts[4].to = mdata_get_songinfo(md) ? mdata_get_songinfo(md) : "";
	dicts[5].from = PLACEHOLDER_NAME;
	dicts[5].to = name;

	str = util_expand_words(format, dicts);
	xfree(track);
	xfree(name);

	return (str);
}
