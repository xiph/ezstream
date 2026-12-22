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
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cfg.h"
#include "cfgfile_xml.h"
#include "log.h"
#include "xalloc.h"

#include <libxml/parser.h>

#define CFGFILE_XML_NAME	"ezstream"

static void	cfgfile_xml_unknown_element_(const char *, xmlDocPtr,
		    xmlNodePtr);
static xmlChar *
		cfgfile_xml_block_name_(xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_check_unnamed_(const char *, xmlNodePtr);
static int	cfgfile_xml_parse_server_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_servers_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_stream_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_streams_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_intake_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_intakes_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_metadata_(const char *, xmlDocPtr,
		    xmlNodePtr);
static int	cfgfile_xml_parse_decoder_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_decoders_(const char *, xmlDocPtr,
		    xmlNodePtr);
static int	cfgfile_xml_parse_encoder_(const char *, xmlDocPtr, xmlNodePtr);
static int	cfgfile_xml_parse_encoders_(const char *, xmlDocPtr,
		    xmlNodePtr);
static void	cfgfile_xml_print_text_(FILE *, int, const char *,
		    const char *);
static void	cfgfile_xml_print_name_(FILE *, const char *, unsigned int);
static void	cfgfile_xml_print_server_(cfg_server_t, void *);
static void	cfgfile_xml_print_stream_(cfg_stream_t, void *);
static void	cfgfile_xml_print_intake_(cfg_intake_t, void *);
static void	cfgfile_xml_print_file_ext_(const char *, void *);
static void	cfgfile_xml_print_decoder_(cfg_decoder_t, void *);
static void	cfgfile_xml_print_encoder_(cfg_encoder_t, void *);

#define XML_CHAR(s)	(const xmlChar *)(s)
#define STD_CHAR(s)	(const char *)(s)

static void
cfgfile_xml_unknown_element_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	const char	*parent = STD_CHAR(cur->parent->name);

	if (XML_ELEMENT_NODE != cur->type)
		return;
	if (xmlDocGetRootElement(doc) == cur->parent)
		parent = "document root";

	log_warning("%s[%ld]: unknown element in %s: %s", file,
	    xmlGetLineNo(cur), parent, STD_CHAR(cur->name));
}

static xmlChar *
cfgfile_xml_block_name_(xmlDocPtr doc, xmlNodePtr block)
{
	xmlNodePtr	cur;

	for (cur = block->xmlChildrenNode; cur; cur = cur->next) {
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("name")))
			return (xmlNodeListGetString(doc,
			    cur->xmlChildrenNode, 1));
	}

	return (NULL);
}

static int
cfgfile_xml_check_unnamed_(const char *file, xmlNodePtr block)
{
	xmlNodePtr	section = block->parent->parent->xmlChildrenNode;
	xmlNodePtr	other;

	for (; section; section = section->next) {
		if (0 != xmlStrcasecmp(section->name, block->parent->name))
			continue;
		for (other = section->xmlChildrenNode; other;
		    other = other->next) {
			if (other == block ||
			    0 != xmlStrcasecmp(other->name, block->name))
				continue;
			log_error("%s[%ld]: %s (%s): ambiguous: name missing with multiple %s blocks",
			    file, xmlGetLineNo(block),
			    STD_CHAR(block->name), CFG_DEFAULT,
			    STD_CHAR(block->name));
			return (-1);
		}
	}

	return (0);
}

#define XML_BLOCK_GET(b, l, find, get)	do {				\
	xmlChar *name = cfgfile_xml_block_name_(doc, cur);		\
									\
	if (!name && 0 > cfgfile_xml_check_unnamed_(file, cur))		\
		return (-1);						\
	if (name && (find)((l), STD_CHAR(name))) {			\
		log_error("%s[%ld]: %s (%s): name: already exists",	\
		    file, xmlGetLineNo(cur), STD_CHAR(cur->name),	\
		    STD_CHAR(name));					\
		xmlFree(name);						\
		return (-1);						\
	}								\
	(b) = (get)((l), name && name[0] ?				\
	    STD_CHAR(name) : CFG_DEFAULT);				\
	xmlFree(name);							\
} while (0)

#define XML_SERVER_SET(c, l, f, e)	do {				\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
		int		 error = 0;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)((c), (l), STD_CHAR(val), &err_str)) {	\
			log_error("%s[%ld]: server (%s): %s: %s",	\
			    file, xmlGetLineNo(cur),			\
			    cfg_server_get_name((c)), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
		if (error)						\
			return (-1);					\
	}								\
} while (0)

