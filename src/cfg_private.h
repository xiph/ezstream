/*
 * Copyright (C) 2015 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#ifndef EZ_CFG_PRIVATE_H
#define EZ_CFG_PRIVATE_H

#include "cfg.h"

#include <sys/queue.h>

#include <limits.h>
#include <netdb.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define UCREDS_SIZE	256
#define CSUITE_SIZE	2048

struct cfg_program {
	char			 name[PATH_MAX];
	enum cfg_config_type	 config_type;
	char			 config_file[PATH_MAX];
	char			 pid_file[PATH_MAX];
	int			 quiet_stderr;
	int			 rtstatus_output;
	unsigned int		 verbosity;
};

struct cfg {
	cfg_decoder_list_t		 decoders;
	cfg_encoder_list_t		 encoders;
	cfg_intake_list_t		 intakes;
	cfg_server_list_t		 servers;
	cfg_stream_list_t		 streams;
	struct metadata {
		char			 program[PATH_MAX];
		char			*format_str;
		int			 refresh_interval;
		int			 normalize_strings;
		int			 no_updates;
	} metadata;
};

enum cfg_field_type {
	CFG_FIELD_NUMBER,
	CFG_FIELD_ARRAY,
	CFG_FIELD_STRING
};

struct cfg_field {
	enum cfg_field_type	type;
	size_t			offset;
	size_t			size;
};

struct cfg_fields {
	const struct cfg_field	*field;
	size_t			 num;
};

#define CFG_FIELD(t, s, m)	\
	{ (t), offsetof(struct s, m), sizeof(((struct s *)0)->m) }
#define CFG_FIELDS(f)	{ (f), sizeof((f)) / sizeof((f)[0]) }

extern const struct cfg_fields	cfg_decoder_fields;
extern const struct cfg_fields	cfg_encoder_fields;
extern const struct cfg_fields	cfg_intake_fields;
extern const struct cfg_fields	cfg_metadata_fields;
extern const struct cfg_fields	cfg_program_fields;
extern const struct cfg_fields	cfg_server_fields;
extern const struct cfg_fields	cfg_stream_fields;

struct metadata *
	cfg_metadata(void);
struct cfg_program *
	cfg_program_settings(void);

#define SET_STRLCPY(t, s, e)	do {		\
	if (!(s) || !(s)[0]) {			\
		if ((e))			\
			*(e) = "empty"; 	\
		return (-1);			\
	}					\
	if (sizeof((t)) <=			\
	    strlcpy((t), (s), sizeof((t)))) {	\
		if ((e))			\
			*(e) = "too long";	\
		return (-1);			\
	}					\
} while (0)

#define SET_XSTRDUP(t, s, e)	do {		\
	if (!(s) || !(s)[0]) {			\
		if ((e))			\
			*(e) = "empty"; 	\
		return (-1);			\
	}					\
	xfree((t));				\
	(t) = xstrdup((s));			\
} while (0)

#define SET_BOOLEAN(t, s, e)	do {			\
	int	val;					\
	if (!(s) || !(s)[0]) {				\
		if ((e))				\
			*(e) = "empty"; 		\
		return (-1);				\
	}						\
	if (0 == strcasecmp((s), "true") ||		\
	    0 == strcasecmp((s), "yes") ||		\
	    0 == strcasecmp((s), "1")) {		\
		val = 1;				\
	} else if (0 == strcasecmp((s), "false") ||	\
	    0 == strcasecmp((s), "no") ||		\
	    0 == strcasecmp((s), "0")) {		\
		val = 0;				\
	} else {					\
		if ((e))				\
			*(e) = "invalid";		\
		return (-1);				\
	}						\
	(t) = val;					\
} while (0)

#define SET_UINTNUM(t, s, e)	do {			\
	const char	*errstr;			\
	unsigned int	 num;				\
							\
	if (!(s) || !(s)[0]) {				\
		if ((e))				\
			*(e) = "empty"; 		\
		return (-1);				\
	}						\
							\
	num = (unsigned int)strtonum((s), 0, UINT_MAX, &errstr); \
	if (errstr) {					\
		if ((e))				\
			*(e) = errstr;			\
		return (-1);				\
	}						\
	(t) = num;					\
} while (0)

#define SET_INTNUM(t, s, e)	do {			\
	const char	*errstr;			\
	int		 num;				\
							\
	if (!(s) || !(s)[0]) {				\
		if ((e))				\
			*(e) = "empty"; 		\
		return (-1);				\
	}						\
							\
	num = (int)strtonum((s), INT_MIN, INT_MAX, &errstr); \
	if (errstr) {					\
		if ((e))				\
			*(e) = errstr;			\
		return (-1);				\
	}						\
	(t) = num;					\
} while (0)

#define CHECKPH_OVERLAP(s)	do {					\
	if (cfg_placeholders_overlap((s))) {				\
		if (errstrp)						\
			*errstrp = "overlapping placeholders";		\
		return (-1);						\
	}								\
} while (0)

#define CHECKPH_PROHIBITED(s, p)	do {				\
	if (NULL != strstr((s), (p))) { 				\
		if (errstrp)						\
			*errstrp = "prohibited placeholder " p; 	\
		return (-1);						\
	}								\
} while (0)

#define CHECKPH_REQUIRED(s, p)	do {				\
	if (NULL == strstr((s), (p))) { 				\
		if (errstrp)						\
			*errstrp = "missing placeholder " p;		\
		return (-1);						\
	}								\
} while (0)

int	cfg_placeholders_overlap(const char *);

#endif /* EZ_CFG_PRIVATE_H */
