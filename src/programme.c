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

#include <string.h>
#include <strings.h>

#include "cfg.h"
#include "log.h"
#include "programme.h"
#include "xalloc.h"

struct programme_search {
	cfg_stream_t	*streams;
	size_t		 num;
};

static const char *
		programme_intake_(cfg_stream_t);
static cfg_server_t
		programme_server_(cfg_stream_t);
static int	programme_reads_stdin_(cfg_stream_t);
static size_t	programme_first_(const struct programme_search *, size_t);
static int	programme_can_add_(const struct programme_search *);
static void	programme_find_main_(cfg_stream_t, void *);
static void	programme_add_(cfg_stream_t, void *);
static int	programme_is_same_target_(cfg_stream_t, cfg_stream_t);
static int	programme_check_encoder_(cfg_stream_t);
static int	programme_check_(const struct programme_search *);
static void	programme_fill_(struct programme *,
		    const struct programme_search *, size_t);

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
programme_reads_stdin_(cfg_stream_t s)
{
	const cfg_intake_t	intake = cfg_intake_list_find(
				    cfg_get_intakes(), programme_intake_(s));

	return (NULL != intake && cfg_intake_reads_stdin(intake));
}

static size_t
programme_first_(const struct programme_search *p, size_t number)
{
	size_t	i;

	for (i = 0; i < number; i++) {
		if (0 == strcasecmp(programme_intake_(p->streams[i]),
		    programme_intake_(p->streams[number])))
			break;
	}

	return (i);
}

static int
programme_can_add_(const struct programme_search *p)
{
	const size_t	first = programme_first_(p, p->num);

	return (first == p->num || !programme_reads_stdin_(p->streams[first]) ||
	    (cfg_is_live(p->streams[first]) &&
	    cfg_is_live(p->streams[p->num])));
}

static void
programme_find_main_(cfg_stream_t s, void *arg)
{
	cfg_stream_t	*main_stream = arg;

	if (NULL == *main_stream)
		*main_stream = s;
}

static void
programme_add_(cfg_stream_t s, void *arg)
{
	struct programme_search	*p = arg;

	if (s == p->streams[0])
		return;
	p->streams[p->num] = s;
	if (programme_can_add_(p))
		p->num++;
	else
		log_warning("stream: %s: not started: standard input can only "
		    "be shared by streams that reencode it",
		    cfg_stream_get_name(s));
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
programme_check_encoder_(cfg_stream_t s)
{
	const char	*name = cfg_stream_get_encoder(s);
	cfg_encoder_t	 encoder;

	if (NULL == name || !programme_reads_stdin_(s))
		return (0);
	if (!cfg_is_live(s)) {
		log_warning("stream: %s: encoder not used: no decoder reads "
		    "standard input", cfg_stream_get_name(s));
		return (0);
	}

	encoder = cfg_encoder_list_find(cfg_get_encoders(), name);
	if (NULL == encoder) {
		log_error("stream: %s: referencing unconfigured encoder (%s)",
		    cfg_stream_get_name(s), name);
		return (-1);
	}
	if (cfg_encoder_reads_files(encoder)) {
		log_error("stream: %s: encoder (%s): reads files, not standard "
		    "input", cfg_stream_get_name(s), name);
		return (-1);
	}

	return (0);
}

static int
programme_check_(const struct programme_search *p)
{
	cfg_stream_t	a, b;
	size_t		i, j;

	for (i = 0; i < p->num; i++) {
		a = p->streams[i];
		if (NULL != a && 0 > programme_check_encoder_(a))
			return (-1);
		for (j = 0; j < i; j++) {
			b = p->streams[j];
			if (programme_is_same_target_(a, b)) {
				log_error("stream: %s: mountpoint: %s is "
				    "already used by stream %s on the same "
				    "server", cfg_stream_get_name(a),
				    cfg_stream_get_mountpoint(a),
				    cfg_stream_get_name(b));
				return (-1);
			}
			if (programme_reads_stdin_(a) &&
			    programme_reads_stdin_(b) &&
			    0 != strcasecmp(programme_intake_(a),
			    programme_intake_(b))) {
				log_error("stream: %s: intake: standard input "
				    "is already used by stream %s",
				    cfg_stream_get_name(a),
				    cfg_stream_get_name(b));
				return (-1);
			}
		}
	}

	return (0);
}

static void
programme_fill_(struct programme *programme, const struct programme_search *p,
    size_t first)
{
	size_t	i;

	programme->streams = xcalloc(p->num, sizeof(*programme->streams));
	for (i = first; i < p->num; i++) {
		if (first == programme_first_(p, i))
			programme->streams[programme->num_streams++] =
			    NULL != p->streams[i] ?
			    cfg_stream_get_name(p->streams[i]) : CFG_DEFAULT;
	}
}

struct programme *
programme_create_all(size_t *num)
{
	const cfg_stream_list_t	 list = cfg_get_streams();
	struct programme	*programmes = NULL;
	struct programme_search	 p;
	size_t			 i;

	p.streams = xcalloc(cfg_stream_list_nentries(list) + 1UL,
	    sizeof(*p.streams));
	p.streams[0] = cfg_stream_list_find(list, CFG_DEFAULT);
	p.num = 1;
	if (NULL == p.streams[0])
		cfg_stream_list_foreach(list, programme_find_main_,
		    &p.streams[0]);
	cfg_stream_list_foreach(list, programme_add_, &p);
	if (0 == programme_check_(&p)) {
		programmes = xcalloc(p.num, sizeof(*programmes));
		*num = 0;
		for (i = 0; i < p.num; i++) {
			if (i == programme_first_(&p, i))
				programme_fill_(&programmes[(*num)++], &p, i);
		}
	}
	xfree(p.streams);

	return (programmes);
}

void
programme_destroy_all(struct programme *programmes, size_t num)
{
	size_t	i;

	for (i = 0; i < num; i++)
		xfree(programmes[i].streams);
	xfree(programmes);
}
