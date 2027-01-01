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

#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfg_msg.h"
#include "cfg_msg_private.h"
#include "cfg_private.h"
#include "log.h"
#include "xalloc.h"

#define CFG_MSG_DATA_MAX	(MAX_IMSGSIZE - IMSG_HEADER_SIZE)

#ifndef EZ_TEST_HOOKS
static const
#endif
struct cfg_msg_imsg	 cfg_msg_imsg = {
	imsg_compose
};

#ifndef EZ_TEST_HOOKS
static const
#endif
struct cfg_msg_libc	 cfg_msg_libc = {
	pipe,
	read,
	write
};

static struct {
	char			*data;
	size_t			 len;
	uint32_t		 type;
	void			*block;
	const struct cfg_fields	*fields;
} cfg_msg_in;

static void	cfg_msg_send_(struct imsgbuf *, enum cfg_msg_type, size_t,
		    const void *, size_t);
static void	cfg_msg_send_str_(struct imsgbuf *, enum cfg_msg_type, size_t,
		    const char *);
static void	cfg_msg_send_fields_(struct imsgbuf *, const void *,
		    const struct cfg_fields *);
static void	cfg_msg_send_ext_(const char *, void *);
static void	cfg_msg_send_decoder_(cfg_decoder_t, void *);
static void	cfg_msg_send_encoder_(cfg_encoder_t, void *);
static void	cfg_msg_send_intake_(cfg_intake_t, void *);
static void	cfg_msg_send_server_(cfg_server_t, void *);
static void	cfg_msg_send_stream_(cfg_stream_t, void *);
static const char *
		cfg_msg_name_(const char *);
static cfg_server_t
		cfg_msg_server_(cfg_stream_t);
static void	cfg_msg_send_password_(struct imsgbuf *, cfg_stream_t, int);
static void	cfg_msg_pipe_password_(cfg_stream_t, void *);
static void	cfg_msg_send_own_(struct imsgbuf *, cfg_stream_t);
static void	cfg_msg_send_login_(struct imsgbuf *, cfg_stream_t);
static void	cfg_msg_send_end_(struct imsgbuf *);
static void	cfg_msg_collect_(struct imsg *);
static const char *
		cfg_msg_string_(void);
static int	cfg_msg_begin_(uint32_t);
static int	cfg_msg_set_value_(uint32_t);
static int	cfg_msg_add_ext_(void);
static int	cfg_msg_take_password_(struct imsg *);
static void	cfg_msg_read_password_(cfg_stream_t, void *);

static void
cfg_msg_send_(struct imsgbuf *buf, enum cfg_msg_type type, size_t id,
    const void *data, size_t len)
{
	const char	*p = data;

	for (; CFG_MSG_DATA_MAX < len; len -= CFG_MSG_DATA_MAX) {
		cfg_msg_send_(buf, CFG_MSG_PART, 0, p, CFG_MSG_DATA_MAX);
		p += CFG_MSG_DATA_MAX;
	}
	if (1 != cfg_msg_imsg.imsg_compose(buf, type, (uint32_t)id, 0, -1, p,
	    len)) {
		log_syserr(ALERT, errno, "imsg_compose");
		exit(1);
	}
}

static void
cfg_msg_send_str_(struct imsgbuf *buf, enum cfg_msg_type type, size_t id,
    const char *str)
{
	cfg_msg_send_(buf, type, id, str, strlen(str) + 1);
}

static void
cfg_msg_send_fields_(struct imsgbuf *buf, const void *block,
    const struct cfg_fields *fields)
{
	const struct cfg_field	*f;
	const char		*value, *str;
	size_t			 i;

	for (i = 0; i < fields->num; i++) {
		f = &fields->field[i];
		value = (const char *)block + f->offset;
		if (CFG_FIELD_NUMBER == f->type) {
			cfg_msg_send_(buf, CFG_MSG_VALUE, i, value, f->size);
			continue;
		}
		str = value;
		if (CFG_FIELD_STRING == f->type)
			memcpy(&str, value, sizeof(str));
		if (NULL != str)
			cfg_msg_send_str_(buf, CFG_MSG_VALUE, i, str);
	}
}

static void
cfg_msg_send_ext_(const char *ext, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_EXT, 0, ext);
}

