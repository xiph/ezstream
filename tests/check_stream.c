#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <check.h>

#include "cfg.h"
#include "log.h"
#include "mdata.h"
#include "stream.h"
#include "stream_private.h"
#include "xalloc.h"

#include "hooks.h"
#include "programs.h"

#define NONEXISTENT	BUILDDIR "/check_stream-nonexistent"
#define LOG_PREFIX	"stream: test-stream: "

static int	count_set_metadata_(shout_t *, shout_metadata_t *);
static int	open_success_(shout_t *);
static int	open_fail_(shout_t *);
static int	open_record_(shout_t *);
static int	open_unsupported_(shout_t *);
static shout_t *
		configure_(void);
static int	shout_has_tls_(void);
static void	expect_logged_(int, const char *);
static void	expect_logged_prefix_(int, const char *);

Suite * stream_suite(void);
void	setup_checked(void);
void	teardown_checked(void);
void	setup_configure(void);
void	teardown_configure(void);
void	setup_metadata(void);
void	teardown_metadata(void);

cfg_intake_list_t	intakes;

static struct stream_libshout	saved_libshout;
static unsigned int		set_metadata_calls;
static int			set_metadata_ret;
static stream_t 		md_stream;
static mdata_t			md;
static int			connection_kept;
static unsigned int		open_attempts;
static stream_t 		conf_stream;
static cfg_server_t		conf_server;
static cfg_stream_t		conf_stream_cfg;
static shout_t			*conf_shout;
static volatile sig_atomic_t	signals_handled;
static int			signal_raised;
static int			handled_during_call;
static int			delay;

static void
count_signal_(int sig)
{
	(void)sig;
	signals_handled++;
}

static int
raise_signal_(void)
{
	signals_handled = 0;
	ck_assert_int_eq(raise(signal_raised), 0);
	handled_during_call = signals_handled;

	return (set_metadata_ret);
}

static int
open_signalled_(shout_t *shout)
{
	(void)shout;
	return (raise_signal_());
}

static int
set_metadata_signalled_(shout_t *shout, shout_metadata_t *shout_md)
{
	(void)shout;
	(void)shout_md;
	return (raise_signal_());
}

static int
count_set_metadata_(shout_t *shout, shout_metadata_t *shout_md)
{
	(void)shout;
	(void)shout_md;
	set_metadata_calls++;
	return (set_metadata_ret);
}

static int
open_success_(shout_t *shout)
{
	(void)shout;
	return (SHOUTERR_SUCCESS);
}

static int
open_fail_(shout_t *shout)
{
	(void)shout;
	return (SHOUTERR_NOCONNECT);
}

static int
open_record_(shout_t *shout)
{
	conf_shout = shout;
	return (SHOUTERR_SUCCESS);
}

static int
open_unsupported_(shout_t *shout)
{
	return (shout_set_protocol(shout, UINT_MAX));
}

static shout_t *
configure_(void)
{
	conf_shout = NULL;
	ck_assert_int_eq(stream_configure(conf_stream), 0);
	ck_assert_int_eq(stream_connect(conf_stream), 0);
	ck_assert_ptr_ne(conf_shout, NULL);

	return (conf_shout);
}

static int
shout_has_tls_(void)
{
#ifdef SHOUT_TLS_AUTO
	shout_t *shout = shout_new();
	int	 ret;

	ck_assert_ptr_ne(shout, NULL);
	ret = SHOUT_TLS_DISABLED != shout_get_tls(shout);
	shout_free(shout);

	return (ret);
#else
	return (0);
#endif /* SHOUT_TLS_AUTO */
}

static void
expect_logged_(int priority, const char *text)
{
	char	expected[BUFSIZ];

	(void)snprintf(expected, sizeof(expected), LOG_PREFIX "%s", text);
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), priority);
}

static void
expect_logged_prefix_(int priority, const char *text)
{
	char	expected[BUFSIZ], logged[BUFSIZ];

	(void)snprintf(expected, sizeof(expected), LOG_PREFIX "%s", text);
	ck_assert_ptr_ne(hooks_logged(), NULL);
	(void)snprintf(logged, sizeof(logged), "%.*s", (int)strlen(expected),
	    hooks_logged());
	ck_assert_str_eq(logged, expected);
	ck_assert_int_eq(hooks_logged_priority(), priority);
}

static int
open_fail_keep_(shout_t *shout)
{
	(void)shout;
	if (connection_kept)
		return (SHOUTERR_CONNECTED);
	open_attempts++;
	connection_kept = 1;
	return (SHOUTERR_NOCONNECT);
}

