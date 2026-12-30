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
 * Takes from the calling process what it doesn't need, as far as the system
 * can. Returns -1 if it failed and the process must end, which has been
 * logged. On Linux, it never must, and confine_parser() logs what failed for
 * all processes, confine_stream() what failed only for this stream.
 *
 * Control and the worker need the path of ezstream itself, control also its
 * pidfile or NULL. They keep everything on Linux, where programs would inherit
 * what is refused. The worker and the programme can't read the configuration
 * on OpenBSD.
 */
int	confine_control(const char *, const char *);
int	confine_worker(const char *, const char *);
int	confine_watcher(void);
int	confine_parser(void);
int	confine_tags(const char *);
int	confine_programme(const char *);
int	confine_stream(const char *, cfg_server_t);

/* What the system has for that, for users. Takes nothing away. */
void	confine_describe(char *, size_t);

#endif /* EZ_CONFINE_H */
