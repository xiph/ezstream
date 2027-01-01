#include <sys/types.h>
#include <sys/stat.h>

#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <check.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "cfgfile_xml.h"
#include "log.h"
#include "log_private.h"
#include "stream.h"

#include "hooks.h"

#define TEST_XML	BUILDDIR "/check_cfgfile_xml.xml"
#define UNKNOWN_XML	SRCDIR "/config-unknown.xml"
#define UNKNOWN_MAX	16
#define DEFAULTS_XML	"<ezstream>\n"	\
	"\n"				\
	"  <servers>\n"		\
	"  </servers>\n"		\
	"\n"				\
	"  <streams>\n"		\
	"  </streams>\n"		\
	"\n"				\
	"  <intakes>\n"		\
	"  </intakes>\n"
#define SPECIAL 	"a&b<c>d]]>e\rf\"g'h&amp;\xc3\xa4"

static FILE *	create_test_xml_(void);
static int	open_xml_(const char *);
static int	reload_file_(const char *);
static int	reload_test_xml_(FILE *);
static int	reload_printed_(void);
static int	reload_text_(const char *);
static void	expect_printed_(const char *);
static void	test_cfgfile_rw_(const char *cfgfile);
static const char *
		special_(size_t);
static void	capture_unknown_(int, const char *, va_list)
    ATTRIBUTE_FORMAT(printf, 2, 0);

Suite * cfgfile_xml_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static struct log_libc	saved_log_libc;
static char		unknown_msgs[UNKNOWN_MAX][BUFSIZ];
static size_t		num_unknown_msgs;

static const struct {
	const char	*section;
	const char	*block;
	const char	*incomplete;
	const char	*complete;
	const char	*elements[16];
} blocks[] = {
	{ "servers", "server", "hostname missing",
	    "<hostname>h</hostname><password>p</password>",
	    { "name", "protocol", "hostname", "port", "user", "password",
	    "reconnect_attempts", "tls", "tls_cipher_suite", "ca_dir",
	    "ca_file", "client_cert", NULL } },
	{ "streams", "stream", "format missing or unsupported",
	    "<format>Ogg</format>",
	    { "name", "mountpoint", "intake", "server", "public", "format",
	    "encoder", "stream_name", "stream_url", "stream_genre",
	    "stream_description", "stream_quality", "stream_bitrate",
	    "stream_samplerate", "stream_channels", NULL } },
	{ "intakes", "intake", "intake filename missing",
	    "<filename>f</filename>",
	    { "name", "type", "filename", "shuffle", "stream_once",
	    "rel_to_list", NULL } },
	{ "decoders", "decoder", "program not set",
	    "<program>@T@</program><file_ext>.x</file_ext>",
	    { "name", "program", "file_ext", NULL } },
	{ "encoders", "encoder", "format not set",
	    "<format>Ogg</format><program>p</program>",
	    { "name", "format", "program", "file_ext", NULL } }
};
static const size_t	num_blocks = sizeof(blocks) / sizeof(blocks[0]);

static const struct {
	const char	*element;
	const char	*value;
}			metadata[] = {
	{ "program", "/meta" },
	{ "format_str", "@t@" },
	{ "refresh_interval", "0" },
	{ "normalize_strings", "yes" },
	{ "no_updates", "yes" }
};
static const size_t	num_metadata = sizeof(metadata) / sizeof(metadata[0]);