static int
cfgfile_xml_parse_server_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	cfg_server_list_t	 sl;
	cfg_server_t		 s;
	const char		*errstr;
	long int		 line_no = xmlGetLineNo(cur);
	int			 known;

	sl = cfg_get_servers();
	XML_BLOCK_GET(s, sl, cfg_server_list_find, cfg_server_list_get);

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_SERVER_SET(s, sl, cfg_server_set_name,               "name");
		XML_SERVER_SET(s, sl, cfg_server_set_protocol,           "protocol");
		XML_SERVER_SET(s, sl, cfg_server_set_hostname,           "hostname");
		XML_SERVER_SET(s, sl, cfg_server_set_port,               "port");
		XML_SERVER_SET(s, sl, cfg_server_set_user,               "user");
		XML_SERVER_SET(s, sl, cfg_server_set_password,           "password");
		XML_SERVER_SET(s, sl, cfg_server_set_reconnect_attempts, "reconnect_attempts");
		XML_SERVER_SET(s, sl, cfg_server_set_tls,                "tls");
		XML_SERVER_SET(s, sl, cfg_server_set_tls_cipher_suite,   "tls_cipher_suite");
		XML_SERVER_SET(s, sl, cfg_server_set_ca_dir,             "ca_dir");
		XML_SERVER_SET(s, sl, cfg_server_set_ca_file,            "ca_file");
		XML_SERVER_SET(s, sl, cfg_server_set_client_cert,        "client_cert");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (0 > cfg_server_validate(s, &errstr)) {
		log_error("%s[%ld]: server (%s): %s", file, line_no,
		    cfg_server_get_name(s), errstr);
		return (-1);
	}

	return (0);
}

static int
cfgfile_xml_parse_servers_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 != xmlStrcasecmp(cur->name, XML_CHAR("server")))
			cfgfile_xml_unknown_element_(file, doc, cur);
		else if (0 > cfgfile_xml_parse_server_(file, doc, cur))
			return (-1);
	}

	return (0);
}

#define XML_STREAM_SET(c, l, f, e)	do {				\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
		int		 error = 0;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)((c), (l), STD_CHAR(val), &err_str)) {	\
			log_error("%s[%ld]: stream (%s): %s: %s",	\
			    file, xmlGetLineNo(cur),			\
			    cfg_stream_get_name((c)), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
		if (error)						\
			return (-1);					\
	}								\
} while (0)

static int
cfgfile_xml_parse_stream_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	cfg_stream_list_t	 sl;
	cfg_stream_t		 s;
	const char		*errstr;
	long int		 line_no = xmlGetLineNo(cur);
	int			 known;

	sl = cfg_get_streams();
	XML_BLOCK_GET(s, sl, cfg_stream_list_find, cfg_stream_list_get);

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_STREAM_SET(s, sl, cfg_stream_set_name,               "name");
		XML_STREAM_SET(s, sl, cfg_stream_set_mountpoint,         "mountpoint");
		XML_STREAM_SET(s, sl, cfg_stream_set_intake,             "intake");
		XML_STREAM_SET(s, sl, cfg_stream_set_server,             "server");
		XML_STREAM_SET(s, sl, cfg_stream_set_public,             "public");
		XML_STREAM_SET(s, sl, cfg_stream_set_format,             "format");
		XML_STREAM_SET(s, sl, cfg_stream_set_encoder,            "encoder");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_name,        "stream_name");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_url,         "stream_url");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_genre,       "stream_genre");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_description, "stream_description");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_quality,     "stream_quality");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_bitrate,     "stream_bitrate");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_samplerate,  "stream_samplerate");
		XML_STREAM_SET(s, sl, cfg_stream_set_stream_channels,    "stream_channels");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (0 > cfg_stream_validate(s, &errstr)) {
		log_error("%s[%ld]: stream (%s): %s", file, line_no,
		    cfg_stream_get_name(s), errstr);
		return (-1);
	}

	return (0);
}

static int
cfgfile_xml_parse_streams_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 != xmlStrcasecmp(cur->name, XML_CHAR("stream")))
			cfgfile_xml_unknown_element_(file, doc, cur);
		else if (0 > cfgfile_xml_parse_stream_(file, doc, cur))
			return (-1);
	}

	return (0);
}

