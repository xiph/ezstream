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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/stat.h>

#include <errno.h>
#include <imsg.h>
#include <string.h>

#include "child.h"
#include "log.h"
#include "mdata.h"
#include "process.h"
#include "streamer.h"
#include "tags.h"
#include "xalloc.h"

#define TAGS_OPTION	"-T"
#define TAGS_NUM_ARGS	3

static int	tags_send_(struct imsgbuf *, mdata_t);

static int
tags_send_(struct imsgbuf *channel, mdata_t tags)
{
	char	*data = NULL;
	size_t	 len = 0;

	if (NULL != tags)
		data = mdata_pack(tags, &len);
	if (STREAMER_MSG_MAX >= len)
		child_send(channel, TAGS_ANSWER, 0, -1, data, len);
	xfree(data);

	return (STREAMER_MSG_MAX >= len ? 0 : -1);
}

int
tags_start(const char *path, const char *filename, pid_t *pid)
{
	char			 title[] = "ezstream: tags";
	char			 option[] = TAGS_OPTION;
	char			*name = xstrdup(filename);
	char			*const argv[] = { title, option, name, NULL };
	struct process_child	 child;
	int			 ret, error;

	ret = process_start_child(&child, path, argv, PROCESS_NO_INPUT);
	error = errno;
	if (0 == ret)
		process_log_start("tags", child.pid, path, argv);
	xfree(name);
	errno = error;
	if (0 > ret)
		return (-1);
	*pid = child.pid;

	return (child.channel);
}

int
tags_receive(struct imsgbuf *channel, mdata_t *tags)
{
	struct imsg	msg;
	struct ibuf	data;
	int		ret;

	*tags = NULL;
	if (1 != imsgbuf_read(channel))
		return (-1);
	ret = imsgbuf_get(channel, &msg);
	if (1 != ret)
		return (ret);

	if (TAGS_ANSWER != imsg_get_type(&msg))
		ret = -1;
	else if (0 == imsg_get_ibuf(&msg, &data)) {
		*tags = mdata_unpack(ibuf_data(&data), ibuf_size(&data));
		ret = NULL != *tags ? 1 : -1;
	}
	imsg_free(&msg);

	return (ret);
}

int
tags_is_requested(int argc, char *argv[])
{
	return (TAGS_NUM_ARGS == argc && 0 == strcmp(argv[1], TAGS_OPTION));
}

int
tags_run(char *argv[])
{
	struct imsgbuf	channel;
	struct stat	st;
	mdata_t 	tags;
	int		ret;

	if (0 > fstat(PROCESS_PARENT_CHANNEL, &st) || !S_ISSOCK(st.st_mode)) {
		log_error("%s: only ezstream itself uses this option",
		    argv[1]);
		return (1);
	}
	child_open(&channel, PROCESS_PARENT_CHANNEL);
	(void)imsgbuf_set_maxsize(&channel, STREAMER_MSG_MAX);

	tags = mdata_read_tags(argv[2]);
	ret = tags_send_(&channel, tags);
	mdata_destroy(&tags);
	imsgbuf_clear(&channel);

	return (0 > ret ? 1 : 0);
}