static const char	full_xml[] =
    "<ezstream>\n"
    "\n"
    "  <servers>\n"
    "    <server>\n"
    "      <name>a</name>\n"
    "      <protocol>icy</protocol>\n"
    "      <hostname>a.example.com</hostname>\n"
    "      <port>8001</port>\n"
    "      <user>user</user>\n"
    "      <password>password</password>\n"
    "      <tls>none</tls>\n"
    "      <tls_cipher_suite>HIGH</tls_cipher_suite>\n"
    "      <ca_dir>/ca_dir</ca_dir>\n"
    "      <ca_file>/ca_file</ca_file>\n"
    "      <client_cert>/client_cert</client_cert>\n"
    "      <reconnect_attempts>7</reconnect_attempts>\n"
    "    </server>\n"
    "    <server>\n"
    "      <name>default</name>\n"
    "      <protocol>http</protocol>\n"
    "      <hostname>b.example.com</hostname>\n"
    "      <password>password</password>\n"
    "    </server>\n"
    "  </servers>\n"
    "\n"
    "  <streams>\n"
    "    <stream>\n"
    "      <name>a</name>\n"
    "      <mountpoint>/a</mountpoint>\n"
    "      <intake>a</intake>\n"
    "      <server>a</server>\n"
    "      <public>yes</public>\n"
    "      <format>MP3</format>\n"
    "      <encoder>a</encoder>\n"
    "      <stream_name>name</stream_name>\n"
    "      <stream_url>url</stream_url>\n"
    "      <stream_genre>genre</stream_genre>\n"
    "      <stream_description>description</stream_description>\n"
    "      <stream_quality>quality</stream_quality>\n"
    "      <stream_bitrate>bitrate</stream_bitrate>\n"
    "      <stream_samplerate>samplerate</stream_samplerate>\n"
    "      <stream_channels>channels</stream_channels>\n"
    "    </stream>\n"
    "    <stream>\n"
    "      <name>default</name>\n"
    "      <format>Ogg</format>\n"
    "    </stream>\n"
    "  </streams>\n"
    "\n"
    "  <intakes>\n"
    "    <intake>\n"
    "      <name>a</name>\n"
    "      <type>playlist</type>\n"
    "      <filename>a.m3u</filename>\n"
    "      <shuffle>yes</shuffle>\n"
    "    </intake>\n"
    "    <intake>\n"
    "      <name>b</name>\n"
    "      <type>stdin</type>\n"
    "      <stream_once>yes</stream_once>\n"
    "    </intake>\n"
    "    <intake>\n"
    "      <name>default</name>\n"
    "      <filename>c.txt</filename>\n"
    "      <rel_to_list>yes</rel_to_list>\n"
    "    </intake>\n"
    "  </intakes>\n"
    "\n"
    "  <decoders>\n"
    "    <decoder>\n"
    "      <name>a</name>\n"
    "      <program>decode @T@</program>\n"
    "      <file_ext>.a</file_ext>\n"
    "      <file_ext>.b</file_ext>\n"
    "    </decoder>\n"
    "    <decoder>\n"
    "      <name>default</name>\n"
    "      <program>decode @T@</program>\n"
    "      <file_ext>.c</file_ext>\n"
    "    </decoder>\n"
    "  </decoders>\n"
    "\n"
    "  <encoders>\n"
    "    <encoder>\n"
    "      <name>a</name>\n"
    "      <format>MP3</format>\n"
    "      <program>encode @T@</program>\n"
    "      <file_ext>.d</file_ext>\n"
    "    </encoder>\n"
    "    <encoder>\n"
    "      <name>default</name>\n"
    "      <format>Ogg</format>\n"
    "      <program>encode</program>\n"
    "    </encoder>\n"
    "  </encoders>\n"
    "\n"
    "  <metadata>\n"
    "    <program>/meta</program>\n"
    "    <format_str>@a@: @t@</format_str>\n"
    "    <refresh_interval>5</refresh_interval>\n"
    "    <normalize_strings>yes</normalize_strings>\n"
    "  </metadata>\n"
    "</ezstream>\n";

static void
capture_unknown_(int priority, const char *fmt, va_list ap)
{
	char	msg[BUFSIZ];

	ck_assert_int_lt(vsnprintf(msg, sizeof(msg), fmt, ap),
	    (int)sizeof(msg));
	if (NULL == strstr(msg, ": unknown element in "))
		return;
	ck_assert_int_eq(priority, LOG_WARNING);
	ck_assert_uint_lt(num_unknown_msgs, UNKNOWN_MAX);
	(void)snprintf(unknown_msgs[num_unknown_msgs++],
	    sizeof(unknown_msgs[0]), "%s", msg);
}

static FILE *
create_test_xml_(void)
{
	FILE	*fp;
	int	 fd;

	fd = open(TEST_XML, O_CREAT|O_EXCL|O_RDWR, S_IRUSR|S_IWUSR);
	assert(0 <= fd);
	fp = fdopen(fd, "w+");
	if (NULL == fp) {
		unlink(TEST_XML);
		close(fd);
	}
	ck_assert_ptr_ne(fp, NULL);

	return (fp);
}

static int
open_xml_(const char *path)
{
	int	fd = open(path, O_RDONLY);

	ck_assert_int_ge(fd, 0);

	return (fd);
}

static int
reload_file_(const char *file)
{
	int	fd, ret;

	ck_assert_int_eq(cfg_set_program_config_file(file, NULL), 0);
	fd = open_xml_(file);
	ret = cfg_file_reload(fd);
	ck_assert_int_eq(close(fd), 0);

	return (ret);
}

static int
reload_test_xml_(FILE *fp)
{
	int	ret;

	ck_assert_int_eq(fclose(fp), 0);
	ret = reload_file_(TEST_XML);
	ck_assert_int_eq(unlink(TEST_XML), 0);

	return (ret);
}

static int
reload_printed_(void)
{
	FILE	*fp = create_test_xml_();

	cfgfile_xml_print(fp);

	return (reload_test_xml_(fp));
}

static int
reload_text_(const char *text)
{
	FILE	*fp = create_test_xml_();

	ck_assert_int_ge(fputs(text, fp), 0);

	return (reload_test_xml_(fp));
}

static void
expect_printed_(const char *text)
{
	char	 printed[BUFSIZ], expected[BUFSIZ];
	FILE	*fp = create_test_xml_();
	size_t	 len;

	ck_assert_int_eq(unlink(TEST_XML), 0);
	cfgfile_xml_print(fp);
	rewind(fp);
	while (NULL != fgets(printed, (int)sizeof(printed), fp)) {
		ck_assert_str_ne(text, "");
		len = strcspn(text, "\n");
		(void)snprintf(expected, sizeof(expected), "%.*s\n", (int)len,
		    text);
		ck_assert_str_eq(printed, expected);
		text += len + 1;
	}
	ck_assert_str_eq(text, "");
	ck_assert_int_eq(fclose(fp), 0);
}