#define XML_INPUT_SET(c, l, f, e)	do {				\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
		int		 error = 0;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)((c), (l), STD_CHAR(val), &err_str)) {	\
			log_error("%s[%ld]: intake (%s): %s: %s",	\
			    file, xmlGetLineNo(cur),			\
			    cfg_intake_get_name((c)), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
		if (error)						\
			return (-1);					\
	}								\
} while (0)

static int
cfgfile_xml_parse_intake_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	cfg_intake_list_t	 il;
	cfg_intake_t		 i;
	const char		*errstr;
	long int		 line_no = xmlGetLineNo(cur);
	int			 known;

	il = cfg_get_intakes();
	XML_BLOCK_GET(i, il, cfg_intake_list_find, cfg_intake_list_get);

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_INPUT_SET(i, il, cfg_intake_set_name,        "name");
		XML_INPUT_SET(i, il, cfg_intake_set_type,        "type");
		XML_INPUT_SET(i, il, cfg_intake_set_filename,    "filename");
		XML_INPUT_SET(i, il, cfg_intake_set_shuffle,     "shuffle");
		XML_INPUT_SET(i, il, cfg_intake_set_stream_once, "stream_once");
		XML_INPUT_SET(i, il, cfg_intake_set_rel_to_list, "rel_to_list");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (0 > cfg_intake_validate(i, &errstr)) {
		log_error("%s[%ld]: intake (%s): %s", file, line_no,
		    cfg_intake_get_name(i), errstr);
		return (-1);
	}

	return (0);
}

static int
cfgfile_xml_parse_intakes_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 != xmlStrcasecmp(cur->name, XML_CHAR("intake")))
			cfgfile_xml_unknown_element_(file, doc, cur);
		else if (0 > cfgfile_xml_parse_intake_(file, doc, cur))
			return (-1);
	}

	return (0);
}

#define XML_STRCONFIG(s, f, e)	do {					\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)(STD_CHAR(val), &err_str)) {			\
			log_error("%s[%ld]: %s: %s: %s", file,		\
			    xmlGetLineNo(cur), (s), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
	}								\
} while (0)

static int
cfgfile_xml_parse_metadata_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	int	error = 0;
	int	known;

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_STRCONFIG("metadata", cfg_set_metadata_program,    "program");
		XML_STRCONFIG("metadata", cfg_set_metadata_format_str, "format_str");
		XML_STRCONFIG("metadata", cfg_set_metadata_refresh_interval,
								       "refresh_interval");
		XML_STRCONFIG("metadata", cfg_set_metadata_normalize_strings,
								       "normalize_strings");
		XML_STRCONFIG("metadata", cfg_set_metadata_no_updates, "no_updates");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (error)
		return (-1);

	return (0);
}

#define XML_DECODER_SET(c, l, f, e)	do {				\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
		int		 error = 0;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)((c), (l), STD_CHAR(val), &err_str)) {	\
			log_error("%s[%ld]: decoder (%s): %s: %s",	\
			    file, xmlGetLineNo(cur),			\
			    cfg_decoder_get_name((c)), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
		if (error)						\
			return (-1);					\
	}								\
} while (0)

static int
cfgfile_xml_parse_decoder_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	cfg_decoder_list_t	 dl;
	cfg_decoder_t		 d;
	const char		*errstr;
	long int		 line_no = xmlGetLineNo(cur);
	int			 known;

	dl = cfg_get_decoders();
	XML_BLOCK_GET(d, dl, cfg_decoder_list_find, cfg_decoder_list_get);

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_DECODER_SET(d, dl, cfg_decoder_set_name,    "name");
		XML_DECODER_SET(d, dl, cfg_decoder_set_program, "program");
		XML_DECODER_SET(d, dl, cfg_decoder_add_match,   "file_ext");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (0 > cfg_decoder_validate(d, &errstr)) {
		log_error("%s[%ld]: decoder (%s): %s", file, line_no,
		    cfg_decoder_get_name(d), errstr);
		return (-1);
	}

	return (0);
}

static int
cfgfile_xml_parse_decoders_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 != xmlStrcasecmp(cur->name, XML_CHAR("decoder")))
			cfgfile_xml_unknown_element_(file, doc, cur);
		else if (0 > cfgfile_xml_parse_decoder_(file, doc, cur))
			return (-1);
	}

	return (0);
}