static int
close_kept_(shout_t *shout)
{
	(void)shout;
	if (!connection_kept)
		return (SHOUTERR_UNCONNECTED);
	connection_kept = 0;
	return (SHOUTERR_SUCCESS);
}

START_TEST(test_stream)
{
	stream_t		 s;
	mdata_t 		 m;
	char			*m_str;
	cfg_server_t		 srv_cfg;
	cfg_stream_t		 str_cfg;
	cfg_intake_t		 int_cfg;
	cfg_server_list_t	 servers = cfg_get_servers();
	cfg_stream_list_t	 streams = cfg_get_streams();

	s = stream_create("test-stream");
	ck_assert_ptr_ne(s, NULL);

	ck_assert_int_ne(stream_connect(s), 0);
	stream_disconnect(s);
	stream_sync(s);
	ck_assert_int_ne(stream_send(s, NULL, 0), 0);

	srv_cfg = stream_get_cfg_server(s);
	ck_assert_ptr_ne(srv_cfg, NULL);
	str_cfg = stream_get_cfg_stream(s);
	ck_assert_ptr_ne(str_cfg, NULL);
	int_cfg = stream_get_cfg_intake(s);
	ck_assert_ptr_ne(int_cfg, NULL);

	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_server_set_hostname(srv_cfg, servers, "localhost", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_server_set_password(srv_cfg, servers, "test", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_server_set_tls(srv_cfg, servers, "required", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_server_set_tls(srv_cfg, servers, "may", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_server_set_tls(srv_cfg, servers, "none", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(str_cfg, streams, "/test.ogg", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, streams, "mp3", NULL), 0);
	log_error("MP3 stream configuration result: %d (may be due to libshout config)",
	    stream_configure(s));
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, streams, "webm", NULL), 0);
	log_error("WebM stream configuration result: %d (may be due to libshout config)",
	    stream_configure(s));
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, streams, "matroska", NULL), 0);
	log_error("Matroska stream configuration result: %d (may be due to libshout config)",
	    stream_configure(s));
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, streams, "ogg", NULL), 0);
	ck_assert_int_ne(stream_configure(s), 0);
	cfg_intake_set_filename(int_cfg, intakes, "stream_test", NULL);
	ck_assert_int_eq(stream_configure(s), 0);
	ck_assert_int_eq(cfg_stream_set_stream_name(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_url(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_genre(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_description(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_quality(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_bitrate(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_samplerate(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_stream_channels(str_cfg, streams, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_public(str_cfg, streams, "true", NULL), 0);
	ck_assert_int_eq(stream_configure(s), 0);

	ck_assert_int_eq(stream_get_connected(s), 0);

	m = mdata_create();

	ck_assert_int_eq(mdata_parse_file(m, SRCDIR "/test01-artist+album+title.ogg"), 0);

	cfg_set_metadata_no_updates("yes", NULL);
	ck_assert_int_eq(stream_set_metadata(s, NULL, NULL), 0);
	cfg_set_metadata_no_updates("no", NULL);
	ck_assert_int_ne(stream_set_metadata(s, NULL, NULL), 0);

	/*
	 * Not running stream_set_metadata checked as libshout behaves
	 * different on different systems, making these unreliable ...
	 */
	m_str = NULL;
	stream_set_metadata(s, m, &m_str);
	xfree(m_str);
	m_str = NULL;
	ck_assert_int_eq(mdata_parse_file(m, SRCDIR "/test15-title.ogg"), 0);
	stream_set_metadata(s, m, &m_str);
	xfree(m_str);
	m_str = NULL;
	ck_assert_int_eq(mdata_parse_file(m, SRCDIR "/test16-nometa.ogg"), 0);
	stream_set_metadata(s, m, &m_str);
	xfree(m_str);
	m_str = NULL;
	cfg_set_metadata_format_str("test", NULL);
	ck_assert_int_eq(mdata_parse_file(m, SRCDIR "/test01-artist+album+title.ogg"), 0);
	stream_set_metadata(s, m, &m_str);
	xfree(m_str);
	m_str = NULL;

	mdata_destroy(&m);

	stream_destroy(&s);
}
END_TEST

START_TEST(test_stream_mountpoint_missing)
{
	stream_t	s;
	cfg_server_t	srv_cfg;
	cfg_stream_t	str_cfg;

	hooks_capture_log();
	s = stream_create("test-stream");
	srv_cfg = stream_get_cfg_server(s);
	str_cfg = stream_get_cfg_stream(s);
	ck_assert_int_eq(cfg_server_set_hostname(srv_cfg, cfg_get_servers(),
	    "localhost", NULL), 0);
	ck_assert_int_eq(cfg_server_set_password(srv_cfg, cfg_get_servers(),
	    "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, cfg_get_streams(),
	    "ogg", NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(stream_get_cfg_intake(s),
	    cfg_get_intakes(), "stream_test", NULL), 0);

	ck_assert_int_eq(stream_configure(s), -1);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "stream: test-stream: mountpoint missing");

	ck_assert_int_eq(cfg_stream_set_mountpoint(str_cfg, cfg_get_streams(),
	    "/test.ogg", NULL), 0);
	ck_assert_int_eq(stream_configure(s), 0);

	stream_destroy(&s);
}
END_TEST

START_TEST(test_stream_server_missing)
{
	stream_t		 s;
	cfg_stream_t		 str_cfg;
	cfg_stream_list_t	 streams = cfg_get_streams();

	hooks_capture_log();
	s = stream_create("test-stream");
	str_cfg = cfg_stream_list_get(streams, "test-stream");

	ck_assert_int_eq(stream_configure(s), -1);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "stream: test-stream: referencing unconfigured server (default)");

	ck_assert_int_eq(cfg_stream_set_server(str_cfg, streams, "other", NULL),
	    0);
	ck_assert_int_eq(stream_configure(s), -1);
	ck_assert_int_eq(hooks_logged_priority(), LOG_ERR);
	ck_assert_str_eq(hooks_logged(),
	    "stream: test-stream: referencing unconfigured server (other)");
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);

	stream_destroy(&s);
}
END_TEST

START_TEST(test_configure_server)
{
	shout_t	*shout = configure_();

	ck_assert_str_eq(shout_get_host(shout), "a.example.com");
	ck_assert_uint_eq(shout_get_port(shout), 8000);
	ck_assert_str_eq(shout_get_user(shout), "source");
	ck_assert_str_eq(shout_get_password(shout), "password");

	ck_assert_int_eq(cfg_server_set_port(conf_server, cfg_get_servers(),
	    "8001", NULL), 0);
	ck_assert_int_eq(cfg_server_set_user(conf_server, cfg_get_servers(),
	    "user", NULL), 0);
	shout = configure_();
	ck_assert_uint_eq(shout_get_port(shout), 8001);
	ck_assert_str_eq(shout_get_user(shout), "user");
}
END_TEST

START_TEST(test_configure_protocol)
{
	const struct {
		const char	*name;
		unsigned int	 protocol;
	}		 protocols[] = {
		{ "icy", SHOUT_PROTOCOL_ICY },
#ifdef SHOUT_PROTOCOL_ROARAUDIO
		{ "roaraudio", SHOUT_PROTOCOL_ROARAUDIO },
#endif
		{ "http", SHOUT_PROTOCOL_HTTP },
		{ "https", SHOUT_PROTOCOL_HTTP }
	};
	size_t		 i;

	for (i = 0; i < sizeof(protocols) / sizeof(protocols[0]); i++) {
		ck_assert_int_eq(cfg_server_set_protocol(conf_server,
		    cfg_get_servers(), protocols[i].name, NULL), 0);
		if (CFG_TLS_REQUIRED == cfg_server_get_tls(conf_server) &&
		    !shout_has_tls_())
			continue;
		ck_assert_uint_eq(shout_get_protocol(configure_()),
		    protocols[i].protocol);
	}
}
END_TEST

#ifdef SHOUT_TLS_AUTO
START_TEST(test_configure_tls)
{
	const struct {
		const char	*protocol;
		const char	*tls;
		int		 mode;
	}		 modes[] = {
		{ "http", "none", SHOUT_TLS_DISABLED },
		{ "http", "may", SHOUT_TLS_AUTO },
		{ "http", "required", SHOUT_TLS_AUTO_NO_PLAIN },
		{ "https", "none", SHOUT_TLS_RFC2818 }
	};
	size_t		 i;

	if (!shout_has_tls_())
		return;
	for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
		ck_assert_int_eq(cfg_server_set_protocol(conf_server,
		    cfg_get_servers(), modes[i].protocol, NULL), 0);
		ck_assert_int_eq(cfg_server_set_tls(conf_server,
		    cfg_get_servers(), modes[i].tls, NULL), 0);
		ck_assert_int_eq(shout_get_tls(configure_()), modes[i].mode);
	}
}
END_TEST

START_TEST(test_configure_tls_files)
{
	const struct {
		int		 (*set)(cfg_server_t, cfg_server_list_t,
				    const char *, const char **);
		const char	*(*get)(shout_t *);
		const char	*path;
		const char	*error;
	}		 files[] = {
		{ cfg_server_set_ca_dir, shout_get_ca_directory, BUILDDIR,
		    "ca_dir: " NONEXISTENT ": not accessible" },
		{ cfg_server_set_ca_file, shout_get_ca_file,
		    SRCDIR "/playlist.txt",
		    "ca_file: " NONEXISTENT ": not readable" },
		{ cfg_server_set_client_cert, shout_get_client_certificate,
		    SRCDIR "/playlist-bad.txt",
		    "client_cert: " NONEXISTENT ": not readable" }
	};
	size_t		 i;

	if (!shout_has_tls_())
		return;
	for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		ck_assert_int_eq(files[i].set(conf_server, cfg_get_servers(),
		    NONEXISTENT, NULL), 0);
		ck_assert_int_eq(stream_configure(conf_stream), -1);
		expect_logged_(LOG_ERR, files[i].error);

		ck_assert_int_eq(files[i].set(conf_server, cfg_get_servers(),
		    files[i].path, NULL), 0);
		ck_assert_str_eq(files[i].get(configure_()), files[i].path);
	}

	ck_assert_int_eq(cfg_server_set_tls_cipher_suite(conf_server,
	    cfg_get_servers(), "HIGH", NULL), 0);
	ck_assert_str_eq(shout_get_allowed_ciphers(configure_()), "HIGH");
}
END_TEST
#endif /* SHOUT_TLS_AUTO */

START_TEST(test_configure_format)
{
	const struct {
		const char	*name;
		unsigned int	 format;
		unsigned int	 usage;
	}		 formats[] = {
		{ CFG_SFMT_MP3, SHOUT_FORMAT_MP3, SHOUT_USAGE_AUDIO },
		{ CFG_SFMT_WEBM, SHOUT_FORMAT_WEBM,
		    SHOUT_USAGE_AUDIO|SHOUT_USAGE_VISUAL },
#ifdef SHOUT_FORMAT_MATROSKA
		{ CFG_SFMT_MATROSKA, SHOUT_FORMAT_MATROSKA,
		    SHOUT_USAGE_AUDIO|SHOUT_USAGE_VISUAL },
#endif
		{ CFG_SFMT_OGG, SHOUT_FORMAT_OGG, SHOUT_USAGE_UNKNOWN }
	};
	unsigned int	 format, usage;
	const char	*codecs;
	size_t		 i;

	for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
		ck_assert_int_eq(cfg_stream_set_format(conf_stream_cfg,
		    cfg_get_streams(), formats[i].name, NULL), 0);
		ck_assert_int_eq(shout_get_content_format(configure_(),
		    &format, &usage, &codecs), SHOUTERR_SUCCESS);
		ck_assert_uint_eq(format, formats[i].format);
		ck_assert_uint_eq(usage, formats[i].usage);
	}
}
END_TEST

START_TEST(test_configure_stream)
{
	const struct {
		int		 (*set)(cfg_stream_t, cfg_stream_list_t,
				    const char *, const char **);
		const char	*(*get)(shout_t *, const char *);
		const char	*key;
	}		 settings[] = {
		{ cfg_stream_set_stream_name, shout_get_meta,
		    SHOUT_META_NAME },
		{ cfg_stream_set_stream_url, shout_get_meta,
		    SHOUT_META_URL },
		{ cfg_stream_set_stream_genre, shout_get_meta,
		    SHOUT_META_GENRE },
		{ cfg_stream_set_stream_description, shout_get_meta,
		    SHOUT_META_DESCRIPTION },
		{ cfg_stream_set_stream_quality, shout_get_audio_info,
		    SHOUT_AI_QUALITY },
		{ cfg_stream_set_stream_bitrate, shout_get_audio_info,
		    SHOUT_AI_BITRATE },
		{ cfg_stream_set_stream_samplerate, shout_get_audio_info,
		    SHOUT_AI_SAMPLERATE },
		{ cfg_stream_set_stream_channels, shout_get_audio_info,
		    SHOUT_AI_CHANNELS }
	};
	const size_t	 num_settings = sizeof(settings) / sizeof(settings[0]);
	shout_t 	*shout = configure_();
	size_t		 i;

	ck_assert_str_eq(shout_get_mount(shout), "/mount");
	ck_assert_uint_eq(shout_get_public(shout), 0);

	ck_assert_int_eq(cfg_stream_set_public(conf_stream_cfg,
	    cfg_get_streams(), "yes", NULL), 0);
	for (i = 0; i < num_settings; i++)
		ck_assert_int_eq(settings[i].set(conf_stream_cfg,
		    cfg_get_streams(), settings[i].key, NULL), 0);
	shout = configure_();
	ck_assert_uint_eq(shout_get_public(shout), 1);
	for (i = 0; i < num_settings; i++)
		ck_assert_str_eq(settings[i].get(shout, settings[i].key),
		    settings[i].key);
}
END_TEST

START_TEST(test_configure_line_breaks)
{
	const struct {
		int		 (*set)(cfg_stream_t, cfg_stream_list_t,
				    const char *, const char **);
		const char	*error;
	}		 settings[] = {
		{ cfg_stream_set_stream_name, "name: " },
		{ cfg_stream_set_stream_url, "url: " },
		{ cfg_stream_set_stream_genre, "genre: " },
		{ cfg_stream_set_stream_description, "description: " }
	};
	size_t		 i;

	for (i = 0; i < sizeof(settings) / sizeof(settings[0]); i++) {
		ck_assert_int_eq(settings[i].set(conf_stream_cfg,
		    cfg_get_streams(), "line\nbreak", NULL), 0);
		ck_assert_int_eq(stream_configure(conf_stream), -1);
		expect_logged_prefix_(LOG_ERR, settings[i].error);
		ck_assert_int_eq(settings[i].set(conf_stream_cfg,
		    cfg_get_streams(), "valid", NULL), 0);
	}
	ck_assert_int_eq(stream_configure(conf_stream), 0);
}
END_TEST

START_TEST(test_configure_incomplete)
{
	ck_assert_int_eq(cfg_stream_set_intake(conf_stream_cfg,
	    cfg_get_streams(), "other", NULL), 0);
	ck_assert_int_eq(stream_configure(conf_stream), -1);
	expect_logged_(LOG_ERR, "referencing unconfigured intake (other)");

	ck_assert_int_eq(cfg_stream_set_name(conf_stream_cfg,
	    cfg_get_streams(), "other", NULL), 0);
	ck_assert_int_eq(stream_configure(conf_stream), -1);
	expect_logged_(LOG_ERR, "no configuration");
}
END_TEST

START_TEST(test_connect_error)
{
	char	 expected[BUFSIZ];

	stream_libshout.shout_open = open_unsupported_;
	ck_assert_int_eq(stream_configure(conf_stream), 0);
	ck_assert_int_eq(stream_connect(conf_stream), -1);
	(void)snprintf(expected, sizeof(expected),
	    "connect: [a.example.com]:8000: error %d: ",
	    SHOUTERR_UNSUPPORTED);
	expect_logged_prefix_(LOG_WARNING, expected);
}
END_TEST

START_TEST(test_disconnect)
{
	log_set_verbosity(3);
	stream_libshout.shout_close = close_kept_;

	connection_kept = 1;
	stream_disconnect(conf_stream);
	ck_assert_int_eq(connection_kept, 0);
	expect_logged_(LOG_DEBUG, "disconnecting: 0");

	stream_disconnect(conf_stream);
	expect_logged_(LOG_DEBUG, "not connected");
}
END_TEST

START_TEST(test_send_error)
{
	char	 expected[BUFSIZ];

	ck_assert_int_eq(stream_configure(conf_stream), 0);
	stream_libshout.shout_close = close_kept_;
	connection_kept = 1;
	ck_assert_int_eq(stream_send(conf_stream, "data", 4), -1);
	ck_assert_int_eq(connection_kept, 0);
	(void)snprintf(expected, sizeof(expected),
	    "send: a.example.com: error %d: ", SHOUTERR_UNCONNECTED);
	expect_logged_prefix_(LOG_WARNING, expected);
}
END_TEST

static int
send_record_(shout_t *shout, const unsigned char *data, size_t len)
{
	(void)shout;
	ck_assert_uint_eq(len, 4);
	ck_assert_int_eq(memcmp(data, "data", 4), 0);
	return (SHOUTERR_SUCCESS);
}

START_TEST(test_send)
{
	hooks_capture_log();
	stream_libshout.shout_send = send_record_;
	ck_assert_int_eq(stream_send(conf_stream, "data", 4), 0);
	ck_assert_ptr_eq(hooks_logged(), NULL);
}
END_TEST

static int
delay_fake_(shout_t *shout)
{
	(void)shout;
	return (delay);
}

START_TEST(test_delay)
{
	ck_assert_int_eq(stream_delay(conf_stream), 0);
	stream_libshout.shout_delay = delay_fake_;
	delay = 250;
	ck_assert_int_eq(stream_delay(conf_stream), 250);
	delay = -1;
	ck_assert_int_eq(stream_delay(conf_stream), 0);
}
END_TEST

START_TEST(test_stream_encoder_format)
{
	stream_t		 s;
	cfg_server_t		 srv_cfg;
	cfg_stream_t		 str_cfg;
	cfg_intake_t		 int_cfg;
	cfg_encoder_t		 enc;
	cfg_server_list_t	 servers = cfg_get_servers();
	cfg_stream_list_t	 streams = cfg_get_streams();
	cfg_encoder_list_t	 encoders = cfg_get_encoders();

	hooks_capture_log();
	s = stream_create("test-stream");
	srv_cfg = stream_get_cfg_server(s);
	str_cfg = stream_get_cfg_stream(s);
	int_cfg = stream_get_cfg_intake(s);
	ck_assert_int_eq(cfg_server_set_hostname(srv_cfg, servers, "localhost", NULL), 0);
	ck_assert_int_eq(cfg_server_set_password(srv_cfg, servers, "test", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(str_cfg, streams, "/test.ogg", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_format(str_cfg, streams, "ogg", NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(int_cfg, cfg_get_intakes(), "stream_test", NULL), 0);
	ck_assert_int_eq(stream_configure(s), 0);

	ck_assert_int_eq(cfg_stream_set_encoder(str_cfg, streams, "test-encoder", NULL), 0);
	ck_assert_int_eq(stream_configure(s), -1);
	expect_logged_(LOG_ERR,
	    "referencing unconfigured encoder (test-encoder)");
	ck_assert_int_eq(cfg_intake_set_type(int_cfg, cfg_get_intakes(), "stdin", NULL), 0);
	ck_assert_int_eq(stream_configure(s), 0);
	ck_assert_int_eq(cfg_intake_set_type(int_cfg, cfg_get_intakes(), "autodetect", NULL), 0);

	enc = cfg_encoder_list_get(encoders, "test-encoder");
	ck_assert_int_eq(cfg_encoder_set_format_str(enc, encoders, "mp3", NULL), 0);
	ck_assert_int_eq(stream_configure(s), -1);
	expect_logged_(LOG_ERR, "encoder (test-encoder): format MP3 does not "
	    "match stream format Ogg");

	ck_assert_int_eq(cfg_encoder_set_format_str(enc, encoders, "ogg", NULL), 0);
	ck_assert_int_eq(stream_configure(s), 0);

	stream_destroy(&s);
}
END_TEST

START_TEST(test_stream_metadata_unchanged)
{
	char	*m_str = NULL;

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, &m_str), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);
	ck_assert_str_eq(m_str, "test artist - test title - test album");
	ck_assert_str_eq(hooks_logged(), "stream metadata: "
	    "artist=\"test artist\" title=\"test title\"");
	ck_assert_int_eq(hooks_logged_priority(), LOG_INFO);
	xfree(m_str);
	m_str = NULL;

	ck_assert_int_eq(stream_set_metadata(md_stream, md, &m_str), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);
	ck_assert_ptr_eq(m_str, NULL);
	expect_logged_(LOG_DEBUG, "metadata unchanged");
}
END_TEST

START_TEST(test_stream_metadata_unparsed)
{
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), -1);
	ck_assert_uint_eq(set_metadata_calls, 0);
}
END_TEST

START_TEST(test_stream_metadata_changed)
{
	char	*m_str = NULL;

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);

	ck_assert_int_eq(mdata_run_program(md,
	    SRCDIR "/test-meta06-other-title.sh", NULL), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 2);

	ck_assert_int_eq(mdata_run_program(md,
	    SRCDIR "/test-meta07-other-artist.sh", NULL), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 3);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test15-title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 4);
	ck_assert_str_eq(hooks_logged(), "stream metadata: song: test title");
	ck_assert_int_eq(hooks_logged_priority(), LOG_INFO);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test12-artist.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 5);

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test16-nometa.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, &m_str), 0);
	ck_assert_uint_eq(set_metadata_calls, 6);
	ck_assert_str_eq(m_str, "test16-nometa");
	xfree(m_str);

	ck_assert_int_eq(cfg_set_metadata_format_str("@t@ by @a@", NULL), 0);
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 7);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 7);
}
END_TEST

