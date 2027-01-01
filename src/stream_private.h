/*
 * Copyright (C) 2026 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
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

#ifndef EZ_STREAM_PRIVATE_H
#define EZ_STREAM_PRIVATE_H

#include <shout/shout.h>

struct stream_libshout {
	int	(*shout_open)(shout_t *);
	int	(*shout_close)(shout_t *);
	int	(*shout_set_metadata)(shout_t *, shout_metadata_t *);
	int	(*shout_send)(shout_t *, const unsigned char *, size_t);
	int	(*shout_delay)(shout_t *);
	int	(*shout_get_errno)(shout_t *);
};

#ifdef EZ_TEST_HOOKS
extern struct stream_libshout	stream_libshout;
#endif

#endif /* EZ_STREAM_PRIVATE_H */