#define XML_ENCODER_SET(c, l, f, e)	do {				\
	if (0 == xmlStrcasecmp(cur->name, XML_CHAR((e)))) {		\
		xmlChar 	*val;					\
		const char	*err_str;				\
		int		 error = 0;				\
									\
		known = 1;						\
		val = xmlNodeListGetString(doc, cur->xmlChildrenNode, 1); \
		if (0 > (f)((c), (l), STD_CHAR(val), &err_str)) {	\
			log_error("%s[%ld]: encoder (%s): %s: %s",	\
			    file, xmlGetLineNo(cur),			\
			    cfg_encoder_get_name((c)), (e), err_str);	\
			error = 1;					\
		}							\
		xmlFree(val);						\
		if (error)						\
			return (-1);					\
	}								\
} while (0)

static int
cfgfile_xml_parse_encoder_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	cfg_encoder_list_t	 el;
	cfg_encoder_t		 e;
	const char		*errstr;
	long int		 line_no = xmlGetLineNo(cur);
	int			 known;

	el = cfg_get_encoders();
	XML_BLOCK_GET(e, el, cfg_encoder_list_find, cfg_encoder_list_get);

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		known = 0;
		XML_ENCODER_SET(e, el, cfg_encoder_set_name,       "name");
		XML_ENCODER_SET(e, el, cfg_encoder_set_format_str, "format");
		XML_ENCODER_SET(e, el, cfg_encoder_set_program,    "program");
		XML_ENCODER_SET(e, el, cfg_encoder_add_match,      "file_ext");
		if (!known)
			cfgfile_xml_unknown_element_(file, doc, cur);
	}

	if (0 > cfg_encoder_validate(e, &errstr)) {
		log_error("%s[%ld]: encoder (%s): %s", file, line_no,
		    cfg_encoder_get_name(e), errstr);
		return (-1);
	}

	return (0);
}

static int
cfgfile_xml_parse_encoders_(const char *file, xmlDocPtr doc, xmlNodePtr cur)
{
	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 != xmlStrcasecmp(cur->name, XML_CHAR("encoder")))
			cfgfile_xml_unknown_element_(file, doc, cur);
		else if (0 > cfgfile_xml_parse_encoder_(file, doc, cur))
			return (-1);
	}

	return (0);
}

xmlDocPtr
cfgfile_xml_read(const char *file, const char *path)
{
	xmlDocPtr	doc;
	int		fd;

	if (0 > (fd = open(path, O_RDONLY))) {
		log_error("%s: %s", file, strerror(errno));
		return (NULL);
	}
	/* External content is only loaded with XML_PARSE_NOENT or _DTD*. */
	doc = xmlReadFd(fd, path, NULL, XML_PARSE_NONET);
	(void)close(fd);
	if (!doc) {
		log_error("%s: not well-formed XML", file);
		return (NULL);
	}
	if (xmlGetIntSubset(doc)) {
		log_error("%s: DOCTYPE declaration not supported", file);
		xmlFreeDoc(doc);
		return (NULL);
	}

	return (doc);
}

/*
 * XML configuration file structure:
 *
 * ezstream
 *     servers
 *         server
 *             name
 *             protocol
 *             hostname
 *             port
 *             user
 *             password
 *             tls
 *             tls_cipher_suite
 *             ca_dir
 *             ca_file
 *             client_cert
 *             reconnect_attempts
 *         ...
 *     streams
 *         stream
 *             name
 *             mountpoint
 *             intake
 *             server
 *             public
 *             format
 *             encoder
 *             stream_name
 *             stream_url
 *             stream_genre
 *             stream_description
 *             stream_quality
 *             stream_bitrate
 *             stream_samplerate
 *             stream_channels
 *         ...
 *     intakes
 *         intake
 *             type
 *             filename
 *             shuffle
 *             stream_once
 *             rel_to_list
 *         ...
 *     metadata
 *         program
 *         format_str
 *         refresh_interval
 *         normalize_strings
 *         no_updates
 *     decoders
 *         decoder
 *             name
 *             program
 *             file_ext
 *             ...
 *         ...
 *     encoders
 *         encoder
 *             name
 *             format
 *             program
 *             file_ext
 *             ...
 *         ...
 */
