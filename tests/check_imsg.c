#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/socket.h>

#include <check.h>
#include <fcntl.h>
#include <imsg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Suite * imsg_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

#define MANY	100

static struct imsgbuf	from, to;

START_TEST(test_imsg_message)
{
	struct imsg	msg;
	char		data[6];

	ck_assert_int_eq(imsg_compose(&from, 7, 8, 0, -1, "first", 6), 1);
	ck_assert_int_eq(imsg_compose(&from, 9, 0, 0, -1, NULL, 0), 1);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);

	ck_assert_int_eq(imsgbuf_read(&to), 1);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), 7);
	ck_assert_uint_eq(imsg_get_id(&msg), 8);
	ck_assert_uint_eq(imsg_get_len(&msg), 6);
	ck_assert_int_eq(imsg_get_data(&msg, data, sizeof(data)), 0);
	ck_assert_str_eq(data, "first");
	ck_assert_int_eq(imsg_get_fd(&msg), -1);
	imsg_free(&msg);

	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	ck_assert_uint_eq(imsg_get_type(&msg), 9);
	ck_assert_uint_eq(imsg_get_len(&msg), 0);
	imsg_free(&msg);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 0);
}
END_TEST

START_TEST(test_imsg_many)
{
	struct imsg	msg;
	uint32_t	i;

	for (i = 0; i < MANY; i++)
		ck_assert_int_eq(imsg_compose(&from, i, 0, 0, -1, NULL, 0), 1);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);

	for (i = 0; i < MANY; i++) {
		while (0 == imsgbuf_get(&to, &msg))
			ck_assert_int_eq(imsgbuf_read(&to), 1);
		ck_assert_uint_eq(imsg_get_type(&msg), i);
		imsg_free(&msg);
	}
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 0);
}
END_TEST

START_TEST(test_imsg_descriptor)
{
	struct imsg	msg;
	int		fds[2], fd;
	char		c = 0;

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(imsg_compose(&from, 1, 0, 0, fds[0], NULL, 0), 1);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);
	ck_assert_int_eq(fcntl(fds[0], F_GETFD), -1);

	ck_assert_int_eq(imsgbuf_read(&to), 1);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	fd = imsg_get_fd(&msg);
	ck_assert_int_ge(fd, 0);
	imsg_free(&msg);

	ck_assert_int_eq(write(fds[1], "x", 1), 1);
	ck_assert_int_eq(close(fds[1]), 0);
	ck_assert_int_eq(read(fd, &c, 1), 1);
	ck_assert_int_eq(c, 'x');
	ck_assert_int_eq(read(fd, &c, 1), 0);
	ck_assert_int_eq(close(fd), 0);
}
END_TEST

START_TEST(test_imsg_end)
{
	struct imsg	msg;

	ck_assert_int_eq(imsg_compose(&from, 1, 0, 0, -1, NULL, 0), 1);
	ck_assert_int_eq(imsgbuf_flush(&from), 0);
	ck_assert_int_eq(shutdown(from.fd, SHUT_WR), 0);

	ck_assert_int_eq(imsgbuf_read(&to), 1);
	ck_assert_int_eq(imsgbuf_get(&to, &msg), 1);
	imsg_free(&msg);
	ck_assert_int_eq(imsgbuf_read(&to), 0);
}
END_TEST

Suite *
imsg_suite(void)
{
	Suite	*s;
	TCase	*tc_imsg;

	s = suite_create("Imsg");

	tc_imsg = tcase_create("Imsg");
	tcase_add_checked_fixture(tc_imsg, setup_checked, teardown_checked);
	tcase_add_test(tc_imsg, test_imsg_message);
	tcase_add_test(tc_imsg, test_imsg_many);
	tcase_add_test(tc_imsg, test_imsg_descriptor);
	tcase_add_test(tc_imsg, test_imsg_end);
	suite_add_tcase(s, tc_imsg);

	return (s);
}

void
setup_checked(void)
{
	int	fds[2];

	if (0 > socketpair(AF_UNIX, SOCK_STREAM, 0, fds) ||
	    0 > imsgbuf_init(&from, fds[0]) ||
	    0 > imsgbuf_init(&to, fds[1]))
		ck_abort_msg("setup_checked failed");
	imsgbuf_allow_fdpass(&from);
	imsgbuf_allow_fdpass(&to);
}

void
teardown_checked(void)
{
	imsgbuf_clear(&from);
	imsgbuf_clear(&to);
	(void)close(from.fd);
	(void)close(to.fd);
}

int
main(void)
{
	unsigned int	 num_failed;
	Suite		*s;
	SRunner 	*sr;

	s = imsg_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = (unsigned int)srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
