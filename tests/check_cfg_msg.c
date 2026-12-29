#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>
#include <sys/wait.h>

#include <check.h>
#include <errno.h>
#include <imsg.h>
#include <netdb.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_msg.h"
#include "cfg_msg_private.h"
#include "log.h"
#include "xalloc.h"

#include "hooks.h"

#define DATA_MAX	(MAX_IMSGSIZE - IMSG_HEADER_SIZE)

Suite * cfg_msg_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static int	receive_one_(uint32_t, uint32_t, const void *, size_t);
static int	receive_all_(void);
static void	configure_stream_(const char *, const char *, const char *,
		    const char *);
static void	configure_(void);
static int	fail_compose_(struct imsgbuf *, uint32_t, uint32_t, pid_t, int,
		    const void *, size_t);

static struct imsgbuf	from, to;

static int
receive_one_(uint32_t type, uint32_t id, const void *data, size_t len)
{
	struct imsg	msg;
	int		ret;

	ck_assert_int_eq(imsg_compose(&from, type, id, 0, -1, data, len), 1);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);
	ck_assert_int_eq(imsgbuf_read(&to), 1);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	ret = cfg_msg_receive(&msg);
	imsg_free(&msg);

	return (ret);
}

/* What was composed has to fit into the socket. */
static int
receive_all_(void)
{
	struct imsg	msg;
	int		ret = 0;

	ck_assert_int_eq(imsgbuf_flush(&from), 0);
	ck_assert_int_eq(shutdown(from.fd, SHUT_WR), 0);
	ck_assert_int_eq(cfg_init(), 0);
	while (1 == imsgbuf_read(&to)) {
		while (1 == imsgbuf_get(&to, &msg)) {
			ck_assert_int_eq(ret, 0);
			ret = cfg_msg_receive(&msg);
			imsg_free(&msg);
		}
	}

	return (ret);
}

static void
configure_stream_(const char *name, const char *server, const char *intake,
    const char *encoder)
{
	cfg_stream_list_t	streams = cfg_get_streams();
	cfg_stream_t		s = cfg_stream_list_get(streams, name);

	ck_assert_int_eq(cfg_stream_set_mountpoint(s, streams, name, NULL),
	    0);
	if (NULL != server)
		ck_assert_int_eq(cfg_stream_set_server(s, streams, server,
		    NULL), 0);
	if (NULL != intake)
		ck_assert_int_eq(cfg_stream_set_intake(s, streams, intake,
		    NULL), 0);
	if (NULL != encoder)
		ck_assert_int_eq(cfg_stream_set_encoder(s, streams, encoder,
		    NULL), 0);
}

static void
configure_(void)
{
	const char	*const names[] = { "A", "B", "C", CFG_DEFAULT };
	cfg_encoder_t	 e;
	size_t		 i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		ck_assert_int_eq(cfg_server_set_password(cfg_server_list_get(
		    cfg_get_servers(), names[i]), cfg_get_servers(), names[i],
		    NULL), 0);
		ck_assert_int_eq(cfg_intake_set_filename(cfg_intake_list_get(
		    cfg_get_intakes(), names[i]), cfg_get_intakes(), names[i],
		    NULL), 0);
		e = cfg_encoder_list_get(cfg_get_encoders(), names[i]);
		ck_assert_int_eq(cfg_encoder_set_program(e,
		    cfg_get_encoders(), names[i], NULL), 0);
		ck_assert_int_eq(cfg_encoder_add_match(e, cfg_get_encoders(),
		    ".ext", NULL), 0);
	}
	ck_assert_ptr_ne(cfg_decoder_list_get(cfg_get_decoders(), "D"), NULL);
	ck_assert_int_eq(cfg_set_metadata_format_str("format", NULL), 0);
	configure_stream_("one", "a", "a", "a");
	configure_stream_("two", "b", "a", "b");
	configure_stream_("three", "c", "c", "c");
	configure_stream_("plain", NULL, NULL, NULL);
	configure_stream_("lost", "x", "x", "x");
}