int
cfgfile_xml_parse(const char *file)
{
	xmlDocPtr	doc = NULL;
	xmlNodePtr	cur = NULL;
	int		error = 0;
	char		*path;

	path = cfg_file_check(file);
	if (NULL == path)
		goto error;

	doc = cfgfile_xml_read(file, path);
	xfree(path);
	if (!doc)
		goto error;
	cur = xmlDocGetRootElement(doc);
	if (!cur) {
		log_error("%s: empty document", file);
		goto error;
	}
	if (0 != xmlStrcasecmp(cur->name, XML_CHAR(CFGFILE_XML_NAME))) {
		log_error("%s: %s configuration not recognized", file,
		    CFGFILE_XML_NAME);
		goto error;
	}

	for (cur = cur->xmlChildrenNode; cur; cur = cur->next) {
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("servers"))) {
			if (0 > cfgfile_xml_parse_servers_(file, doc, cur))
				error = 1;
			continue;
		}
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("streams"))) {
			if (0 > cfgfile_xml_parse_streams_(file, doc, cur))
				error = 1;
			continue;
		}
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("intakes"))) {
			if (0 > cfgfile_xml_parse_intakes_(file, doc, cur))
				error = 1;
			continue;
		}
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("metadata"))) {
			if (0 > cfgfile_xml_parse_metadata_(file, doc, cur))
				error = 1;
			continue;
		}
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("decoders"))) {
			if (0 > cfgfile_xml_parse_decoders_(file, doc, cur))
				error = 1;
			continue;
		}
		if (0 == xmlStrcasecmp(cur->name, XML_CHAR("encoders"))) {
			if (0 > cfgfile_xml_parse_encoders_(file, doc, cur))
				error = 1;
			continue;
		}
		cfgfile_xml_unknown_element_(file, doc, cur);
	}
	if (error)
		goto error;

	xmlFreeDoc(doc);

	return (0);

error:
	if (doc)
		xmlFreeDoc(doc);

	return (-1);
}

static void
cfgfile_xml_print_text_(FILE *fp, int indent, const char *name,
    const char *text)
{
	fprintf(fp, "%*s<%s>", indent, "", name);
	for (; *text; text++) {
		switch (*text) {
		case '&':
			fputs("&amp;", fp);
			break;
		case '<':
			fputs("&lt;", fp);
			break;
		case '>':
			fputs("&gt;", fp);
			break;
		case '\r':
			fputs("&#13;", fp);
			break;
		default:
			fputc(*text, fp);
			break;
		}
	}
	fprintf(fp, "</%s>\n", name);
}

static void
cfgfile_xml_print_name_(FILE *fp, const char *name, unsigned int num_blocks)
{
	if (1 < num_blocks || 0 != strcasecmp(name, CFG_DEFAULT))
		cfgfile_xml_print_text_(fp, 6, "name", name);
}

static void
cfgfile_xml_print_server_(cfg_server_t s, void *arg)
{
	FILE	*fp = (FILE *)arg;

	fprintf(fp, "    <server>\n");
	cfgfile_xml_print_name_(fp, cfg_server_get_name(s),
	    cfg_server_list_nentries(cfg_get_servers()));
	fprintf(fp, "      <protocol>%s</protocol>\n",
	    cfg_server_get_protocol_str(s));
	if (cfg_server_get_hostname(s))
		cfgfile_xml_print_text_(fp, 6, "hostname",
		    cfg_server_get_hostname(s));
	if (cfg_server_get_port(s) != CFG_SERVER_DEFAULT_PORT)
		fprintf(fp, "      <port>%u</port>\n",
		    cfg_server_get_port(s));
	if (0 != strcasecmp(cfg_server_get_user(s), CFG_SERVER_DEFAULT_USER))
		cfgfile_xml_print_text_(fp, 6, "user", cfg_server_get_user(s));
	if (cfg_server_get_password(s))
		cfgfile_xml_print_text_(fp, 6, "password",
		    cfg_server_get_password(s));
	if (cfg_server_get_tls(s) != CFG_TLS_MAY)
		fprintf(fp, "      <tls>%s</tls>\n",
		    cfg_server_get_tls_str(s));
	if (cfg_server_get_tls_cipher_suite(s))
		cfgfile_xml_print_text_(fp, 6, "tls_cipher_suite",
		    cfg_server_get_tls_cipher_suite(s));
	if (cfg_server_get_ca_dir(s))
		cfgfile_xml_print_text_(fp, 6, "ca_dir",
		    cfg_server_get_ca_dir(s));
	if (cfg_server_get_ca_file(s))
		cfgfile_xml_print_text_(fp, 6, "ca_file",
		    cfg_server_get_ca_file(s));
	if (cfg_server_get_client_cert(s))
		cfgfile_xml_print_text_(fp, 6, "client_cert",
		    cfg_server_get_client_cert(s));
	if (cfg_server_get_reconnect_attempts(s))
		fprintf(fp, "      <reconnect_attempts>%u</reconnect_attempts>\n",
		    cfg_server_get_reconnect_attempts(s));
	fprintf(fp, "    </server>\n");
}