START_TEST(test_stream_metadata_failed)
{
	char	*m_str = NULL;
	char	 expected[BUFSIZ];

	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	set_metadata_ret = SHOUTERR_SOCKET;
	ck_assert_int_eq(stream_set_metadata(md_stream, md, &m_str), -1);
	ck_assert_uint_eq(set_metadata_calls, 1);
	ck_assert_ptr_eq(m_str, NULL);
	(void)snprintf(expected, sizeof(expected),
	    "shout_set_metadata: error %d", SHOUTERR_SOCKET);
	ck_assert_str_eq(hooks_logged(), expected);
	ck_assert_int_eq(hooks_logged_priority(), LOG_WARNING);

	set_metadata_ret = SHOUTERR_SUCCESS;
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 2);
}
END_TEST

START_TEST(test_stream_metadata_connect)
{
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);

	stream_libshout.shout_open = open_fail_;
	ck_assert_int_ne(stream_connect(md_stream), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);

	stream_libshout.shout_open = open_success_;
	ck_assert_int_eq(stream_connect(md_stream), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 2);
}
END_TEST

START_TEST(test_stream_reconnect)
{
	connection_kept = 0;
	open_attempts = 0;
	stream_libshout.shout_open = open_fail_keep_;
	stream_libshout.shout_close = close_kept_;

	stream_disconnect(md_stream);
	ck_assert_int_ne(stream_connect(md_stream), 0);
	stream_disconnect(md_stream);
	ck_assert_int_ne(stream_connect(md_stream), 0);
	ck_assert_uint_eq(open_attempts, 2);
}
END_TEST

