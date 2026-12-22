/*
 * Copyright (C) 2015 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <shout/shout.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "stream.h"
#include "stream_private.h"
#include "util.h"
#include "xalloc.h"

struct stream_md {
	char	*artist;
	char	*title;
	char	*song;
};

struct stream {
	char			*name;
	shout_t			*shout;
	struct stream_md	 md_sent;
};

#ifndef EZ_TEST_HOOKS
static const
#endif
struct stream_libshout	 stream_libshout = {
	shout_open,
	shout_close,
	shout_set_metadata
};

static void	stream_hold_signals_(sigset_t *);
static int	stream_cfg_server_(struct stream *, cfg_server_t);
static int	stream_cfg_tls_(struct stream *, cfg_server_t);
static int	stream_cfg_stream_(struct stream *, cfg_stream_t);
static int	stream_check_encoder_(struct stream *, cfg_stream_t);
static void	stream_reset_(struct stream *);
static void	stream_md_select_(struct stream_md *, mdata_t);
static int	stream_md_equal_(const struct stream_md *,
		    const struct stream_md *);
static int	stream_str_equal_(const char *, const char *);
static void	stream_md_clear_(struct stream_md *);
static shout_metadata_t *
		stream_md_shout_(const struct stream_md *);
static void	stream_md_add_(shout_metadata_t *, const char *, const char *);

/*
 * libshout doesn't document what signals do to its calls. SIGTERM and SIGINT
 * must be able to end the wait for a server that doesn't answer.
 */
static void
stream_hold_signals_(sigset_t *previous)
{
	sigset_t	held;

	(void)sigemptyset(&held);
	(void)sigaddset(&held, SIGHUP);
	(void)sigaddset(&held, SIGUSR1);
	(void)sigaddset(&held, SIGUSR2);
	(void)sigprocmask(SIG_BLOCK, &held, previous);
}