static void
cfgfile_xml_print_stream_(cfg_stream_t s, void *arg)
{
	FILE	*fp = (FILE *)arg;

	fprintf(fp, "    <stream>\n");
	cfgfile_xml_print_name_(fp, cfg_stream_get_name(s),
	    cfg_stream_list_nentries(cfg_get_streams()));
	if (cfg_stream_get_mountpoint(s))
		cfgfile_xml_print_text_(fp, 6, "mountpoint",
		    cfg_stream_get_mountpoint(s));
	if (cfg_stream_get_intake(s))
		cfgfile_xml_print_text_(fp, 6, "intake",
		    cfg_stream_get_intake(s));
	if (cfg_stream_get_server(s))
		cfgfile_xml_print_text_(fp, 6, "server",
		    cfg_stream_get_server(s));
	if (cfg_stream_get_public(s))
		fprintf(fp, "      <public>yes</public>\n");
	fprintf(fp, "      <format>%s</format>\n",
	    cfg_stream_get_format_str(s));
	if (cfg_stream_get_encoder(s))
		cfgfile_xml_print_text_(fp, 6, "encoder",
		    cfg_stream_get_encoder(s));
	if (cfg_stream_get_stream_name(s))
		cfgfile_xml_print_text_(fp, 6, "stream_name",
		    cfg_stream_get_stream_name(s));
	if (cfg_stream_get_stream_url(s))
		cfgfile_xml_print_text_(fp, 6, "stream_url",
		    cfg_stream_get_stream_url(s));
	if (cfg_stream_get_stream_genre(s))
		cfgfile_xml_print_text_(fp, 6, "stream_genre",
		    cfg_stream_get_stream_genre(s));
	if (cfg_stream_get_stream_description(s))
		cfgfile_xml_print_text_(fp, 6, "stream_description",
		    cfg_stream_get_stream_description(s));
	if (cfg_stream_get_stream_quality(s))
		cfgfile_xml_print_text_(fp, 6, "stream_quality",
		    cfg_stream_get_stream_quality(s));
	if (cfg_stream_get_stream_bitrate(s))
		cfgfile_xml_print_text_(fp, 6, "stream_bitrate",
		    cfg_stream_get_stream_bitrate(s));
	if (cfg_stream_get_stream_samplerate(s))
		cfgfile_xml_print_text_(fp, 6, "stream_samplerate",
		    cfg_stream_get_stream_samplerate(s));
	if (cfg_stream_get_stream_channels(s))
		cfgfile_xml_print_text_(fp, 6, "stream_channels",
		    cfg_stream_get_stream_channels(s));
	fprintf(fp, "    </stream>\n");
}

static void
cfgfile_xml_print_intake_(cfg_intake_t i, void *arg)
{
	FILE	*fp = (FILE *)arg;

	fprintf(fp, "    <intake>\n");
	cfgfile_xml_print_name_(fp, cfg_intake_get_name(i),
	    cfg_intake_list_nentries(cfg_get_intakes()));
	if (cfg_intake_get_type(i))
		fprintf(fp, "      <type>%s</type>\n",
		    cfg_intake_get_type_str(i));
	if (cfg_intake_get_filename(i))
		cfgfile_xml_print_text_(fp, 6, "filename",
		    cfg_intake_get_filename(i));
	if (cfg_intake_get_shuffle(i))
		fprintf(fp, "      <shuffle>yes</shuffle>\n");
	if (cfg_intake_get_stream_once(i))
		fprintf(fp, "      <stream_once>yes</stream_once>\n");
	if (cfg_intake_get_rel_to_list(i))
		fprintf(fp, "      <rel_to_list>yes</rel_to_list>\n");
	fprintf(fp, "    </intake>\n");
}

