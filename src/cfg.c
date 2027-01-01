/*
 * Copyright (C) 2015 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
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
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_private.h"
#include "cfgfile_xml.h"
#include "log.h"
#include "util.h"
#include "xalloc.h"

static const struct cfg_field	 cfg_metadata_field[] = {
	CFG_FIELD(CFG_FIELD_ARRAY, metadata, program),
	CFG_FIELD(CFG_FIELD_STRING, metadata, format_str),
	CFG_FIELD(CFG_FIELD_NUMBER, metadata, refresh_interval),
	CFG_FIELD(CFG_FIELD_NUMBER, metadata, normalize_strings),
	CFG_FIELD(CFG_FIELD_NUMBER, metadata, no_updates)
};
const struct cfg_fields	 cfg_metadata_fields = CFG_FIELDS(cfg_metadata_field);

static const struct cfg_field	 cfg_program_field[] = {
	CFG_FIELD(CFG_FIELD_NUMBER, cfg_program, quiet_stderr),
	CFG_FIELD(CFG_FIELD_NUMBER, cfg_program, rtstatus_output),
	CFG_FIELD(CFG_FIELD_NUMBER, cfg_program, verbosity)
};
const struct cfg_fields	 cfg_program_fields = CFG_FIELDS(cfg_program_field);

static struct cfg_program	cfg_program;
static struct cfg		cfg;

static void	cfg_reset_(struct cfg *);
static int	cfg_load_(int);

static void
cfg_reset_(struct cfg *c)
{
	cfg_stream_list_destroy(&c->streams);
	cfg_server_list_destroy(&c->servers);
	cfg_intake_list_destroy(&c->intakes);
	cfg_encoder_list_destroy(&c->encoders);
	cfg_decoder_list_destroy(&c->decoders);

	xfree(c->metadata.format_str);

	memset(c, 0, sizeof(*c));

	c->metadata.refresh_interval = -1;
}

static int
cfg_load_(int fd)
{
	switch (cfg_program.config_type) {
	case CFG_TYPE_XMLFILE:
		if (0 > cfgfile_xml_parse(cfg_program.config_file, fd))
			return (-1);
		break;
	default:
		log_alert("unsupported config type %u",
		    cfg_program.config_type);
		abort();
	}
	return (0);
}

int
cfg_init(void)
{
	cfg_reset_(&cfg);
	return (0);
}

void
cfg_exit(void)
{
	(void)cfg_init();
}

int
cfg_file_reload(int fd)
{
	cfg_reset_(&cfg);
	return (cfg_load_(fd));
}

int
cfg_check(const char **not_used)
{
	(void)not_used;

	return (0);
}

int
cfg_file_open(const char *file)
{
	struct stat	 st;
	char		*resolved;
	int		 fd;

	resolved = util_trusted_file(file, &st);
	if (NULL == resolved)
		return (-1);

	if (st.st_mode & S_IROTH)
		log_warning("%s: world readable", file);
	else if (st.st_mode & S_IRGRP)
		log_notice("%s: group readable", file);

	fd = open(resolved, O_RDONLY);
	if (0 > fd)
		log_error("%s: %s", file, strerror(errno));
	xfree(resolved);

	return (fd);
}

int
cfg_placeholders_overlap(const char *str)
{
	static const char *const	 placeholders[] = {
		PLACEHOLDER_METADATA, PLACEHOLDER_ARTIST, PLACEHOLDER_ALBUM,
		PLACEHOLDER_TITLE, PLACEHOLDER_TRACK, PLACEHOLDER_NAME,
		PLACEHOLDER_STRING, NULL
	};
	const char *const		*p;
	size_t				 i, end = 0;

	for (i = 0; str[i]; i++) {
		for (p = placeholders; *p; p++) {
			if (0 != strncmp(&str[i], *p, strlen(*p)))
				continue;
			if (i < end)
				return (1);
			end = i + strlen(*p);
		}
	}

	return (0);
}

struct metadata *
cfg_metadata(void)
{
	return (&cfg.metadata);
}

struct cfg_program *
cfg_program_settings(void)
{
	return (&cfg_program);
}

cfg_decoder_list_t
cfg_get_decoders(void)
{
	if (!cfg.decoders)
		cfg.decoders = cfg_decoder_list_create();

	return (cfg.decoders);
}

cfg_encoder_list_t
cfg_get_encoders(void)
{
	if (!cfg.encoders)
		cfg.encoders = cfg_encoder_list_create();

	return (cfg.encoders);
}

cfg_intake_list_t
cfg_get_intakes(void)
{
	if (!cfg.intakes)
		cfg.intakes = cfg_intake_list_create();

	return (cfg.intakes);
}

cfg_server_list_t
cfg_get_servers(void)
{
	if (!cfg.servers)
		cfg.servers = cfg_server_list_create();

	return (cfg.servers);
}

cfg_stream_list_t
cfg_get_streams(void)
{
	if (!cfg.streams)
		cfg.streams = cfg_stream_list_create();

	return (cfg.streams);
}

int
cfg_is_live(cfg_stream_t s)
{
	const char		*const name = cfg_stream_get_intake(s);
	const cfg_intake_t	 i = cfg_intake_list_find(cfg_get_intakes(),
				     NULL != name ? name : CFG_DEFAULT);

	return (NULL != cfg_stream_get_encoder(s) &&
	    NULL != i && cfg_intake_reads_stdin(i) &&
	    NULL != cfg_decoder_list_findstdin(cfg_get_decoders()));
}

int
cfg_set_program_name(const char *progname, const char **errstrp)
{
	SET_STRLCPY(cfg_program.name, progname, errstrp);
	return (0);
}

int
cfg_set_program_config_type(enum cfg_config_type type, const char **errstrp)
{
	if (CFG_TYPE_MIN > type || CFG_TYPE_MAX < type) {
		if (NULL != errstrp)
			*errstrp = "invalid";
		return (-1);
	}
	cfg_program.config_type = type;
	return (0);
}

int
cfg_set_program_config_file(const char *file, const char **errstrp)
{
	SET_STRLCPY(cfg_program.config_file, file, errstrp);
	return (0);
}

int
cfg_set_program_pid_file(const char *file, const char **errstrp)
{
	SET_STRLCPY(cfg_program.pid_file, file, errstrp);
	return (0);
}

int
cfg_set_program_quiet_stderr(int quiet_stderr, const char **not_used)
{
	(void)not_used;
	cfg_program.quiet_stderr = quiet_stderr ? 1 : 0;
	return (0);
}

int
cfg_set_program_rtstatus_output(int rtstatus_output, const char **not_used)
{
	(void)not_used;
	cfg_program.rtstatus_output = rtstatus_output ? 1 : 0;
	return (0);
}

int
cfg_set_program_verbosity(unsigned int verbosity, const char **not_used)
{
	(void)not_used;
	cfg_program.verbosity = verbosity;
	return (0);
}

int
cfg_set_metadata_program(const char *program, const char **errstrp)
{
	SET_STRLCPY(cfg.metadata.program, program, errstrp);
	return (0);
}

int
cfg_set_metadata_format_str(const char *format_str, const char **errstrp)
{
	if (!format_str || !format_str[0]) {
		if (errstrp)
			*errstrp = "empty";
		return (-1);
	}

	CHECKPH_OVERLAP(format_str);
	CHECKPH_PROHIBITED(format_str, PLACEHOLDER_METADATA);

	if (cfg.metadata.format_str)
		xfree(cfg.metadata.format_str);
	cfg.metadata.format_str = xstrdup(format_str);

	return (0);
}

int
cfg_set_metadata_refresh_interval(const char *num_str, const char **errstrp)
{
	SET_INTNUM(cfg.metadata.refresh_interval, num_str, errstrp);
	return (0);
}

int
cfg_set_metadata_normalize_strings(const char *normalize_strings,
    const char **errstrp)
{
	SET_BOOLEAN(cfg.metadata.normalize_strings, normalize_strings,
	    errstrp);
	return (0);
}

int
cfg_set_metadata_no_updates(const char *no_updates, const char **errstrp)
{
	SET_BOOLEAN(cfg.metadata.no_updates, no_updates,
	    errstrp);
	return (0);
}

const char *
cfg_get_program_name(void)
{
	return (cfg_program.name[0] ? cfg_program.name : NULL);
}

enum cfg_config_type
cfg_get_program_config_type(void)
{
	return (cfg_program.config_type);
}

const char *
cfg_get_program_config_file(void)
{
	return (cfg_program.config_file[0] ? cfg_program.config_file : NULL);
}

const char *
cfg_get_program_pid_file(void)
{
	return (cfg_program.pid_file[0] ? cfg_program.pid_file : NULL);
}

int
cfg_get_program_quiet_stderr(void)
{
	return (cfg_program.quiet_stderr);
}

int
cfg_get_program_rtstatus_output(void)
{
	return (cfg_program.rtstatus_output);
}

unsigned int
cfg_get_program_verbosity(void)
{
	return (cfg_program.verbosity);
}

const char *
cfg_get_metadata_program(void)
{
	return (cfg.metadata.program[0] ? cfg.metadata.program : NULL);
}

const char *
cfg_get_metadata_format_str(void)
{
	return (cfg.metadata.format_str);
}

int
cfg_get_metadata_refresh_interval(void)
{
	return (cfg.metadata.refresh_interval);
}

int
cfg_get_metadata_normalize_strings(void)
{
	return (cfg.metadata.normalize_strings);
}

int
cfg_get_metadata_no_updates(void)
{
	return (cfg.metadata.no_updates);
}