static int
fail_compose_(struct imsgbuf *buf, uint32_t type, uint32_t id, pid_t pid,
    int fd, const void *data, size_t len)
{
	(void)buf;
	(void)type;
	(void)id;
	(void)pid;
	(void)fd;
	(void)data;
	(void)len;
	errno = ENOMEM;

	return (-1);
}

START_TEST(test_cfg_msg_nothing_set)
{
	ck_assert_int_eq(hooks_exchange_settings(), 1);

	ck_assert_uint_eq(cfg_decoder_list_nentries(cfg_get_decoders()), 0);
	ck_assert_uint_eq(cfg_encoder_list_nentries(cfg_get_encoders()), 0);
	ck_assert_uint_eq(cfg_intake_list_nentries(cfg_get_intakes()), 0);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);
	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), 0);
	ck_assert_ptr_eq(cfg_get_metadata_program(), NULL);
	ck_assert_ptr_eq(cfg_get_metadata_format_str(), NULL);
	ck_assert_int_eq(cfg_get_metadata_refresh_interval(), -1);
}
END_TEST

START_TEST(test_cfg_msg_program)
{
	struct imsg	msg;

	ck_assert_int_eq(cfg_set_program_quiet_stderr(1, NULL), 0);
	ck_assert_int_eq(cfg_set_program_rtstatus_output(1, NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(3, NULL), 0);
	cfg_msg_compose_program(&from);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);
	ck_assert_int_eq(cfg_set_program_quiet_stderr(0, NULL), 0);
	ck_assert_int_eq(cfg_set_program_rtstatus_output(0, NULL), 0);
	ck_assert_int_eq(cfg_set_program_verbosity(0, NULL), 0);

	ck_assert_int_eq(shutdown(from.fd, SHUT_WR), 0);
	while (1 == imsgbuf_read(&to)) {
		while (1 == imsgbuf_get(&to, &msg)) {
			ck_assert_int_eq(cfg_msg_receive(&msg), 0);
			imsg_free(&msg);
		}
	}
	ck_assert_int_eq(cfg_get_program_quiet_stderr(), 1);
	ck_assert_int_eq(cfg_get_program_rtstatus_output(), 1);
	ck_assert_uint_eq(cfg_get_program_verbosity(), 3);
	(void)cfg_set_program_verbosity(0, NULL);
}
END_TEST

START_TEST(test_cfg_msg_intake)
{
	const char	*const names[] = { "one", "two" };
	cfg_encoder_t	 e;
	cfg_intake_t	 i;
	cfg_stream_t	 s;

	configure_();
	cfg_msg_compose_intake(&from, names, 2);
	ck_assert_int_eq(receive_all_(), 1);

	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);
	ck_assert_uint_eq(cfg_decoder_list_nentries(cfg_get_decoders()), 0);
	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), 2);
	s = cfg_stream_list_find(cfg_get_streams(), "one");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_str_eq(cfg_stream_get_encoder(s), "a");
	s = cfg_stream_list_find(cfg_get_streams(), "two");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_str_eq(cfg_stream_get_encoder(s), "b");
	ck_assert_uint_eq(cfg_encoder_list_nentries(cfg_get_encoders()), 2);
	e = cfg_encoder_list_find(cfg_get_encoders(), "A");
	ck_assert_ptr_ne(e, NULL);
	ck_assert_str_eq(cfg_encoder_get_program(e), "A");
	ck_assert(cfg_encoder_extsupport(e, ".ext"));
	ck_assert_ptr_ne(cfg_encoder_list_find(cfg_get_encoders(), "B"),
	    NULL);
	ck_assert_uint_eq(cfg_intake_list_nentries(cfg_get_intakes()), 1);
	i = cfg_intake_list_find(cfg_get_intakes(), "A");
	ck_assert_ptr_ne(i, NULL);
	ck_assert_str_eq(cfg_intake_get_filename(i), "A");
	ck_assert_str_eq(cfg_get_metadata_format_str(), "format");
}
END_TEST