START_TEST(test_stream_signals)
{
	const struct {
		int	sig;
		int	during_call;
	} signals[] = {
		{ SIGHUP, 0 }, { SIGUSR1, 0 }, { SIGUSR2, 0 },
		{ SIGTERM, 1 }, { SIGINT, 1 }
	};
	const int		rets[] = { SHOUTERR_SUCCESS, SHOUTERR_SOCKET };
	struct sigaction	act, saved;
	size_t			i, j;
	int			expected;

	stream_libshout.shout_open = open_signalled_;
	stream_libshout.shout_set_metadata = set_metadata_signalled_;
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	memset(&act, 0, sizeof(act));
	act.sa_handler = count_signal_;

	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
		signal_raised = signals[i].sig;
		ck_assert_int_eq(sigaction(signal_raised, &act, &saved), 0);
		for (j = 0; j < sizeof(rets) / sizeof(rets[0]); j++) {
			set_metadata_ret = rets[j];
			expected = SHOUTERR_SUCCESS == rets[j] ? 0 : -1;

			ck_assert_int_eq(stream_connect(md_stream), expected);
			ck_assert_int_eq(handled_during_call,
			    signals[i].during_call);
			ck_assert_int_eq(signals_handled, 1);

			stream_forget_metadata(md_stream);
			ck_assert_int_eq(stream_set_metadata(md_stream, md,
			    NULL), expected);
			ck_assert_int_eq(handled_during_call,
			    signals[i].during_call);
			ck_assert_int_eq(signals_handled, 1);
		}
		ck_assert_int_eq(sigaction(signal_raised, &saved, NULL), 0);
	}
}
END_TEST