static void
test_cfgfile_rw_(const char *cfgfile)
{
	ck_assert_int_eq(reload_file_(cfgfile), 0);
	ck_assert_int_eq(reload_printed_(), 0);
}

static const char *
special_(size_t i)
{
	static char	value[64];

	ck_assert_int_lt(snprintf(value, sizeof(value), "@T@%lu" SPECIAL,
	    (unsigned long)i), (int)sizeof(value));

	return (value);
}

START_TEST(test_reload)
{
	stream_t	test_stream;

	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-file_template.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-file_template.xml"),
	    0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-full.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-full.xml"), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-metadata.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-metadata.xml"), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-minimal.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-minimal.xml"), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-stdin.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-stdin.xml"), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-live.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-live.xml"), 0);
	test_stream = stream_create("radios");
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-video.xml");
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-video.xml"), 0);
	test_stream = stream_create("high");
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	ck_assert_int_eq(reload_file_(EXAMPLESDIR "/ezstream-video.xml"), 0);
	test_stream = stream_create("low");
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad2.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad3.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad4.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad5.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad6.xml"), -1);
	ck_assert_int_eq(reload_file_(SRCDIR "/config-bad7.xml"), -1);
}
END_TEST

START_TEST(test_unknown_elements)
{
	const char	*expected[] = {
		UNKNOWN_XML "[5]: unknown element in document root: server",
		UNKNOWN_XML "[11]: unknown element in servers: sever",
		UNKNOWN_XML "[16]: unknown element in server: passwd",
		UNKNOWN_XML "[21]: unknown element in streams: steam",
		UNKNOWN_XML "[23]: unknown element in stream: mount",
		UNKNOWN_XML "[29]: unknown element in intakes: intkae",
		UNKNOWN_XML "[32]: unknown element in intake: shufle",
		UNKNOWN_XML "[37]: unknown element in metadata: progam",
		UNKNOWN_XML "[41]: unknown element in decoders: decodr",
		UNKNOWN_XML "[45]: unknown element in decoder: file_extension",
		UNKNOWN_XML "[50]: unknown element in encoders: encodr",
		UNKNOWN_XML "[54]: unknown element in encoder: file_extension"
	};
	size_t		 i;

	log_libc.vsyslog = capture_unknown_;
	ck_assert_int_eq(reload_file_(UNKNOWN_XML), 0);
	ck_assert_uint_eq(num_unknown_msgs,
	    sizeof(expected) / sizeof(expected[0]));
	for (i = 0; i < num_unknown_msgs; i++)
		ck_assert_str_eq(unknown_msgs[i], expected[i]);
}
END_TEST