static void
cfg_msg_send_decoder_(cfg_decoder_t d, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_DECODER, 0, cfg_decoder_get_name(d));
	cfg_msg_send_fields_(buf, d, &cfg_decoder_fields);
	cfg_decoder_ext_foreach(d, cfg_msg_send_ext_, buf);
}

static void
cfg_msg_send_encoder_(cfg_encoder_t e, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_ENCODER, 0, cfg_encoder_get_name(e));
	cfg_msg_send_fields_(buf, e, &cfg_encoder_fields);
	cfg_encoder_ext_foreach(e, cfg_msg_send_ext_, buf);
}

static void
cfg_msg_send_intake_(cfg_intake_t i, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_INTAKE, 0, cfg_intake_get_name(i));
	cfg_msg_send_fields_(buf, i, &cfg_intake_fields);
}

static void
cfg_msg_send_server_(cfg_server_t s, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_SERVER, 0, cfg_server_get_name(s));
	cfg_msg_send_fields_(buf, s, &cfg_server_fields);
}

static void
cfg_msg_send_stream_(cfg_stream_t s, void *buf)
{
	cfg_msg_send_str_(buf, CFG_MSG_STREAM, 0, cfg_stream_get_name(s));
	cfg_msg_send_fields_(buf, s, &cfg_stream_fields);
}

static const char *
cfg_msg_name_(const char *name)
{
	return (NULL != name ? name : CFG_DEFAULT);
}

static cfg_server_t
cfg_msg_server_(cfg_stream_t s)
{
	return (cfg_server_list_find(cfg_get_servers(),
	    cfg_msg_name_(cfg_stream_get_server(s))));
}

static void
cfg_msg_send_password_(struct imsgbuf *buf, cfg_stream_t s, int fd)
{
	const char	*name = cfg_stream_get_name(s);

	if (1 != cfg_msg_imsg.imsg_compose(buf, CFG_MSG_PASSWORD, 0, 0, fd,
	    name, strlen(name) + 1)) {
		log_syserr(ALERT, errno, "imsg_compose");
		exit(1);
	}
}

static void
cfg_msg_pipe_password_(cfg_stream_t s, void *buf)
{
	const cfg_server_t	 server = cfg_msg_server_(s);
	const char		*const password = NULL != server ?
				     cfg_server_get_password(server) : NULL;
	int			 fds[2];

	if (NULL == password)
		return;
	if (0 > cfg_msg_libc.pipe(fds) ||
	    (ssize_t)strlen(password) != cfg_msg_libc.write(fds[1], password,
	    strlen(password))) {
		log_syserr(ERROR, errno, "cannot send the settings");
		exit(1);
	}
	(void)close(fds[1]);
	cfg_msg_send_password_(buf, s, fds[0]);
}

static void
cfg_msg_send_own_(struct imsgbuf *buf, cfg_stream_t s)
{
	const char		*const encoder = cfg_stream_get_encoder(s);
	const cfg_intake_t	 i = cfg_intake_list_find(cfg_get_intakes(),
				     cfg_msg_name_(cfg_stream_get_intake(s)));
	cfg_encoder_t		 e = NULL;

	if (NULL != encoder)
		e = cfg_encoder_list_find(cfg_get_encoders(), encoder);
	if (NULL != e)
		cfg_msg_send_encoder_(e, buf);
	if (NULL != i)
		cfg_msg_send_intake_(i, buf);
	cfg_msg_send_stream_(s, buf);
}

static void
cfg_msg_send_login_(struct imsgbuf *buf, cfg_stream_t s)
{
	const cfg_server_t	server = cfg_msg_server_(s);
	const int		fd = cfg_stream_take_password_fd(s);

	if (NULL != server)
		cfg_msg_send_server_(server, buf);
	if (0 <= fd)
		cfg_msg_send_password_(buf, s, fd);
}

static void
cfg_msg_send_end_(struct imsgbuf *buf)
{
	cfg_msg_send_(buf, CFG_MSG_METADATA, 0, NULL, 0);
	cfg_msg_send_fields_(buf, cfg_metadata(), &cfg_metadata_fields);
	cfg_msg_send_(buf, CFG_MSG_DONE, 0, NULL, 0);
}

