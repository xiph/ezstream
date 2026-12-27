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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "attributes.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include "log.h"
#include "log_private.h"

#ifndef EZ_TEST_HOOKS
static const
#endif
struct log_libc	 log_libc = {
	vsyslog,
	calloc
};

static unsigned int	log_verbosity_;

static size_t	log_control_(const char *);
static char *	log_escape_(const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 1, 0);
static void	log_send_(int, const char *, ...)
    ATTRIBUTE_FORMAT(printf, 2, 3);
static int	log_(enum log_levels, const char *, ...)
    ATTRIBUTE_NONNULL(2)
    ATTRIBUTE_FORMAT(printf, 2, 3);
static int	vlog_(enum log_levels, const char *, va_list)
    ATTRIBUTE_NONNULL(2)
    ATTRIBUTE_FORMAT(printf, 2, 0);

/*
 * How many bytes a control character has that begins there, or 0. The locale
 * can't tell, because terminals use UTF-8 in the C locale, too.
 */
static size_t
log_control_(const char *text)
{
	const unsigned char	c = (unsigned char)text[0];

	if (0x20 > c || 0x7f == c)
		return (1);
	if (0xc2 == c && 0x80 == (0xe0 & (unsigned char)text[1]))
		return (2);

	return (0);
}

/* NULL if there is nothing to escape. */
static char *
log_escape_(const char *fmt, va_list ap)
{
	va_list 	 ap2;
	char		*text, *in, *out;
	size_t		 size, left = 0;
	int		 len;

	va_copy(ap2, ap);
	len = vsnprintf(NULL, 0, fmt, ap2);
	va_end(ap2);
	if (0 > len)
		return (NULL);
	size = (size_t)len + 1;
	text = log_libc.calloc(size, 5);
	if (NULL == text) {
		/* xcalloc() would log this, and end up here again. */
		log_send_(LOG_ALERT, "out of memory");
		exit(1);
	}

	/* A byte becomes four at most, so what is written never gets there. */
	in = &text[4 * size];
	(void)vsnprintf(in, size, fmt, ap);
	for (out = text; '\0' != *in; in++) {
		if (0 == left)
			left = log_control_(in);
		if (0 == left)
			*out++ = *in;
		else {
			out += snprintf(out, 5, "\\%03o", (unsigned char)*in);
			left--;
		}
	}
	*out = '\0';
	if (len < out - text)
		return (text);
	free(text);

	return (NULL);
}

static void
log_send_(int priority, const char *fmt, ...)
{
	va_list	ap;

	va_start(ap, fmt);
	log_libc.vsyslog(priority, fmt, ap);
	va_end(ap);
}

static int
log_(enum log_levels lvl, const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(lvl, fmt, ap);
	va_end(ap);

	return (ret);
}

static int
vlog_(enum log_levels lvl, const char *fmt, va_list ap)
{
	va_list ap2;
	char	*text;
	int	p;

	switch (lvl) {
	case ALERT:
		p = LOG_ALERT;
		break;
	case ERROR:
		p = LOG_ERR;
		break;
	case WARNING:
		p = LOG_WARNING;
		break;
	case NOTICE:
		if (log_verbosity_ < 1)
			return (0);
		p = LOG_NOTICE;
		break;
	case INFO:
		if (log_verbosity_ < 2)
			return (0);
		p = LOG_INFO;
		break;
	case DEBUG:
	default:
		if (log_verbosity_ < 3)
			return (0);
		p = LOG_DEBUG;
		break;
	};

	va_copy(ap2, ap);
	text = log_escape_(fmt, ap2);
	va_end(ap2);
	if (NULL != text)
		log_send_(p, "%s", text);
	else
		log_libc.vsyslog(p, fmt, ap);
	free(text);

	return (1);
}

int
log_init(const char *program_name)
{
	openlog(program_name,
	    LOG_PID|LOG_CONS|LOG_NDELAY|LOG_PERROR,
	    LOG_USER);
	return (0);
}

void
log_exit(void)
{
	closelog();
}

void
log_set_verbosity(unsigned int verbosity)
{
	log_verbosity_ = verbosity;
}

int
log_syserr(enum log_levels lvl, int error, const char *pfx)
{
	char	errbuf[1024];
	int	ret;

	if (!error)
		return (0);
	(void)snprintf(errbuf, sizeof(errbuf), "%s", strerror(error));
	ret = log_(lvl, "%s%s%s",
	    pfx ? pfx : "",
	    pfx ? ": " : "",
	    errbuf);

	return (ret);
}

int
log_alert(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(ALERT, fmt, ap);
	va_end(ap);

	return (ret);
}

int
log_error(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(ERROR, fmt, ap);
	va_end(ap);

	return (ret);
}

int
log_warning(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(WARNING, fmt, ap);
	va_end(ap);

	return (ret);
}

int
log_notice(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(NOTICE, fmt, ap);
	va_end(ap);

	return (ret);
}

int
log_info(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(INFO, fmt, ap);
	va_end(ap);

	return (ret);
}

int
log_debug(const char *fmt, ...)
{
	va_list ap;
	int	ret;

	va_start(ap, fmt);
	ret = vlog_(DEBUG, fmt, ap);
	va_end(ap);

	return (ret);
}