START_TEST(test_full)
{
	cfg_server_t	s;
	cfg_stream_t	st;
	cfg_intake_t	in;

	hooks_capture_log();
	ck_assert_int_eq(reload_text_(full_xml), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	expect_printed_(full_xml);

	s = cfg_server_list_find(cfg_get_servers(), "a");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_int_eq(cfg_server_get_protocol(s), CFG_PROTO_ICY);
	ck_assert_uint_eq(cfg_server_get_port(s), 8001);
	ck_assert_int_eq(cfg_server_get_tls(s), CFG_TLS_NONE);
	ck_assert_uint_eq(cfg_server_get_reconnect_attempts(s), 7);
	st = cfg_stream_list_find(cfg_get_streams(), "a");
	ck_assert_ptr_ne(st, NULL);
	ck_assert_int_eq(cfg_stream_get_public(st), 1);
	ck_assert_int_eq(cfg_stream_get_format(st), CFG_STREAM_MP3);
	in = cfg_intake_list_find(cfg_get_intakes(), "a");
	ck_assert_ptr_ne(in, NULL);
	ck_assert_int_eq(cfg_intake_get_type(in), CFG_INTAKE_PLAYLIST);
	ck_assert_int_eq(cfg_intake_get_shuffle(in), 1);
	ck_assert_int_eq(cfg_intake_get_stream_once(in), 0);
	ck_assert_int_eq(cfg_intake_get_rel_to_list(in), 0);
	in = cfg_intake_list_find(cfg_get_intakes(), "b");
	ck_assert_ptr_ne(in, NULL);
	ck_assert_int_eq(cfg_intake_get_stream_once(in), 1);
	ck_assert_int_eq(cfg_get_metadata_refresh_interval(), 5);
	ck_assert_int_eq(cfg_get_metadata_normalize_strings(), 1);
	ck_assert_int_eq(cfg_get_metadata_no_updates(), 0);
}
END_TEST

START_TEST(test_full_as_messages)
{
	ck_assert_int_eq(reload_text_(full_xml), 0);
	ck_assert_int_eq(hooks_exchange_settings(), 1);
	ck_assert_int_eq(cfg_msg_read_passwords(), 0);
	expect_printed_(full_xml);
}
END_TEST

START_TEST(test_defaults)
{
	char	text[BUFSIZ];
	size_t	i;

	hooks_capture_log();
	ck_assert_int_eq(reload_text_(DEFAULTS_XML "</ezstream>\n"), 0);
	expect_printed_(DEFAULTS_XML "</ezstream>\n");

	for (i = 0; i < num_metadata; i++) {
		(void)snprintf(text, sizeof(text), DEFAULTS_XML "\n"
		    "  <metadata>\n"
		    "    <%s>%s</%s>\n"
		    "  </metadata>\n"
		    "</ezstream>\n", metadata[i].element, metadata[i].value,
		    metadata[i].element);
		ck_assert_int_eq(reload_text_(text), 0);
		expect_printed_(text);
	}
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

START_TEST(test_default_first)
{
	ck_assert_int_eq(reload_text_("<ezstream>\n"
	    "<servers>\n"
	    "<server><hostname>a.example.com</hostname><port>8001</port>"
	    "<password>a</password><name>default</name></server>\n"
	    "<server><hostname>b.example.com</hostname>"
	    "<password>b</password><name>b</name></server>\n"
	    "</servers>\n"
	    "<streams>\n"
	    "<stream><mountpoint>/a</mountpoint><format>Ogg</format>"
	    "<name>default</name></stream>\n"
	    "<stream><format>MP3</format><name>b</name></stream>\n"
	    "</streams>\n"
	    "<intakes>\n"
	    "<intake><filename>a</filename><shuffle>yes</shuffle>"
	    "<name>default</name></intake>\n"
	    "<intake><filename>b</filename><name>b</name></intake>\n"
	    "</intakes>\n"
	    "<decoders>\n"
	    "<decoder><program>a @T@</program><file_ext>.a</file_ext>"
	    "<name>default</name></decoder>\n"
	    "<decoder><program>b @T@</program><file_ext>.b</file_ext>"
	    "<name>b</name></decoder>\n"
	    "</decoders>\n"
	    "<encoders>\n"
	    "<encoder><format>Ogg</format><program>a @T@</program>"
	    "<file_ext>.a</file_ext><name>default</name></encoder>\n"
	    "<encoder><format>MP3</format><program>b</program>"
	    "<name>b</name></encoder>\n"
	    "</encoders>\n"
	    "</ezstream>\n"), 0);
	expect_printed_("<ezstream>\n"
	    "\n"
	    "  <servers>\n"
	    "    <server>\n"
	    "      <name>default</name>\n"
	    "      <protocol>http</protocol>\n"
	    "      <hostname>a.example.com</hostname>\n"
	    "      <port>8001</port>\n"
	    "      <password>a</password>\n"
	    "    </server>\n"
	    "    <server>\n"
	    "      <name>b</name>\n"
	    "      <protocol>http</protocol>\n"
	    "      <hostname>b.example.com</hostname>\n"
	    "      <password>b</password>\n"
	    "    </server>\n"
	    "  </servers>\n"
	    "\n"
	    "  <streams>\n"
	    "    <stream>\n"
	    "      <name>default</name>\n"
	    "      <mountpoint>/a</mountpoint>\n"
	    "      <format>Ogg</format>\n"
	    "    </stream>\n"
	    "    <stream>\n"
	    "      <name>b</name>\n"
	    "      <format>MP3</format>\n"
	    "    </stream>\n"
	    "  </streams>\n"
	    "\n"
	    "  <intakes>\n"
	    "    <intake>\n"
	    "      <name>default</name>\n"
	    "      <filename>a</filename>\n"
	    "      <shuffle>yes</shuffle>\n"
	    "    </intake>\n"
	    "    <intake>\n"
	    "      <name>b</name>\n"
	    "      <filename>b</filename>\n"
	    "    </intake>\n"
	    "  </intakes>\n"
	    "\n"
	    "  <decoders>\n"
	    "    <decoder>\n"
	    "      <name>default</name>\n"
	    "      <program>a @T@</program>\n"
	    "      <file_ext>.a</file_ext>\n"
	    "    </decoder>\n"
	    "    <decoder>\n"
	    "      <name>b</name>\n"
	    "      <program>b @T@</program>\n"
	    "      <file_ext>.b</file_ext>\n"
	    "    </decoder>\n"
	    "  </decoders>\n"
	    "\n"
	    "  <encoders>\n"
	    "    <encoder>\n"
	    "      <name>default</name>\n"
	    "      <format>Ogg</format>\n"
	    "      <program>a @T@</program>\n"
	    "      <file_ext>.a</file_ext>\n"
	    "    </encoder>\n"
	    "    <encoder>\n"
	    "      <name>b</name>\n"
	    "      <format>MP3</format>\n"
	    "      <program>b</program>\n"
	    "    </encoder>\n"
	    "  </encoders>\n"
	    "</ezstream>\n");
}
END_TEST

START_TEST(test_sole_unnamed)
{
	const char	*xml = "<ezstream>\n"
	    "\n"
	    "  <servers>\n"
	    "    <server>\n"
	    "      <protocol>http</protocol>\n"
	    "      <hostname>a.example.com</hostname>\n"
	    "      <password>a</password>\n"
	    "    </server>\n"
	    "  </servers>\n"
	    "\n"
	    "  <streams>\n"
	    "    <stream>\n"
	    "      <format>Ogg</format>\n"
	    "    </stream>\n"
	    "  </streams>\n"
	    "\n"
	    "  <intakes>\n"
	    "    <intake>\n"
	    "      <filename>a</filename>\n"
	    "    </intake>\n"
	    "  </intakes>\n"
	    "\n"
	    "  <decoders>\n"
	    "    <decoder>\n"
	    "      <program>a @T@</program>\n"
	    "      <file_ext>.a</file_ext>\n"
	    "    </decoder>\n"
	    "  </decoders>\n"
	    "\n"
	    "  <encoders>\n"
	    "    <encoder>\n"
	    "      <format>Ogg</format>\n"
	    "      <program>a</program>\n"
	    "    </encoder>\n"
	    "  </encoders>\n"
	    "</ezstream>\n";

	hooks_capture_log();
	ck_assert_int_eq(reload_text_(xml), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	expect_printed_(xml);
}
END_TEST

START_TEST(test_decoders_of_stdin)
{
	hooks_capture_log();
	ck_assert_int_eq(reload_text_("<ezstream><decoders>\n"
	    "<decoder><name>a</name><program>a</program></decoder>\n"
	    "<decoder><name>b</name><program>b @T@</program>"
	    "<file_ext>.b</file_ext></decoder>\n"
	    "</decoders></ezstream>\n"), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	ck_assert_int_eq(reload_text_("<ezstream><decoders>\n"
	    "<decoder><name>a</name><program>a</program></decoder>\n"
	    "<decoder><name>b</name><program>b</program></decoder>\n"
	    "</decoders></ezstream>\n"), -1);
	ck_assert_str_eq(hooks_logged(), TEST_XML "[3]: decoder (b): "
	    "another decoder already reads standard input");
}
END_TEST

START_TEST(test_misplaced_block)
{
	char		 text[BUFSIZ], expected[BUFSIZ];
	size_t		 i;

	hooks_capture_log();
	for (i = 0; i < num_blocks; i++) {
		(void)snprintf(text, sizeof(text), "<ezstream>\n"
		    "<metadata><%s></%s></metadata>\n"
		    "<%s><%s>%s</%s></%s>\n"
		    "</ezstream>\n", blocks[i].block, blocks[i].block,
		    blocks[i].section, blocks[i].block, blocks[i].complete,
		    blocks[i].block, blocks[i].section);
		ck_assert_int_eq(reload_text_(text), 0);
		(void)snprintf(expected, sizeof(expected),
		    TEST_XML "[2]: unknown element in metadata: %s",
		    blocks[i].block);
		ck_assert_str_eq(hooks_logged(), expected);
	}
}
END_TEST

START_TEST(test_ambiguous_unnamed)
{
	const struct {
		const char	*first;
		const char	*second;
		int		 two_sections;
		unsigned int	 line;
	}		 cases[] = {
		{ "", "<name>a</name>", 0, 3 },
		{ "<name>a</name>", "", 0, 4 },
		{ "", "", 0, 3 },
		{ "<name>a</name>", "", 1, 4 }
	};
	char		 text[BUFSIZ], expected[BUFSIZ], between[64];
	size_t		 i, j;

	hooks_capture_log();
	for (i = 0; i < num_blocks; i++) {
		for (j = 0; j < sizeof(cases) / sizeof(cases[0]); j++) {
			between[0] = '\0';
			if (cases[j].two_sections)
				(void)snprintf(between, sizeof(between),
				    "</%s><%s>", blocks[i].section,
				    blocks[i].section);
			(void)snprintf(text, sizeof(text), "<ezstream>\n"
			    "<%s>\n"
			    "<%s>%s%s</%s>%s\n"
			    "<%s>%s%s</%s>\n"
			    "</%s>\n"
			    "</ezstream>\n", blocks[i].section,
			    blocks[i].block, cases[j].first,
			    blocks[i].complete, blocks[i].block, between,
			    blocks[i].block, cases[j].second,
			    blocks[i].complete, blocks[i].block,
			    blocks[i].section);
			ck_assert_int_eq(reload_text_(text), -1);
			(void)snprintf(expected, sizeof(expected),
			    TEST_XML "[%u]: %s (default): ambiguous: "
			    "name missing with multiple %s blocks",
			    cases[j].line, blocks[i].block, blocks[i].block);
			ck_assert_str_eq(hooks_logged(), expected);
			ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		}
	}
}
END_TEST

START_TEST(test_duplicate_names)
{
	const struct {
		const char	*first;
		const char	*second;
	}		 names[] = {
		{ "a", "A" },
		{ "default", "Default" }
	};
	char		 text[BUFSIZ], expected[BUFSIZ];
	size_t		 i, j;

	hooks_capture_log();
	for (i = 0; i < num_blocks; i++) {
		for (j = 0; j < sizeof(names) / sizeof(names[0]); j++) {
			(void)snprintf(text, sizeof(text), "<ezstream>\n"
			    "<%s>\n"
			    "<%s><name>%s</name>%s</%s>\n"
			    "<%s><name>%s</name>%s</%s>\n"
			    "</%s>\n"
			    "</ezstream>\n", blocks[i].section,
			    blocks[i].block, names[j].first,
			    blocks[i].complete, blocks[i].block,
			    blocks[i].block, names[j].second,
			    blocks[i].complete, blocks[i].block,
			    blocks[i].section);
			ck_assert_int_eq(reload_text_(text), -1);
			(void)snprintf(expected, sizeof(expected),
			    TEST_XML "[4]: %s (%s): name: already exists",
			    blocks[i].block, names[j].second);
			ck_assert_str_eq(hooks_logged(), expected);
			ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		}
	}
}
END_TEST

START_TEST(test_empty_elements)
{
	char		 text[BUFSIZ], expected[BUFSIZ];
	const char	*element;
	size_t		 i, j;

	hooks_capture_log();
	for (i = 0; i < num_blocks; i++) {
		for (j = 0; blocks[i].elements[j]; j++) {
			element = blocks[i].elements[j];
			(void)snprintf(text, sizeof(text), "<ezstream>\n"
			    "<%s><%s>\n"
			    "<%s><![CDATA[]]></%s>\n"
			    "</%s></%s>\n"
			    "</ezstream>\n", blocks[i].section,
			    blocks[i].block, element, element,
			    blocks[i].block, blocks[i].section);
			ck_assert_int_eq(reload_text_(text), -1);
			(void)snprintf(expected, sizeof(expected),
			    TEST_XML "[3]: %s (default): %s: empty",
			    blocks[i].block, element);
			ck_assert_str_eq(hooks_logged(), expected);
			ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		}
	}
	for (i = 0; i < num_metadata; i++) {
		element = metadata[i].element;
		(void)snprintf(text, sizeof(text), "<ezstream>\n"
		    "<metadata>\n"
		    "<%s><![CDATA[]]></%s>\n"
		    "</metadata>\n"
		    "</ezstream>\n", element, element);
		ck_assert_int_eq(reload_text_(text), -1);
		(void)snprintf(expected, sizeof(expected),
		    TEST_XML "[3]: metadata: %s: empty", element);
		ck_assert_str_eq(hooks_logged(), expected);
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	}
}
END_TEST

START_TEST(test_incomplete_blocks)
{
	char		 text[BUFSIZ], expected[BUFSIZ];
	size_t		 i;

	hooks_capture_log();
	for (i = 0; i < num_blocks; i++) {
		(void)snprintf(text, sizeof(text), "<ezstream>\n"
		    "<%s>\n"
		    "<%s></%s>\n"
		    "</%s>\n"
		    "</ezstream>\n", blocks[i].section, blocks[i].block,
		    blocks[i].block, blocks[i].section);
		ck_assert_int_eq(reload_text_(text), -1);
		(void)snprintf(expected, sizeof(expected),
		    TEST_XML "[3]: %s (default): %s", blocks[i].block,
		    blocks[i].incomplete);
		ck_assert_str_eq(hooks_logged(), expected);
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	}
}
END_TEST

START_TEST(test_parse)
{
	int	fd;

	fd = open_xml_(EXAMPLESDIR "/ezstream-minimal.xml");
	ck_assert_int_eq(cfgfile_xml_parse("name.xml", fd), 0);
	ck_assert_int_eq(close(fd), 0);

	hooks_capture_log();
	fd = open_xml_(SRCDIR "/config-bad2.xml");
	ck_assert_int_eq(cfgfile_xml_parse("name.xml", fd), -1);
	ck_assert_str_eq(hooks_logged(), "name.xml: not well-formed XML");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(close(fd), 0);
}
END_TEST

START_TEST(test_wrong_documents)
{
	hooks_capture_log();
	ck_assert_int_eq(reload_text_("<ezstream>\n"), -1);
	ck_assert_str_eq(hooks_logged(), TEST_XML ": not well-formed XML");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);

	ck_assert_int_eq(reload_text_("<icecast></icecast>\n"), -1);
	ck_assert_str_eq(hooks_logged(),
	    TEST_XML ": ezstream configuration not recognized");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
}
END_TEST

START_TEST(test_read)
{
	xmlDocPtr	 doc;
	int		 fd, saved;

	hooks_capture_log();
	saved = dup(STDIN_FILENO);
	(void)close(STDIN_FILENO);
	fd = open(EXAMPLESDIR "/ezstream-full.xml", O_RDONLY);
	doc = cfgfile_xml_read("name.xml", fd);
	if (0 <= saved) {
		ck_assert_int_eq(dup2(saved, STDIN_FILENO), STDIN_FILENO);
		ck_assert_int_eq(close(saved), 0);
	}
	ck_assert_int_eq(fd, STDIN_FILENO);
	ck_assert_ptr_ne(doc, NULL);
	ck_assert_ptr_eq(hooks_logged(), NULL);
	xmlFreeDoc(doc);

	fd = open_xml_(SRCDIR "/config-bad2.xml");
	ck_assert_ptr_eq(cfgfile_xml_read("name.xml", fd), NULL);
	ck_assert_str_eq(hooks_logged(), "name.xml: not well-formed XML");
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_int_eq(close(fd), 0);
}
END_TEST

START_TEST(test_doctype)
{
	const char	*doctypes[] = {
		"<!DOCTYPE ezstream>",
		"<!DOCTYPE ezstream []>",
		"<!DOCTYPE ezstream [<!ENTITY host \"localhost\">]>",
		"<!DOCTYPE ezstream [<!ENTITY host SYSTEM \"" TEST_XML "\">]>",
		"<!DOCTYPE ezstream SYSTEM \"" TEST_XML "\">",
		"<!DOCTYPE ezstream [<!ENTITY % p SYSTEM \"" TEST_XML "\"> %p;]>"
	};
	char		 text[BUFSIZ];
	size_t		 i;

	hooks_capture_log();
	for (i = 0; i < sizeof(doctypes) / sizeof(doctypes[0]); i++) {
		(void)snprintf(text, sizeof(text), "%s\n<ezstream><servers>"
		    "<server><hostname>%s</hostname><password>x</password>"
		    "</server></servers></ezstream>\n", doctypes[i],
		    i < 2 ? "localhost" : "&host;");
		ck_assert_int_eq(reload_text_(text), -1);
		ck_assert_str_eq(hooks_logged(), TEST_XML
		    ": DOCTYPE declaration not supported");
		ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
		ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()),
		    0);
	}
}
END_TEST

START_TEST(test_print_special_characters)
{
	const struct {
		int		 (*set)(cfg_server_t, cfg_server_list_t,
				    const char *, const char **);
		const char	*(*get)(cfg_server_t);
	}			 server[] = {
		{ cfg_server_set_name, cfg_server_get_name },
		{ cfg_server_set_hostname, cfg_server_get_hostname },
		{ cfg_server_set_user, cfg_server_get_user },
		{ cfg_server_set_password, cfg_server_get_password },
		{ cfg_server_set_tls_cipher_suite,
		    cfg_server_get_tls_cipher_suite },
		{ cfg_server_set_ca_dir, cfg_server_get_ca_dir },
		{ cfg_server_set_ca_file, cfg_server_get_ca_file },
		{ cfg_server_set_client_cert, cfg_server_get_client_cert }
	};
	const struct {
		int		 (*set)(cfg_stream_t, cfg_stream_list_t,
				    const char *, const char **);
		const char	*(*get)(cfg_stream_t);
	}			 stream[] = {
		{ cfg_stream_set_name, cfg_stream_get_name },
		{ cfg_stream_set_intake, cfg_stream_get_intake },
		{ cfg_stream_set_server, cfg_stream_get_server },
		{ cfg_stream_set_encoder, cfg_stream_get_encoder },
		{ cfg_stream_set_stream_name, cfg_stream_get_stream_name },
		{ cfg_stream_set_stream_url, cfg_stream_get_stream_url },
		{ cfg_stream_set_stream_genre, cfg_stream_get_stream_genre },
		{ cfg_stream_set_stream_description,
		    cfg_stream_get_stream_description },
		{ cfg_stream_set_stream_quality,
		    cfg_stream_get_stream_quality },
		{ cfg_stream_set_stream_bitrate,
		    cfg_stream_get_stream_bitrate },
		{ cfg_stream_set_stream_samplerate,
		    cfg_stream_get_stream_samplerate },
		{ cfg_stream_set_stream_channels,
		    cfg_stream_get_stream_channels }
	};
	const size_t	 num_server = sizeof(server) / sizeof(server[0]);
	const size_t	 num_stream = sizeof(stream) / sizeof(stream[0]);
	cfg_server_t	 s;
	cfg_stream_t	 st;
	cfg_intake_t	 in;
	cfg_decoder_t	 d;
	cfg_encoder_t	 e;
	size_t		 i;

	s = cfg_server_list_get(cfg_get_servers(), "test");
	for (i = 0; i < num_server; i++)
		ck_assert_int_eq(server[i].set(s, cfg_get_servers(),
		    special_(i), NULL), 0);
	st = cfg_stream_list_get(cfg_get_streams(), "test");
	ck_assert_int_eq(cfg_stream_set_format(st, cfg_get_streams(), "Ogg",
	    NULL), 0);
	for (i = 0; i < num_stream; i++)
		ck_assert_int_eq(stream[i].set(st, cfg_get_streams(),
		    special_(i), NULL), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(st, cfg_get_streams(),
	    special_(i), NULL), 0);
	in = cfg_intake_list_get(cfg_get_intakes(), special_(0));
	ck_assert_int_eq(cfg_intake_set_filename(in, cfg_get_intakes(),
	    special_(1), NULL), 0);
	d = cfg_decoder_list_get(cfg_get_decoders(), special_(0));
	ck_assert_int_eq(cfg_decoder_set_program(d, cfg_get_decoders(),
	    special_(1), NULL), 0);
	ck_assert_int_eq(cfg_decoder_add_match(d, cfg_get_decoders(),
	    special_(2), NULL), 0);
	e = cfg_encoder_list_get(cfg_get_encoders(), special_(0));
	ck_assert_int_eq(cfg_encoder_set_format_str(e, cfg_get_encoders(),
	    "Ogg", NULL), 0);
	ck_assert_int_eq(cfg_encoder_set_program(e, cfg_get_encoders(),
	    special_(1), NULL), 0);
	ck_assert_int_eq(cfg_encoder_add_match(e, cfg_get_encoders(),
	    special_(2), NULL), 0);
	ck_assert_int_eq(cfg_set_metadata_program(special_(0), NULL), 0);
	ck_assert_int_eq(cfg_set_metadata_format_str(special_(1), NULL), 0);

	ck_assert_int_eq(reload_printed_(), 0);

	s = cfg_server_list_find(cfg_get_servers(), special_(0));
	ck_assert_ptr_ne(s, NULL);
	for (i = 0; i < num_server; i++)
		ck_assert_str_eq(server[i].get(s), special_(i));
	st = cfg_stream_list_find(cfg_get_streams(), special_(0));
	ck_assert_ptr_ne(st, NULL);
	for (i = 0; i < num_stream; i++)
		ck_assert_str_eq(stream[i].get(st), special_(i));
	ck_assert_int_eq(cfg_stream_get_mountpoint(st)[0], '/');
	ck_assert_str_eq(&cfg_stream_get_mountpoint(st)[1], special_(i));
	in = cfg_intake_list_find(cfg_get_intakes(), special_(0));
	ck_assert_ptr_ne(in, NULL);
	ck_assert_str_eq(cfg_intake_get_filename(in), special_(1));
	d = cfg_decoder_list_find(cfg_get_decoders(), special_(0));
	ck_assert_ptr_ne(d, NULL);
	ck_assert_str_eq(cfg_decoder_get_program(d), special_(1));
	ck_assert_int_eq(cfg_decoder_extsupport(d, special_(2)), 1);
	e = cfg_encoder_list_find(cfg_get_encoders(), special_(0));
	ck_assert_ptr_ne(e, NULL);
	ck_assert_str_eq(cfg_encoder_get_program(e), special_(1));
	ck_assert_int_eq(cfg_encoder_extsupport(e, special_(2)), 1);
	ck_assert_str_eq(cfg_get_metadata_program(), special_(0));
	ck_assert_str_eq(cfg_get_metadata_format_str(), special_(1));
}
END_TEST

Suite *
cfgfile_xml_suite(void)
{
	Suite	*s;
	TCase	*tc_xmlcfg;

	s = suite_create("Config");

	tc_xmlcfg = tcase_create("XmlConfigFile");
	tcase_add_checked_fixture(tc_xmlcfg, setup_checked, teardown_checked);
	tcase_add_test(tc_xmlcfg, test_reload);
	tcase_add_test(tc_xmlcfg, test_unknown_elements);
	tcase_add_test(tc_xmlcfg, test_full);
	tcase_add_test(tc_xmlcfg, test_full_as_messages);
	tcase_add_test(tc_xmlcfg, test_defaults);
	tcase_add_test(tc_xmlcfg, test_default_first);
	tcase_add_test(tc_xmlcfg, test_sole_unnamed);
	tcase_add_test(tc_xmlcfg, test_decoders_of_stdin);
	tcase_add_test(tc_xmlcfg, test_misplaced_block);
	tcase_add_test(tc_xmlcfg, test_ambiguous_unnamed);
	tcase_add_test(tc_xmlcfg, test_duplicate_names);
	tcase_add_test(tc_xmlcfg, test_empty_elements);
	tcase_add_test(tc_xmlcfg, test_incomplete_blocks);
	tcase_add_test(tc_xmlcfg, test_parse);
	tcase_add_test(tc_xmlcfg, test_wrong_documents);
	tcase_add_test(tc_xmlcfg, test_read);
	tcase_add_test(tc_xmlcfg, test_doctype);
	tcase_add_test(tc_xmlcfg, test_print_special_characters);
	suite_add_tcase(s, tc_xmlcfg);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_cfgfile_xml", NULL) ||
	    0 < log_init(cfg_get_program_name()) ||
	    0 < stream_init())
		ck_abort_msg("setup_checked failed");
	hooks_trust_environment();
	saved_log_libc = log_libc;
	num_unknown_msgs = 0;
}

void
teardown_checked(void)
{
	log_libc = saved_log_libc;
	hooks_restore();
	stream_exit();
	log_exit();
	cfg_exit();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = cfgfile_xml_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
