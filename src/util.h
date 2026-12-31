/*
 *  ezstream - source client for Icecast with external en-/decoder support
 *  Copyright (C) 2003 - 2006 Ed Zaleski <oddsock@oddsock.org>
 *  Copyright (C) 2007 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#ifndef EZ_UTIL_H
#define EZ_UTIL_H

#include <sys/stat.h>

#include <stdio.h>

#ifndef UTIL_DEFAULT_PROGNAME
# define UTIL_DEFAULT_PROGNAME  "ezstream"
#endif /* !UTIL_DEFAULT_PROGNAME */

struct util_dict {
	const char	*from;
	const char	*to;
};

const char *
	util_get_progname(const char *);
int	util_open_std_fds(void);
int	util_open_null(void);
size_t	util_count_free_files(size_t);
int	util_check_poll(int);
int	util_write_pid_file(const char *);
void	util_unlink_pid_file(void);
void	util_remove_pid_file(void);
int	util_strrcmp(const char *, const char *);
int	util_strrcasecmp(const char *, const char *);
char *	util_char2utf8(const char *);
char *	util_utf82char(const char *);
char *	util_expand_words(const char *, struct util_dict[]);
char *	util_shellquote(const char *);
char *	util_shellquote_program(const char *);
char *	util_trusted_file(const char *, struct stat *);
char *	util_trusted_program(const char *);
int	util_check_status(const char *, int);

#endif /* EZ_UTIL_H */