static int
stream_cfg_server_(struct stream *s, cfg_server_t cfg_server)
{
	switch (cfg_server_get_protocol(cfg_server)) {
	case CFG_PROTO_HTTP:
	case CFG_PROTO_HTTPS:
		if (SHOUTERR_SUCCESS !=
		    shout_set_protocol(s->shout, SHOUT_PROTOCOL_HTTP)) {
			log_error("stream: %s: protocol: %s",
			    s->name, shout_get_error(s->shout));
			return (-1);
		}
		break;
	case CFG_PROTO_ICY:
		if (SHOUTERR_SUCCESS !=
		    shout_set_protocol(s->shout, SHOUT_PROTOCOL_ICY)) {
			log_error("stream: %s: protocol: %s",
			    s->name, shout_get_error(s->shout));
			return (-1);
		}
		break;
#ifdef SHOUT_PROTOCOL_ROARAUDIO
	case CFG_PROTO_ROARAUDIO:
		if (SHOUTERR_SUCCESS !=
		    shout_set_protocol(s->shout, SHOUT_PROTOCOL_ROARAUDIO)) {
			log_error("stream: %s: protocol: %s",
			    s->name, shout_get_error(s->shout));
			return (-1);
		}
		break;
#endif /* SHOUT_PROTOCOL_ROARAUDIO */
	default:
		log_error("stream: %s: protocol: unsupported: %s",
		    s->name, cfg_server_get_protocol_str(cfg_server));
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_host(s->shout, cfg_server_get_hostname(cfg_server))) {
		log_error("stream: %s: hostname: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_port(s->shout, (unsigned short)cfg_server_get_port(cfg_server))) {
		log_error("stream: %s: port: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_user(s->shout, cfg_server_get_user(cfg_server))) {
		log_error("stream: %s: user: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_password(s->shout, cfg_server_get_password(cfg_server))) {
		log_error("stream: %s: password: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}

	return (0);
}

static int
stream_cfg_tls_(struct stream *s, cfg_server_t cfg_server)
{
#ifdef SHOUT_TLS_AUTO
	int	tls_req;

	switch (cfg_server_get_tls(cfg_server)) {
	case CFG_TLS_NONE:
		tls_req = SHOUT_TLS_DISABLED;
		break;
	case CFG_TLS_MAY:
		tls_req = SHOUT_TLS_AUTO;
		break;
	case CFG_TLS_REQUIRED:
		if (CFG_PROTO_HTTPS == cfg_server_get_protocol(cfg_server))
			tls_req = SHOUT_TLS_RFC2818;
		else
			tls_req = SHOUT_TLS_AUTO_NO_PLAIN;
		break;
	default:
		log_error("stream: %s: tls: invalid", s->name);
		return (-1);
	}
	if (SHOUTERR_SUCCESS != shout_set_tls(s->shout, tls_req)) {
		log_error("stream: %s: tls: %s", s->name,
		    shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_server_get_ca_dir(cfg_server)) {
		if (0 > access(cfg_server_get_ca_dir(cfg_server), R_OK|X_OK)) {
			log_error("stream: %s: ca_dir: %s: not accessible",
			    s->name, cfg_server_get_ca_dir(cfg_server));
			return (-1);
		}
		if (SHOUTERR_SUCCESS !=
		    shout_set_ca_directory(s->shout, cfg_server_get_ca_dir(cfg_server))) {
			log_error("stream: %s: ca_dir: %s: %s", s->name,
			    cfg_server_get_ca_dir(cfg_server),
			    shout_get_error(s->shout));
			return (-1);
		}
	}
	if (cfg_server_get_ca_file(cfg_server)) {
		if (0 > access(cfg_server_get_ca_file(cfg_server), R_OK)) {
			log_error("stream: %s: ca_file: %s: not readable",
			    s->name, cfg_server_get_ca_file(cfg_server));
			return (-1);
		}
		if (SHOUTERR_SUCCESS !=
		    shout_set_ca_file(s->shout, cfg_server_get_ca_file(cfg_server))) {
			log_error("stream: %s: ca_file: %s: %s", s->name,
			    cfg_server_get_ca_file(cfg_server),
			    shout_get_error(s->shout));
			return (-1);
		}
	}
	if (cfg_server_get_client_cert(cfg_server)) {
		if (0 > access(cfg_server_get_client_cert(cfg_server), R_OK)) {
			log_error("stream: %s: client_cert: %s: not readable", s->name,
			    cfg_server_get_client_cert(cfg_server));
			return (-1);
		}
		if (SHOUTERR_SUCCESS !=
		    shout_set_client_certificate(s->shout, cfg_server_get_client_cert(cfg_server))) {
			log_error("stream: %s: client_cert: %s: %s", s->name,
			    cfg_server_get_client_cert(cfg_server),
			    shout_get_error(s->shout));
			return (-1);
		}
	}
	if (cfg_server_get_tls_cipher_suite(cfg_server) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_allowed_ciphers(s->shout, cfg_server_get_tls_cipher_suite(cfg_server))) {
		log_error("stream: %s: tls_cipher_suite: %s", s->name,
		    shout_get_error(s->shout));
		return (-1);
	}
#else /* SHOUT_TLS_AUTO */
# warning "libshout library does not support TLS"
	switch (cfg_server_get_tls(cfg_server)) {
	case CFG_TLS_MAY:
		log_warning("stream: %s: TLS optional but not supported by libshout",
		    s->name);
		break;
	case CFG_TLS_REQUIRED:
		log_error("stream: %s: TLS required but not supported by libshout",
		    s->name);
		return (-1);
	default:
		break;
	}
#endif /* SHOUT_TLS_AUTO */

	return (0);
}

static int
stream_cfg_stream_(struct stream *s, cfg_stream_t cfg_stream)
{
	if (!cfg_stream_get_mountpoint(cfg_stream)) {
		log_error("stream: %s: mountpoint missing", s->name);
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_mount(s->shout, cfg_stream_get_mountpoint(cfg_stream))) {
		log_error("stream: %s: mountpoint: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	switch (cfg_stream_get_format(cfg_stream)) {
	case CFG_STREAM_OGG:
		if (SHOUTERR_SUCCESS !=
		    shout_set_content_format(s->shout, SHOUT_FORMAT_OGG,
			SHOUT_USAGE_UNKNOWN, NULL)) {
			log_error("stream: %s: format: %s: %s",
			    s->name, cfg_stream_get_format_str(cfg_stream),
			    shout_get_error(s->shout));
			return (-1);
		}
		break;
	case CFG_STREAM_MP3:
		if (SHOUTERR_SUCCESS !=
		    shout_set_content_format(s->shout, SHOUT_FORMAT_MP3,
			SHOUT_USAGE_AUDIO, NULL)) {
			log_error("stream: %s: format: %s: %s",
			    s->name, cfg_stream_get_format_str(cfg_stream),
			    shout_get_error(s->shout));
			return (-1);
		}
		break;
	case CFG_STREAM_WEBM:
		if (SHOUTERR_SUCCESS !=
		    shout_set_content_format(s->shout, SHOUT_FORMAT_WEBM,
			SHOUT_USAGE_AUDIO|SHOUT_USAGE_VISUAL, NULL)) {
			log_error("stream: %s: format: %s: %s",
			    s->name, cfg_stream_get_format_str(cfg_stream),
			    shout_get_error(s->shout));
			return (-1);
		}
		break;
#ifdef SHOUT_FORMAT_MATROSKA
	case CFG_STREAM_MATROSKA:
		if (SHOUTERR_SUCCESS !=
		    shout_set_content_format(s->shout, SHOUT_FORMAT_MATROSKA,
			SHOUT_USAGE_AUDIO|SHOUT_USAGE_VISUAL, NULL)) {
			log_error("stream: %s: format: %s: %s",
			    s->name, cfg_stream_get_format_str(cfg_stream),
			    shout_get_error(s->shout));
			return (-1);
		}
		break;
#endif /* SHOUT_FORMAT_MATROSKA */
	default:
		log_error("stream: %s: format: %s: unsupported",
		    s->name, cfg_stream_get_format_str(cfg_stream));
		return (-1);
	}
	if (SHOUTERR_SUCCESS !=
	    shout_set_public(s->shout, (unsigned int)cfg_stream_get_public(cfg_stream))) {
		log_error("stream: %s: public: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_name(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_meta(s->shout, SHOUT_META_NAME, cfg_stream_get_stream_name(cfg_stream))) {
		log_error("stream: %s: name: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_url(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_meta(s->shout, SHOUT_META_URL, cfg_stream_get_stream_url(cfg_stream))) {
		log_error("stream: %s: url: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_genre(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_meta(s->shout, SHOUT_META_GENRE, cfg_stream_get_stream_genre(cfg_stream))) {
		log_error("stream: %s: genre: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_description(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_meta(s->shout, SHOUT_META_DESCRIPTION, cfg_stream_get_stream_description(cfg_stream))) {
		log_error("stream: %s: description: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_quality(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_audio_info(s->shout, SHOUT_AI_QUALITY, cfg_stream_get_stream_quality(cfg_stream))) {
		log_error("stream: %s: ai_quality: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_bitrate(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_audio_info(s->shout, SHOUT_AI_BITRATE, cfg_stream_get_stream_bitrate(cfg_stream))) {
		log_error("stream: %s: ai_bitrate: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_samplerate(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_audio_info(s->shout, SHOUT_AI_SAMPLERATE, cfg_stream_get_stream_samplerate(cfg_stream))) {
		log_error("stream: %s: ai_samplerate: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}
	if (cfg_stream_get_stream_channels(cfg_stream) &&
	    SHOUTERR_SUCCESS !=
	    shout_set_audio_info(s->shout, SHOUT_AI_CHANNELS, cfg_stream_get_stream_channels(cfg_stream))) {
		log_error("stream: %s: ai_channels: %s",
		    s->name, shout_get_error(s->shout));
		return (-1);
	}

	return (0);
}

static int
stream_check_encoder_(struct stream *s, cfg_stream_t cfg_stream)
{
	cfg_encoder_t	encoder;

	if (!cfg_stream_get_encoder(cfg_stream))
		return (0);
	encoder = cfg_encoder_list_find(cfg_get_encoders(),
	    cfg_stream_get_encoder(cfg_stream));
	if (!encoder) {
		if (cfg_intake_reads_stdin(stream_get_cfg_intake(s)))
			return (0);
		log_error("stream: %s: referencing unconfigured encoder (%s)",
		    s->name, cfg_stream_get_encoder(cfg_stream));
		return (-1);
	}
	if (cfg_encoder_get_format(encoder) ==
	    cfg_stream_get_format(cfg_stream))
		return (0);

	log_error("stream: %s: encoder (%s): format %s does not match stream format %s",
	    s->name, cfg_encoder_get_name(encoder),
	    cfg_stream_fmt2str(cfg_encoder_get_format(encoder)),
	    cfg_stream_get_format_str(cfg_stream));
	return (-1);
}

void
stream_reset_(struct stream *s)
{
	if (!s->shout)
		return;
	shout_free(s->shout);
	s->shout = shout_new();
	if (NULL == s->shout) {
		log_syserr(ALERT, ENOMEM, "shout_new");
		exit(1);
	}
}

static void
stream_md_select_(struct stream_md *smd, mdata_t md)
{
	smd->artist = NULL;
	smd->title = NULL;
	smd->song = NULL;
	if (cfg_get_metadata_format_str())
		smd->song = mdata_format(md, cfg_get_metadata_format_str());
	else if (mdata_get_artist(md) && mdata_get_title(md)) {
		smd->artist = xstrdup(mdata_get_artist(md));
		smd->title = xstrdup(mdata_get_title(md));
	} else if (mdata_get_songinfo(md))
		smd->song = xstrdup(mdata_get_songinfo(md));
	else
		smd->song = xstrdup(mdata_get_name(md));
}

static int
stream_md_equal_(const struct stream_md *a, const struct stream_md *b)
{
	return (stream_str_equal_(a->artist, b->artist) &&
	    stream_str_equal_(a->title, b->title) &&
	    stream_str_equal_(a->song, b->song));
}

static int
stream_str_equal_(const char *a, const char *b)
{
	if (NULL == a || NULL == b)
		return (a == b);
	return (0 == strcmp(a, b));
}

static void
stream_md_clear_(struct stream_md *smd)
{
	xfree(smd->artist);
	smd->artist = NULL;
	xfree(smd->title);
	smd->title = NULL;
	xfree(smd->song);
	smd->song = NULL;
}

static shout_metadata_t *
stream_md_shout_(const struct stream_md *smd)
{
	shout_metadata_t	*shout_md;

	if ((shout_md = shout_metadata_new()) == NULL) {
		log_syserr(ALERT, ENOMEM, "shout_metadata_new");
		exit(1);
	}

	/*
	 * We can do this, because we know how libshout works. This adds
	 * "charset=UTF-8" to the HTTP metadata update request and has the
	 * desired effect of letting newer-than-2.3.1 versions of Icecast know
	 * which encoding we're using.
	 */
	stream_md_add_(shout_md, "charset", "UTF-8");
	stream_md_add_(shout_md, "artist", smd->artist);
	stream_md_add_(shout_md, "title", smd->title);
	stream_md_add_(shout_md, "song", smd->song);

	return (shout_md);
}

static void
stream_md_add_(shout_metadata_t *shout_md, const char *name,
    const char *value)
{
	if (NULL == value)
		return;
	if (SHOUTERR_SUCCESS != shout_metadata_add(shout_md, name, value)) {
		/* Assume SHOUTERR_MALLOC */
		log_syserr(ALERT, ENOMEM, "shout_metadata_add");
		exit(1);
	}
}

int
stream_init(void)
{
	shout_init();
	return (0);
}

void
stream_exit(void)
{
	shout_shutdown();
}

struct stream *
stream_create(const char *name)
{
	struct stream	*s;

	s = xcalloc(1UL, sizeof(*s));
	s->name = xstrdup(name);
	s->shout = shout_new();
	if (NULL == s->shout) {
		log_syserr(ALERT, ENOMEM, "shout_new");
		exit(1);
	}

	return (s);
}

void
stream_destroy(struct stream **s_p)
{
	struct stream	*s = *s_p;

	stream_md_clear_(&s->md_sent);
	stream_libshout.shout_close(s->shout);
	shout_free(s->shout);
	xfree(s->name);
	xfree(s);
	*s_p = NULL;
}

int
stream_configure(struct stream *s)
{
	cfg_stream_list_t	 streams;
	cfg_server_list_t	 servers;
	cfg_stream_t		 cfg_stream;
	cfg_server_t		 cfg_server;
	cfg_intake_t		 cfg_intake;
	const char		*server;

	streams = cfg_get_streams();
	cfg_stream = cfg_stream_list_find(streams, s->name);
	if (!cfg_stream) {
		log_error("stream: %s: no configuration", s->name);
		return (-1);
	}
	servers = cfg_get_servers();
	server = cfg_stream_get_server(cfg_stream);
	if (!server)
		server = CFG_DEFAULT;
	cfg_server = cfg_server_list_find(servers, server);
	if (!cfg_server) {
		log_error("stream: %s: referencing unconfigured server (%s)",
		    s->name, server);
		return (-1);
	}

	if (0 != stream_cfg_server_(s, cfg_server) ||
	    0 != stream_cfg_tls_(s, cfg_server) ||
	    0 != stream_cfg_stream_(s, cfg_stream)) {
		stream_reset_(s);
		return (-1);
	}

	cfg_intake = stream_get_cfg_intake(s);
	if (0 > cfg_intake_validate(cfg_intake, NULL)) {
		log_error("stream: %s: referencing unconfigured intake (%s)",
		    s->name, cfg_intake_get_name(cfg_intake));
		stream_reset_(s);
		return (-1);
	}

	if (0 > stream_check_encoder_(s, cfg_stream)) {
		stream_reset_(s);
		return (-1);
	}

	return (0);
}

int
stream_set_metadata(struct stream *s, mdata_t md, char **md_str)
{
	struct stream_md	 next;
	shout_metadata_t	*shout_md;
	sigset_t		 previous;
	int			 ret;

	if (cfg_get_metadata_no_updates())
		return (0);

	if (md == NULL || mdata_get_name(md) == NULL)
		return (-1);

	stream_md_select_(&next, md);
	if (stream_md_equal_(&next, &s->md_sent)) {
		log_debug("stream: %s: metadata unchanged", s->name);
		stream_md_clear_(&next);
		return (0);
	}

	if (next.song)
		log_info("stream metadata: song: %s", next.song);
	else
		log_info("stream metadata: artist=\"%s\" title=\"%s\"",
		    next.artist, next.title);

	shout_md = stream_md_shout_(&next);
	stream_hold_signals_(&previous);
	ret = stream_libshout.shout_set_metadata(s->shout, shout_md);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	shout_metadata_free(shout_md);
	if (ret != SHOUTERR_SUCCESS) {
		log_warning("shout_set_metadata: error %d", ret);
		stream_md_clear_(&next);
		return (-1);
	}

	stream_md_clear_(&s->md_sent);
	s->md_sent = next;

	if (md_str != NULL && *md_str == NULL)
		*md_str = mdata_get_songinfo(md) ?
		    xstrdup(mdata_get_songinfo(md)) :
		    xstrdup(mdata_get_name(md));

	return (0);
}

void
stream_forget_metadata(struct stream *s)
{
	stream_md_clear_(&s->md_sent);
}

int
stream_get_connected(struct stream *s)
{
	return (shout_get_connected(s->shout) == SHOUTERR_CONNECTED ? 1 : 0);
}

cfg_stream_t
stream_get_cfg_stream(struct stream *s)
{
	return (cfg_stream_list_find(cfg_get_streams(), s->name));
}

cfg_intake_t
stream_get_cfg_intake(struct stream *s)
{
	cfg_stream_t	 cfg_stream;
	const char	*intake;

	cfg_stream = cfg_stream_list_get(cfg_get_streams(), s->name);
	intake = cfg_stream_get_intake(cfg_stream);
	if (!intake)
		intake = CFG_DEFAULT;
	return (cfg_intake_list_get(cfg_get_intakes(), intake));
}

cfg_server_t
stream_get_cfg_server(struct stream *s)
{
	cfg_stream_t	 cfg_stream;
	const char	*server;

	cfg_stream = cfg_stream_list_get(cfg_get_streams(), s->name);
	server = cfg_stream_get_server(cfg_stream);
	if (!server)
		server = CFG_DEFAULT;
	return (cfg_server_list_get(cfg_get_servers(), server));
}

int
stream_connect(struct stream *s)
{
	sigset_t	previous;
	int		ret;

	stream_hold_signals_(&previous);
	ret = stream_libshout.shout_open(s->shout);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	if (ret == SHOUTERR_SUCCESS) {
		stream_forget_metadata(s);
		return (0);
	}

	log_warning("stream: %s: connect: [%s]:%d: error %d: %s", s->name,
	    shout_get_host(s->shout), shout_get_port(s->shout),
	    shout_get_errno(s->shout), shout_get_error(s->shout));

	return (-1);
}

void
stream_disconnect(struct stream *s)
{
	int	ret;

	ret = stream_libshout.shout_close(s->shout);
	if (SHOUTERR_UNCONNECTED == ret) {
		log_debug("stream: %s: not connected", s->name);
		return;
	}
	log_debug("stream: %s: disconnecting: %d", s->name, ret);
}

void
stream_sync(struct stream *s)
{
	shout_sync(s->shout);
}

int
stream_send(struct stream *s, const char *data, size_t len)
{
	if (shout_send(s->shout, (const unsigned char *)data, len)
	    == SHOUTERR_SUCCESS)
		return (0);

	log_warning("stream: %s: send: %s: error %d: %s", s->name,
	    shout_get_host(s->shout), shout_get_errno(s->shout),
	    shout_get_error(s->shout));

	stream_disconnect(s);

	return (-1);
}