START_TEST(test_stream_signals_blocked_by_caller)
{
	struct sigaction	act, saved;
	sigset_t		blocked, previous;

	stream_libshout.shout_open = open_signalled_;
	memset(&act, 0, sizeof(act));
	act.sa_handler = count_signal_;
	signal_raised = SIGUSR2;
	ck_assert_int_eq(sigaction(signal_raised, &act, &saved), 0);
	ck_assert_int_eq(sigemptyset(&blocked), 0);
	ck_assert_int_eq(sigaddset(&blocked, signal_raised), 0);
	ck_assert_int_eq(sigprocmask(SIG_BLOCK, &blocked, &previous), 0);

	ck_assert_int_eq(stream_connect(md_stream), 0);
	ck_assert_int_eq(signals_handled, 0);
	ck_assert_int_eq(sigprocmask(SIG_SETMASK, &previous, NULL), 0);
	ck_assert_int_eq(signals_handled, 1);

	ck_assert_int_eq(sigaction(signal_raised, &saved, NULL), 0);
}
END_TEST

START_TEST(test_stream_destroy)
{
	stream_t	s;

	connection_kept = 0;
	stream_libshout.shout_open = open_fail_keep_;
	stream_libshout.shout_close = close_kept_;

	s = stream_create("test-destroy");
	ck_assert_int_ne(stream_connect(s), 0);
	ck_assert_int_eq(connection_kept, 1);
	stream_destroy(&s);
	ck_assert_ptr_eq(s, NULL);
	ck_assert_int_eq(connection_kept, 0);
}
END_TEST