START_TEST(test_cfg_msg_stream)
{
	cfg_encoder_t	e;
	cfg_server_t	s;
	cfg_stream_t	st;

	configure_();
	cfg_msg_compose_stream(&from, "two");
	ck_assert_int_eq(receive_all_(), 1);

	ck_assert_uint_eq(cfg_decoder_list_nentries(cfg_get_decoders()), 0);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 1);
	s = cfg_server_list_find(cfg_get_servers(), "B");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_str_eq(cfg_server_get_password(s), "B");
	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), 1);
	st = cfg_stream_list_find(cfg_get_streams(), "two");
	ck_assert_ptr_ne(st, NULL);
	ck_assert_str_eq(cfg_stream_get_mountpoint(st), "two");
	ck_assert_uint_eq(cfg_encoder_list_nentries(cfg_get_encoders()), 1);
	e = cfg_encoder_list_find(cfg_get_encoders(), "B");
	ck_assert_ptr_ne(e, NULL);
	ck_assert_str_eq(cfg_encoder_get_program(e), "B");
	ck_assert_uint_eq(cfg_intake_list_nentries(cfg_get_intakes()), 1);
	ck_assert_ptr_ne(cfg_intake_list_find(cfg_get_intakes(), "A"), NULL);
	ck_assert_str_eq(cfg_get_metadata_format_str(), "format");
}
END_TEST

START_TEST(test_cfg_msg_stream_defaults)
{
	configure_();
	cfg_msg_compose_stream(&from, "plain");
	ck_assert_int_eq(receive_all_(), 1);

	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), 1);
	ck_assert_ptr_ne(cfg_stream_list_find(cfg_get_streams(), "plain"),
	    NULL);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 1);
	ck_assert_ptr_ne(cfg_server_list_find(cfg_get_servers(), CFG_DEFAULT),
	    NULL);
	ck_assert_uint_eq(cfg_intake_list_nentries(cfg_get_intakes()), 1);
	ck_assert_ptr_ne(cfg_intake_list_find(cfg_get_intakes(), CFG_DEFAULT),
	    NULL);
	ck_assert_uint_eq(cfg_encoder_list_nentries(cfg_get_encoders()), 0);
}
END_TEST

START_TEST(test_cfg_msg_unconfigured)
{
	const char	*const lost[] = { "lost" }, *const none[] = { "none" };
	size_t		 num;

	configure_();
	switch (_i) {
	case 0:
		cfg_msg_compose_intake(&from, lost, 1);
		break;
	case 1:
		cfg_msg_compose_stream(&from, lost[0]);
		break;
	case 2:
		cfg_msg_compose_intake(&from, none, 1);
		break;
	default:
		cfg_msg_compose_stream(&from, none[0]);
		break;
	}
	ck_assert_int_eq(receive_all_(), 1);

	num = 2 > _i ? 1 : 0;
	ck_assert_uint_eq(cfg_stream_list_nentries(cfg_get_streams()), num);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);
	ck_assert_uint_eq(cfg_intake_list_nentries(cfg_get_intakes()), 0);
	ck_assert_uint_eq(cfg_encoder_list_nentries(cfg_get_encoders()), 0);
	ck_assert_str_eq(cfg_get_metadata_format_str(), "format");
}
END_TEST

START_TEST(test_cfg_msg_unset_values)
{
	cfg_server_t	s;
	cfg_stream_t	st;

	ck_assert_ptr_ne(cfg_server_list_get(cfg_get_servers(), "s"), NULL);
	ck_assert_ptr_ne(cfg_stream_list_get(cfg_get_streams(), "st"), NULL);

	ck_assert_int_eq(hooks_exchange_settings(), 1);

	s = cfg_server_list_find(cfg_get_servers(), "s");
	ck_assert_ptr_ne(s, NULL);
	ck_assert_ptr_eq(cfg_server_get_hostname(s), NULL);
	ck_assert_ptr_eq(cfg_server_get_password(s), NULL);
	st = cfg_stream_list_find(cfg_get_streams(), "st");
	ck_assert_ptr_ne(st, NULL);
	ck_assert_ptr_eq(cfg_stream_get_mountpoint(st), NULL);
	ck_assert_ptr_eq(cfg_stream_get_encoder(st), NULL);
}
END_TEST

