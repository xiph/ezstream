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

#ifndef EZ_CONFINE_H
#define EZ_CONFINE_H

#include <sys/types.h>

#include "cfg_server.h"

/*
 * These functions return -1 if the process must exit. That can't happen on
 * Linux, where a failure is only logged.
 *
 * Control and the worker aren't confined on Linux, because the programs that
 * they start would inherit the restrictions.
 */
int	confine_control(const char *, const char *);
int	confine_worker(const char *, const char *);
int	confine_watcher(void);
int	confine_parser(void);
int	confine_tags(const char *);
int	confine_programme(const char *);
int	confine_stream(const char *, cfg_server_t);

void	confine_describe(char *, size_t);

#endif /* EZ_CONFINE_H */