START_TEST(test_stream_metadata_forget)
{
	ck_assert_int_eq(mdata_parse_file(md, SRCDIR "/test01-artist+album+title.ogg"), 0);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 1);

	stream_forget_metadata(md_stream);
	ck_assert_int_eq(stream_set_metadata(md_stream, md, NULL), 0);
	ck_assert_uint_eq(set_metadata_calls, 2);
}
END_TEST

Suite *
stream_suite(void)
{
	Suite	*s;
	TCase	*tc_stream;
	TCase	*tc_configure;
	TCase	*tc_metadata;

	s = suite_create("Stream");

	tc_stream = tcase_create("Stream");
	tcase_add_checked_fixture(tc_stream, setup_checked, teardown_checked);
	tcase_add_test(tc_stream, test_stream);
	tcase_add_test(tc_stream, test_stream_mountpoint_missing);
	tcase_add_test(tc_stream, test_stream_server_missing);
	tcase_add_test(tc_stream, test_stream_encoder_format);
	suite_add_tcase(s, tc_stream);

	tc_configure = tcase_create("Configure");
	tcase_add_checked_fixture(tc_configure, setup_configure,
	    teardown_configure);
	tcase_add_test(tc_configure, test_configure_server);
	tcase_add_test(tc_configure, test_configure_protocol);
#ifdef SHOUT_TLS_AUTO
	tcase_add_test(tc_configure, test_configure_tls);
	tcase_add_test(tc_configure, test_configure_tls_files);
#endif /* SHOUT_TLS_AUTO */
	tcase_add_test(tc_configure, test_configure_format);
	tcase_add_test(tc_configure, test_configure_stream);
	tcase_add_test(tc_configure, test_configure_line_breaks);
	tcase_add_test(tc_configure, test_configure_incomplete);
	tcase_add_test(tc_configure, test_connect_error);
	tcase_add_test(tc_configure, test_disconnect);
	tcase_add_test(tc_configure, test_send_error);
	tcase_add_test(tc_configure, test_send);
	tcase_add_test(tc_configure, test_delay);
	suite_add_tcase(s, tc_configure);

	tc_metadata = tcase_create("Metadata");
	tcase_add_checked_fixture(tc_metadata, setup_metadata, teardown_metadata);
	tcase_add_test(tc_metadata, test_stream_metadata_unchanged);
	tcase_add_test(tc_metadata, test_stream_metadata_unparsed);
	tcase_add_test(tc_metadata, test_stream_metadata_changed);
	tcase_add_test(tc_metadata, test_stream_metadata_failed);
	tcase_add_test(tc_metadata, test_stream_metadata_connect);
	tcase_add_test(tc_metadata, test_stream_reconnect);
	tcase_add_test(tc_metadata, test_stream_signals);
	tcase_add_test(tc_metadata, test_stream_signals_blocked_by_caller);
	tcase_add_test(tc_metadata, test_stream_destroy);
	tcase_add_test(tc_metadata, test_stream_metadata_forget);
	suite_add_tcase(s, tc_metadata);

	return (s);
}