START_TEST(test_cfg_msg_long_values)
{
	const size_t	 lengths[] = {
		DATA_MAX - 2, DATA_MAX - 1, DATA_MAX, 2 * DATA_MAX - 1,
		5 * DATA_MAX + 7
	};
	char		*value;
	size_t		 i, j;

	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		value = xmalloc(lengths[i] + 1);
		for (j = 0; j < lengths[i]; j++)
			value[j] = (char)('a' + j % 23);
		value[j] = '\0';
		ck_assert_int_eq(cfg_set_metadata_format_str(value, NULL), 0);

		ck_assert_int_eq(hooks_exchange_settings(), 1);

		ck_assert_ptr_ne(cfg_get_metadata_format_str(), NULL);
		ck_assert_uint_eq(strlen(cfg_get_metadata_format_str()),
		    lengths[i]);
		ck_assert(0 == strcmp(cfg_get_metadata_format_str(), value));
		xfree(value);
	}
}
END_TEST

START_TEST(test_cfg_msg_invalid)
{
	const char	name[] = "name", open[] = { 'o', 'p', 'e', 'n' };
	char		host[NI_MAXHOST + 1];
	const int	number = 1;
	const uint32_t	protocol = 0, hostname = 1, mountpoint = 0;
	const uint32_t	num_fields = 11;

	memset(host, 'h', sizeof(host));
	host[sizeof(host) - 1] = '\0';

	ck_assert_int_eq(receive_one_(CFG_MSG_DONE + 1, 0, name,
	    sizeof(name)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, 0, &number,
	    sizeof(number)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_EXT, 0, name, sizeof(name)), -1);

	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, NULL, 0), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, open,
	    sizeof(open)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, "", 1), -1);
	ck_assert_uint_eq(cfg_server_list_nentries(cfg_get_servers()), 0);

	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, protocol, &number,
	    sizeof(number) - 1), -1);

	/* An invalid message ends the block. */
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, protocol, &number,
	    sizeof(number)), -1);

	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, hostname, open,
	    sizeof(open)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, hostname, host,
	    sizeof(host)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, num_fields, &number,
	    sizeof(number)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_EXT, 0, name, sizeof(name)), -1);
	ck_assert_ptr_eq(cfg_server_get_hostname(
	    cfg_server_list_find(cfg_get_servers(), name)), NULL);

	ck_assert_int_eq(receive_one_(CFG_MSG_STREAM, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, mountpoint, open,
	    sizeof(open)), -1);
	ck_assert_ptr_eq(cfg_stream_get_mountpoint(
	    cfg_stream_list_find(cfg_get_streams(), name)), NULL);

	ck_assert_int_eq(receive_one_(CFG_MSG_DECODER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_EXT, 0, open, sizeof(open)), -1);
	ck_assert_int_eq(receive_one_(CFG_MSG_DECODER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_EXT, 0, "", 1), -1);
	ck_assert_ptr_eq(cfg_decoder_list_findext(cfg_get_decoders(), ""),
	    NULL);
}
END_TEST

START_TEST(test_cfg_msg_largest_values)
{
	const char	name[] = "name";
	char		host[NI_MAXHOST];
	const uint32_t	hostname = 1;
	cfg_server_t	s;

	memset(host, 'h', sizeof(host));
	host[sizeof(host) - 1] = '\0';

	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, hostname, host,
	    sizeof(host)), 0);
	s = cfg_server_list_find(cfg_get_servers(), name);
	ck_assert_ptr_ne(s, NULL);
	ck_assert_str_eq(cfg_server_get_hostname(s), host);
}
END_TEST