static void
cfg_msg_collect_(struct imsg *msg)
{
	const size_t	 len = imsg_get_len(msg);
	char		*data;

	data = xmalloc(cfg_msg_in.len + len + 1);
	if (0 < cfg_msg_in.len)
		memcpy(data, cfg_msg_in.data, cfg_msg_in.len);
	(void)imsg_get_data(msg, &data[cfg_msg_in.len], len);
	freezero(cfg_msg_in.data, cfg_msg_in.len);
	cfg_msg_in.data = data;
	cfg_msg_in.len += len;
}

static const char *
cfg_msg_string_(void)
{
	if (0 == cfg_msg_in.len || '\0' != cfg_msg_in.data[cfg_msg_in.len - 1])
		return (NULL);

	return (cfg_msg_in.data);
}

static int
cfg_msg_begin_(uint32_t type)
{
	const char	*name = cfg_msg_string_();

	cfg_msg_in.type = type;
	if (CFG_MSG_METADATA == type) {
		cfg_msg_in.block = cfg_metadata();
		cfg_msg_in.fields = &cfg_metadata_fields;
		return (0);
	}
	if (CFG_MSG_PROGRAM == type) {
		cfg_msg_in.block = cfg_program_settings();
		cfg_msg_in.fields = &cfg_program_fields;
		return (0);
	}
	if (NULL == name)
		return (-1);

	switch (type) {
	case CFG_MSG_DECODER:
		cfg_msg_in.block = cfg_decoder_list_get(cfg_get_decoders(),
		    name);
		cfg_msg_in.fields = &cfg_decoder_fields;
		break;
	case CFG_MSG_ENCODER:
		cfg_msg_in.block = cfg_encoder_list_get(cfg_get_encoders(),
		    name);
		cfg_msg_in.fields = &cfg_encoder_fields;
		break;
	case CFG_MSG_INTAKE:
		cfg_msg_in.block = cfg_intake_list_get(cfg_get_intakes(),
		    name);
		cfg_msg_in.fields = &cfg_intake_fields;
		break;
	case CFG_MSG_SERVER:
		cfg_msg_in.block = cfg_server_list_get(cfg_get_servers(),
		    name);
		cfg_msg_in.fields = &cfg_server_fields;
		break;
	case CFG_MSG_STREAM:
		cfg_msg_in.block = cfg_stream_list_get(cfg_get_streams(),
		    name);
		cfg_msg_in.fields = &cfg_stream_fields;
		break;
	default:
		return (-1);
	}

	return (NULL == cfg_msg_in.block ? -1 : 0);
}

static int
cfg_msg_set_value_(uint32_t id)
{
	const struct cfg_field	*f;
	const char		*str = cfg_msg_string_();
	char			*value, *old, *copy;

	if (NULL == cfg_msg_in.block || cfg_msg_in.fields->num <= id)
		return (-1);
	f = &cfg_msg_in.fields->field[id];
	value = (char *)cfg_msg_in.block + f->offset;
	if (CFG_FIELD_NUMBER == f->type) {
		if (f->size != cfg_msg_in.len)
			return (-1);
		memcpy(value, cfg_msg_in.data, cfg_msg_in.len);
		return (0);
	}
	if (NULL == str)
		return (-1);
	if (CFG_FIELD_ARRAY == f->type) {
		if (f->size < cfg_msg_in.len)
			return (-1);
		memcpy(value, str, cfg_msg_in.len);
		return (0);
	}
	memcpy(&old, value, sizeof(old));
	xfree(old);
	copy = xstrdup(str);
	memcpy(value, &copy, sizeof(copy));

	return (0);
}

static int
cfg_msg_add_ext_(void)
{
	const char	*ext = cfg_msg_string_();

	if (NULL == cfg_msg_in.block || NULL == ext)
		return (-1);
	if (CFG_MSG_DECODER == cfg_msg_in.type)
		return (cfg_decoder_add_match(cfg_msg_in.block,
		    cfg_get_decoders(), ext, NULL));
	if (CFG_MSG_ENCODER == cfg_msg_in.type)
		return (cfg_encoder_add_match(cfg_msg_in.block,
		    cfg_get_encoders(), ext, NULL));

	return (-1);
}

