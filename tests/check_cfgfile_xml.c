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
#include "cfgfile_xml.h"
#include "log.h"
#include "log_private.h"
#include "stream.h"

#include "hooks.h"

#define UNKNOWN_XML	SRCDIR "/config-unknown.xml"
#define UNKNOWN_MAX	16
#define SPECIAL 	"a&b<c>d]]>e\rf\"g'h&amp;\xc3\xa4"

static int	reload_printed_(void);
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

static int
reload_printed_(void)
{
	const char	*testfile = BUILDDIR "/check_cfgfile_xml.xml";
	FILE		*fp;
	int		 fd;
	int		 ret;

	fd = open(testfile, O_CREAT|O_EXCL|O_WRONLY, S_IRUSR|S_IWUSR);
	assert(0 <= fd);
	fp = fdopen(fd, "w");
	if (NULL == fp) {
		unlink(testfile);
		close(fd);
	}
	ck_assert_ptr_ne(fp, NULL);
	cfgfile_xml_print(fp);
	ck_assert_int_eq(fclose(fp), 0);

	ck_assert_int_eq(cfg_set_program_config_file(testfile, NULL), 0);
	ret = cfg_file_reload();
	ck_assert_int_eq(unlink(testfile), 0);

	return (ret);
}

static void
test_cfgfile_rw_(const char *cfgfile)
{
	ck_assert_int_eq(cfg_set_program_config_file(cfgfile, NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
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
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-file_template.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-full.xml");
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-full.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-metadata.xml");
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-metadata.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-minimal.xml");
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-minimal.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-stdin.xml");
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-stdin.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	test_cfgfile_rw_(EXAMPLESDIR "/ezstream-video.xml");
	ck_assert_int_eq(cfg_set_program_config_file(EXAMPLESDIR "/ezstream-video.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	test_stream = stream_create(CFG_DEFAULT);
	ck_assert_int_eq(stream_configure(test_stream), 0);
	stream_destroy(&test_stream);
	ck_assert_int_eq(cfg_file_reload(), 0);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad2.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad3.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad4.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad5.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad6.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-bad7.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
	ck_assert_int_eq(cfg_set_program_config_file(SRCDIR "/config-nonexistent.xml",
	    NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), -1);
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
	ck_assert_int_eq(cfg_set_program_config_file(UNKNOWN_XML, NULL), 0);
	ck_assert_int_eq(cfg_file_reload(), 0);
	ck_assert_uint_eq(num_unknown_msgs,
	    sizeof(expected) / sizeof(expected[0]));
	for (i = 0; i < num_unknown_msgs; i++)
		ck_assert_str_eq(unknown_msgs[i], expected[i]);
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
		{ cfg_stream_set_mountpoint, cfg_stream_get_mountpoint },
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