START_TEST(test_cfg_msg_value_replaced)
{
	const char	name[] = "name", first[] = "/a", second[] = "/b";
	const uint32_t	mountpoint = 0;
	cfg_stream_t	st;

	ck_assert_int_eq(receive_one_(CFG_MSG_STREAM, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, mountpoint, first,
	    sizeof(first)), 0);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, mountpoint, second,
	    sizeof(second)), 0);
	st = cfg_stream_list_find(cfg_get_streams(), name);
	ck_assert_ptr_ne(st, NULL);
	ck_assert_str_eq(cfg_stream_get_mountpoint(st), second);
}
END_TEST

START_TEST(test_cfg_msg_done_ends_block)
{
	const char	name[] = "name";
	const int	number = 1;

	ck_assert_int_eq(receive_one_(CFG_MSG_SERVER, 0, name, sizeof(name)),
	    0);
	ck_assert_int_eq(receive_one_(CFG_MSG_DONE, 0, NULL, 0), 1);
	ck_assert_int_eq(receive_one_(CFG_MSG_VALUE, 0, &number,
	    sizeof(number)), -1);
}
END_TEST

START_TEST(test_cfg_msg_compose_fails)
{
	pid_t	pid;
	int	status;

	pid = fork();
	ck_assert_int_ge(pid, 0);
	if (0 == pid) {
		cfg_msg_imsg.imsg_compose = fail_compose_;
		cfg_msg_compose(&from);
		_exit(0);
	}
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert(WIFEXITED(status));
	ck_assert_int_eq(WEXITSTATUS(status), 1);
}
END_TEST

Suite *
cfg_msg_suite(void)
{
	Suite	*s;
	TCase	*tc_msg;

	s = suite_create("CfgMsg");

	tc_msg = tcase_create("Messages");
	tcase_add_checked_fixture(tc_msg, setup_checked, teardown_checked);
	tcase_add_test(tc_msg, test_cfg_msg_nothing_set);
	tcase_add_test(tc_msg, test_cfg_msg_program);
	tcase_add_test(tc_msg, test_cfg_msg_intake);
	tcase_add_test(tc_msg, test_cfg_msg_stream);
	tcase_add_test(tc_msg, test_cfg_msg_stream_defaults);
	tcase_add_loop_test(tc_msg, test_cfg_msg_unconfigured, 0, 4);
	tcase_add_test(tc_msg, test_cfg_msg_unset_values);
	tcase_add_test(tc_msg, test_cfg_msg_long_values);
	tcase_add_test(tc_msg, test_cfg_msg_invalid);
	tcase_add_test(tc_msg, test_cfg_msg_largest_values);
	tcase_add_test(tc_msg, test_cfg_msg_value_replaced);
	tcase_add_test(tc_msg, test_cfg_msg_done_ends_block);
	tcase_add_test(tc_msg, test_cfg_msg_compose_fails);
	suite_add_tcase(s, tc_msg);

	return (s);
}

void
setup_checked(void)
{
	int	fds[2];

	if (0 < cfg_init() ||
	    0 < log_init("check_cfg_msg") ||
	    0 > socketpair(AF_UNIX, SOCK_STREAM, 0, fds) ||
	    0 > imsgbuf_init(&from, fds[0]) ||
	    0 > imsgbuf_init(&to, fds[1]))
		ck_abort_msg("setup_checked failed");
}

void
teardown_checked(void)
{
	imsgbuf_clear(&from);
	imsgbuf_clear(&to);
	(void)close(from.fd);
	(void)close(to.fd);
	log_exit();
	cfg_exit();
}

int
main(void)
{
	unsigned int	 num_failed;
	Suite		*s;
	SRunner 	*sr;

	s = cfg_msg_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = (unsigned int)srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