static int
cfg_msg_take_password_(struct imsg *msg)
{
	const char	*name = cfg_msg_string_();
	cfg_stream_t	 s = NULL;
	int		 fd;

	if (NULL != name)
		s = cfg_stream_list_find(cfg_get_streams(), name);
	if (NULL == s || 0 > (fd = imsg_get_fd(msg)))
		return (-1);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	cfg_stream_set_password_fd(s, fd);

	return (0);
}

static void
cfg_msg_read_password_(cfg_stream_t s, void *ret)
{
	const int	fd = cfg_stream_take_password_fd(s);
	static char	password[UCREDS_SIZE];
	cfg_server_t	server;
	ssize_t 	n;

	if (0 > fd)
		return;
	server = cfg_server_list_get(cfg_get_servers(),
	    cfg_msg_name_(cfg_stream_get_server(s)));
	n = cfg_msg_libc.read(fd, password, sizeof(password) - 1);
	(void)close(fd);
	password[0 < n ? n : 0] = '\0';
	if (0 > cfg_server_set_password(server, cfg_get_servers(), password,
	    NULL))
		*(int *)ret = -1;
	explicit_bzero(password, sizeof(password));
}

void
cfg_msg_compose(struct imsgbuf *buf)
{
	cfg_decoder_list_foreach(cfg_get_decoders(), cfg_msg_send_decoder_,
	    buf);
	cfg_encoder_list_foreach(cfg_get_encoders(), cfg_msg_send_encoder_,
	    buf);
	cfg_intake_list_foreach(cfg_get_intakes(), cfg_msg_send_intake_, buf);
	cfg_server_list_foreach(cfg_get_servers(), cfg_msg_send_server_, buf);
	cfg_stream_list_foreach(cfg_get_streams(), cfg_msg_send_stream_, buf);
	cfg_stream_list_foreach(cfg_get_streams(), cfg_msg_pipe_password_,
	    buf);
	cfg_msg_send_end_(buf);
}

void
cfg_msg_compose_intake(struct imsgbuf *buf, const char *const *streams,
    size_t num)
{
	cfg_stream_t	s;
	size_t		i;

	for (i = 0; i < num; i++) {
		s = cfg_stream_list_find(cfg_get_streams(), streams[i]);
		if (NULL == s)
			continue;
		cfg_msg_send_own_(buf, s);
		if (cfg_is_live(s))
			cfg_msg_send_decoder_(cfg_decoder_list_findstdin(
			    cfg_get_decoders()), buf);
	}
	cfg_msg_send_end_(buf);
}

void
cfg_msg_compose_stream(struct imsgbuf *buf, const char *stream)
{
	const cfg_stream_t	s = cfg_stream_list_find(cfg_get_streams(),
				    stream);

	if (NULL != s) {
		cfg_msg_send_own_(buf, s);
		cfg_msg_send_login_(buf, s);
	}
	cfg_msg_send_end_(buf);
}

void
cfg_msg_compose_program(struct imsgbuf *buf)
{
	cfg_msg_send_(buf, CFG_MSG_PROGRAM, 0, NULL, 0);
	cfg_msg_send_fields_(buf, cfg_program_settings(),
	    &cfg_program_fields);
}

int
cfg_msg_read_passwords(void)
{
	int	ret = 0;

	cfg_stream_list_foreach(cfg_get_streams(), cfg_msg_read_password_,
	    &ret);

	return (ret);
}

int
cfg_msg_receive(struct imsg *msg)
{
	int	ret;

	cfg_msg_collect_(msg);
	switch (imsg_get_type(msg)) {
	case CFG_MSG_PART:
		return (0);
	case CFG_MSG_VALUE:
		ret = cfg_msg_set_value_(imsg_get_id(msg));
		break;
	case CFG_MSG_EXT:
		ret = cfg_msg_add_ext_();
		break;
	case CFG_MSG_PASSWORD:
		ret = cfg_msg_take_password_(msg);
		break;
	case CFG_MSG_DONE:
		ret = 1;
		break;
	default:
		ret = cfg_msg_begin_(imsg_get_type(msg));
		break;
	}
	freezero(cfg_msg_in.data, cfg_msg_in.len);
	cfg_msg_in.data = NULL;
	cfg_msg_in.len = 0;
	if (0 != ret)
		cfg_msg_in.block = NULL;

	return (ret);
}