static void
cfgfile_xml_print_file_ext_(const char *ext, void *arg)
{
	FILE	*fp = (FILE *)arg;

	cfgfile_xml_print_text_(fp, 6, "file_ext", ext);
}

static void
cfgfile_xml_print_decoder_(cfg_decoder_t d, void *arg)
{
	FILE	*fp = (FILE *)arg;

	fprintf(fp, "    <decoder>\n");
	cfgfile_xml_print_name_(fp, cfg_decoder_get_name(d),
	    cfg_decoder_list_nentries(cfg_get_decoders()));
	if (cfg_decoder_get_program(d))
		cfgfile_xml_print_text_(fp, 6, "program",
		    cfg_decoder_get_program(d));
	cfg_decoder_ext_foreach(d, cfgfile_xml_print_file_ext_, fp);
	fprintf(fp, "    </decoder>\n");
}

static void
cfgfile_xml_print_encoder_(cfg_encoder_t e, void *arg)
{
	FILE	*fp = (FILE *)arg;

	fprintf(fp, "    <encoder>\n");
	cfgfile_xml_print_name_(fp, cfg_encoder_get_name(e),
	    cfg_encoder_list_nentries(cfg_get_encoders()));
	fprintf(fp, "      <format>%s</format>\n",
	    cfg_stream_fmt2str(cfg_encoder_get_format(e)));
	if (cfg_encoder_get_program(e))
		cfgfile_xml_print_text_(fp, 6, "program",
		    cfg_encoder_get_program(e));
	cfg_encoder_ext_foreach(e, cfgfile_xml_print_file_ext_, fp);
	fprintf(fp, "    </encoder>\n");
}

void
cfgfile_xml_print(FILE *fp)
{
	fprintf(fp, "<%s>\n", CFGFILE_XML_NAME);
	fprintf(fp, "\n");
	fprintf(fp, "  <servers>\n");
	cfg_server_list_foreach(cfg_get_servers(), cfgfile_xml_print_server_,
	    fp);
	fprintf(fp, "  </servers>\n");
	fprintf(fp, "\n");
	fprintf(fp, "  <streams>\n");
	cfg_stream_list_foreach(cfg_get_streams(), cfgfile_xml_print_stream_,
	    fp);
	fprintf(fp, "  </streams>\n");
	fprintf(fp, "\n");
	fprintf(fp, "  <intakes>\n");
	cfg_intake_list_foreach(cfg_get_intakes(), cfgfile_xml_print_intake_,
	    fp);
	fprintf(fp, "  </intakes>\n");
	if (cfg_decoder_list_nentries(cfg_get_decoders())) {
		fprintf(fp, "\n");
		fprintf(fp, "  <decoders>\n");
		cfg_decoder_list_foreach(cfg_get_decoders(),
		    cfgfile_xml_print_decoder_, fp);
		fprintf(fp, "  </decoders>\n");
	}
	if (cfg_encoder_list_nentries(cfg_get_encoders())) {
		fprintf(fp, "\n");
		fprintf(fp, "  <encoders>\n");
		cfg_encoder_list_foreach(cfg_get_encoders(),
		    cfgfile_xml_print_encoder_, fp);
		fprintf(fp, "  </encoders>\n");
	}
	if (cfg_get_metadata_program() ||
	    cfg_get_metadata_format_str() ||
	    0 <= cfg_get_metadata_refresh_interval() ||
	    cfg_get_metadata_normalize_strings() ||
	    cfg_get_metadata_no_updates()) {
		fprintf(fp, "\n");
		fprintf(fp, "  <metadata>\n");
		if (cfg_get_metadata_program())
			cfgfile_xml_print_text_(fp, 4, "program",
			    cfg_get_metadata_program());
		if (cfg_get_metadata_format_str())
			cfgfile_xml_print_text_(fp, 4, "format_str",
			    cfg_get_metadata_format_str());
		if (0 <= cfg_get_metadata_refresh_interval())
			fprintf(fp, "    <refresh_interval>%d</refresh_interval>\n",
			    cfg_get_metadata_refresh_interval());
		if (cfg_get_metadata_normalize_strings())
			fprintf(fp, "    <normalize_strings>yes</normalize_strings>\n");
		if (cfg_get_metadata_no_updates())
			fprintf(fp, "    <no_updates>yes</no_updates>\n");
		fprintf(fp, "  </metadata>\n");
	}
	fprintf(fp, "</%s>\n", CFGFILE_XML_NAME);
}
