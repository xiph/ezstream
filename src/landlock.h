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

#ifndef EZ_LANDLOCK_H
#define EZ_LANDLOCK_H

/* The kernel's Landlock ABI, 0 without Landlock, or -1 with errno */
int	landlock_find(void);

/*
 * Allows reading only these paths, or everything with NULL, because a rule for
 * "/" doesn't cover files from outside a container. The list of ports ends with
 * 0. Returns 1, 0 without Landlock, -1 with errno, or -2 if one of these paths
 * or ports caused the error.
 */
int	landlock_confine(const char *const [], const unsigned short [], int);

#endif /* EZ_LANDLOCK_H */
