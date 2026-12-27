/*
 *  ezstream - source client for Icecast with external en-/decoder support
 *  Copyright (C) 2026        Moritz Grimm <mgrimm@mrsserver.net>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2 as
 *  published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifndef EZ_UTIL_PRIVATE_H
#define EZ_UTIL_PRIVATE_H

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <sys/types.h>
#include <sys/stat.h>

#ifdef HAVE_ICONV
# include <iconv.h>
#endif
#include <langinfo.h>
#include <stdio.h>

#include "attributes.h"

/*
 * Hooks to allow unit tests to fail:
 */
struct util_libc {
	int	(*ftruncate)(int, off_t);
	int	(*fprintf)(FILE *, const char *, ...)
		    ATTRIBUTE_FORMAT(printf, 2, 3);
	int	(*fflush)(FILE *);
	int	(*atexit)(void (*)(void));
	int	(*stat)(const char *, struct stat *);
	int	(*pclose)(FILE *);
	FILE *	(*popen)(const char *, const char *);
	char *	(*nl_langinfo)(nl_item);
	int	(*open)(const char *, int, ...);
#ifdef HAVE_ICONV
	size_t	(*iconv)(iconv_t, ICONV_CONST char **, size_t *, char **,
		    size_t *);
#endif
};

#ifdef EZ_TEST_HOOKS
extern struct util_libc  util_libc;
#endif

#endif /* EZ_UTIL_PRIVATE_H */
