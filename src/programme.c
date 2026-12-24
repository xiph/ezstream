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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <string.h>
#include <strings.h>

#include "cfg.h"
#include "log.h"
#include "programme.h"
#include "xalloc.h"

struct programme {
	cfg_stream_t	*streams;
	size_t		 num;
};

static const char *
		programme_intake_(cfg_stream_t);
static cfg_server_t
		programme_server_(cfg_stream_t);
static int	programme_can_share_(cfg_stream_t);
static void	programme_find_first_(cfg_stream_t, void *);
static void	programme_add_(cfg_stream_t, void *);
static int	programme_is_same_target_(cfg_stream_t, cfg_stream_t);
static int	programme_check_targets_(const struct programme *);
static const char **
		programme_names_(const struct programme *);

static const char *
programme_intake_(cfg_stream_t s)
{
	const char	*name = cfg_stream_get_intake(s);

	return (NULL != name ? name : CFG_DEFAULT);
}

static cfg_server_t
programme_server_(cfg_stream_t s)
{
	const char	*name = cfg_stream_get_server(s);

	return (cfg_server_list_find(cfg_get_servers(),
	    NULL != name ? name : CFG_DEFAULT));
}

static int
programme_can_share_(cfg_stream_t s)
{
	const char		*name = cfg_stream_get_encoder(s);
	const cfg_intake_t	 intake = cfg_intake_list_find(
				     cfg_get_intakes(), programme_intake_(s));
	cfg_encoder_t		 encoder;

	if (NULL == name ||
	    (NULL != intake && cfg_intake_reads_stdin(intake)))
		return (0);
	encoder = cfg_encoder_list_find(cfg_get_encoders(), name);

	return (NULL == encoder || !cfg_encoder_reads_files(encoder));
}

static void
programme_find_first_(cfg_stream_t s, void *arg)
{
	cfg_stream_t	*first = arg;

	if (NULL == *first)
		*first = s;
}

static void
programme_add_(cfg_stream_t s, void *arg)
{
	struct programme	*p = arg;
	const cfg_stream_t	 first = p->streams[0];

	if (s == first)
		return;
	if (0 != strcasecmp(programme_intake_(s), programme_intake_(first)))
		log_warning("stream: %s: not started: stream %s has another "
		    "intake", cfg_stream_get_name(s),
		    cfg_stream_get_name(first));
	else if (!programme_can_share_(first) || !programme_can_share_(s))
		log_warning("stream: %s: not started: only streams that "
		    "reencode the output of a decoder can share an intake",
		    cfg_stream_get_name(s));
	else
		p->streams[p->num++] = s;
}

static int
programme_is_same_target_(cfg_stream_t a, cfg_stream_t b)
{
	const char		*const mount_a = cfg_stream_get_mountpoint(a);
	const char		*const mount_b = cfg_stream_get_mountpoint(b);
	const cfg_server_t	 server_a = programme_server_(a);
	const cfg_server_t	 server_b = programme_server_(b);

	if (NULL == mount_a || NULL == mount_b ||
	    NULL == server_a || NULL == server_b)
		return (0);

	return (0 == strcmp(mount_a, mount_b) &&
	    0 == strcasecmp(cfg_server_get_hostname(server_a),
	    cfg_server_get_hostname(server_b)) &&
	    cfg_server_get_port(server_a) == cfg_server_get_port(server_b));
}

static int
programme_check_targets_(const struct programme *p)
{
	size_t	i, j;

	for (i = 1; i < p->num; i++) {
		for (j = 0; j < i; j++) {
			if (!programme_is_same_target_(p->streams[i],
			    p->streams[j]))
				continue;
			log_error("stream: %s: mountpoint: %s is already "
			    "used by stream %s on the same server",
			    cfg_stream_get_name(p->streams[i]),
			    cfg_stream_get_mountpoint(p->streams[i]),
			    cfg_stream_get_name(p->streams[j]));
			return (-1);
		}
	}

	return (0);
}

static const char **
programme_names_(const struct programme *p)
{
	const char	**names = xcalloc(p->num, sizeof(*names));
	size_t		  i;

	for (i = 0; i < p->num; i++)
		names[i] = NULL != p->streams[i] ?
		    cfg_stream_get_name(p->streams[i]) : CFG_DEFAULT;

	return (names);
}

const char **
programme_find_streams(size_t *num)
{
	const cfg_stream_list_t	  list = cfg_get_streams();
	const char		**names = NULL;
	struct programme	  p;

	p.streams = xcalloc(cfg_stream_list_nentries(list) + 1UL,
	    sizeof(*p.streams));
	p.streams[0] = cfg_stream_list_find(list, CFG_DEFAULT);
	p.num = 1;
	if (NULL == p.streams[0])
		cfg_stream_list_foreach(list, programme_find_first_,
		    &p.streams[0]);
	cfg_stream_list_foreach(list, programme_add_, &p);
	if (0 == programme_check_targets_(&p)) {
		names = programme_names_(&p);
		*num = p.num;
	}
	xfree(p.streams);

	return (names);
}