void
setup_checked(void)
{
	if (0 < cfg_init() ||
	    0 < cfg_set_program_name("check_stream", NULL) ||
	    0 < log_init(cfg_get_program_name()) ||
	    0 < stream_init())
		ck_abort_msg("setup_checked failed");
}

void
teardown_checked(void)
{
	log_set_verbosity(0);
	programs_restore();
	hooks_restore();
	stream_exit();
	cfg_exit();
}

void
setup_configure(void)
{
	cfg_intake_t	intake;

	setup_checked();
	hooks_capture_log();
	saved_libshout = stream_libshout;
	stream_libshout.shout_open = open_record_;
	conf_stream = stream_create("test-stream");
	conf_server = stream_get_cfg_server(conf_stream);
	conf_stream_cfg = stream_get_cfg_stream(conf_stream);
	intake = stream_get_cfg_intake(conf_stream);
	ck_assert_int_eq(cfg_server_set_hostname(conf_server,
	    cfg_get_servers(), "a.example.com", NULL), 0);
	ck_assert_int_eq(cfg_server_set_password(conf_server,
	    cfg_get_servers(), "password", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_mountpoint(conf_stream_cfg,
	    cfg_get_streams(), "/mount", NULL), 0);
	ck_assert_int_eq(cfg_stream_set_format(conf_stream_cfg,
	    cfg_get_streams(), CFG_SFMT_OGG, NULL), 0);
	ck_assert_int_eq(cfg_intake_set_filename(intake, cfg_get_intakes(),
	    "intake", NULL), 0);
}

void
teardown_configure(void)
{
	stream_destroy(&conf_stream);
	stream_libshout = saved_libshout;
	teardown_checked();
}

void
setup_metadata(void)
{
	setup_checked();
	hooks_trust_environment();
	programs_run_directly();
	hooks_capture_log();
	log_set_verbosity(3);
	saved_libshout = stream_libshout;
	stream_libshout.shout_set_metadata = count_set_metadata_;
	set_metadata_calls = 0;
	set_metadata_ret = SHOUTERR_SUCCESS;
	md_stream = stream_create("test-stream");
	md = mdata_create();
}

void
teardown_metadata(void)
{
	mdata_destroy(&md);
	stream_destroy(&md_stream);
	stream_libshout = saved_libshout;
	teardown_checked();
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner	*sr;

	s = stream_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
