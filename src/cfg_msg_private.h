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

#ifndef EZ_CFG_MSG_PRIVATE_H
#define EZ_CFG_MSG_PRIVATE_H

#include <sys/types.h>

#include <stdint.h>

struct imsgbuf;

enum cfg_msg_type {
	CFG_MSG_PART,
	CFG_MSG_DECODER,
	CFG_MSG_ENCODER,
	CFG_MSG_INTAKE,
	CFG_MSG_SERVER,
	CFG_MSG_STREAM,
	CFG_MSG_METADATA,
	CFG_MSG_PROGRAM,
	CFG_MSG_VALUE,
	CFG_MSG_EXT,
	CFG_MSG_PASSWORD,
	CFG_MSG_DONE
};

struct cfg_msg_imsg {
	int	(*imsg_compose)(struct imsgbuf *, uint32_t, uint32_t, pid_t,
		    int, const void *, size_t);
};

struct cfg_msg_libc {
	int	(*pipe)(int [2]);
	ssize_t (*read)(int, void *, size_t);
	ssize_t (*write)(int, const void *, size_t);
};

#ifdef EZ_TEST_HOOKS
extern struct cfg_msg_imsg	cfg_msg_imsg;
extern struct cfg_msg_libc	cfg_msg_libc;
#endif

#endif /* EZ_CFG_MSG_PRIVATE_H */
