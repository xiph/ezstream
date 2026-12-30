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

#ifndef EZ_CONFINE_PRIVATE_H
#define EZ_CONFINE_PRIVATE_H

#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
struct confine_libc {
	int	(*pledge)(const char *, const char *);
	int	(*unveil)(const char *, const char *);
};

# ifdef EZ_TEST_HOOKS
extern struct confine_libc	confine_libc;
# endif
#endif /* HAVE_PLEDGE && HAVE_UNVEIL */

#endif /* EZ_CONFINE_PRIVATE_H */
