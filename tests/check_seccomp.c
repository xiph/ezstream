/*
 * Copyright (C) 2026        Moritz Grimm <mgrimm@mrsserver.net>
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

#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "seccomp.h"
#include "seccomp_private.h"

#include "hooks.h"

#ifdef SECCOMP_ARCH
# include <linux/audit.h>
# include <linux/filter.h>
# include <linux/seccomp.h>
# include <sys/prctl.h>
# include <sys/syscall.h>
#endif

Suite * seccomp_suite(void);
void	setup_checked(void);

#ifdef SECCOMP_ARCH
# define MAX_FILTER	256
# define REFUSED	(SECCOMP_RET_ERRNO | EPERM)

static int		prctl_(int, ...);
static int		connect_(int, const struct sockaddr *, socklen_t);
static uint32_t 	ask_(uint32_t, long, uint64_t, uint64_t, uint64_t);
static uint32_t 	call_(long, uint64_t, uint64_t, uint64_t);

static struct {
	int			query_error, failing, error, no_new_privs;
	int			log_error, num_connects;
	unsigned short		len;
	struct sock_filter	filter[MAX_FILTER];
}	kernel;

/* Records the list instead of applying it. */
static int
prctl_(int option, ...)
{
	const struct sock_fprog *program;
	va_list 		 ap;
	int			 ret = 0;

	va_start(ap, option);
	if (PR_SET_NO_NEW_PRIVS == option) {
		ck_assert_uint_eq(va_arg(ap, unsigned long), 1);
		ck_assert_uint_eq(va_arg(ap, unsigned long), 0);
		kernel.no_new_privs = 1;
	} else {
		ck_assert_int_eq(option, PR_SET_SECCOMP);
		ck_assert_uint_eq(va_arg(ap, unsigned long),
		    SECCOMP_MODE_FILTER);
		program = va_arg(ap, const struct sock_fprog *);
		if (NULL == program) {
			va_end(ap);
			errno = kernel.query_error;
			return (-1);
		}
		ck_assert_int_eq(kernel.no_new_privs, 1);
		ck_assert_uint_le(program->len, MAX_FILTER);
		kernel.len = program->len;
		memcpy(kernel.filter, program->filter,
		    program->len * sizeof(*program->filter));
	}
	ck_assert_uint_eq(va_arg(ap, unsigned long), 0);
	ck_assert_uint_eq(va_arg(ap, unsigned long), 0);
	va_end(ap);
	if (option == kernel.failing) {
		errno = kernel.error;
		ret = -1;
	}

	return (ret);
}

static int
connect_(int fd, const struct sockaddr *address, socklen_t len)
{
	struct sockaddr_un	un;
	socklen_t		type_len = sizeof(int);
	int			type;

	kernel.num_connects++;
	ck_assert_uint_eq(len, sizeof(un));
	memcpy(&un, address, sizeof(un));
	ck_assert_int_eq(un.sun_family, AF_UNIX);
	ck_assert_str_eq(un.sun_path, "/dev/log");
	ck_assert_int_eq(getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len),
	    0);
	ck_assert_int_eq(type, SOCK_DGRAM);
	/* What errno says after a success means nothing. */
	errno = 0 == kernel.log_error ? EPROTOTYPE : kernel.log_error;

	return (0 == kernel.log_error ? 0 : -1);
}

/* What the kernel would do with a call, by the list that it got. */
static uint32_t
ask_(uint32_t arch, long call, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
	struct seccomp_data		 data;
	const struct sock_filter	*f;
	uint32_t			 a = 0;
	unsigned int			 pc;
	int				 is_true;

	memset(&data, 0, sizeof(data));
	data.nr = (int)call;
	data.arch = arch;
	data.args[0] = arg0;
	data.args[1] = arg1;
	data.args[2] = arg2;
	for (pc = 0; pc < kernel.len; pc++) {
		f = &kernel.filter[pc];
		switch (f->code) {
		case BPF_LD | BPF_W | BPF_ABS:
			ck_assert_uint_le(f->k + sizeof(a), sizeof(data));
			memcpy(&a, (const char *)&data + f->k, sizeof(a));
			break;
		case BPF_ALU | BPF_AND | BPF_K:
			a &= f->k;
			break;
		case BPF_JMP | BPF_JEQ | BPF_K:
			is_true = a == f->k;
			pc += is_true ? f->jt : f->jf;
			break;
		case BPF_JMP | BPF_JGE | BPF_K:
			is_true = a >= f->k;
			pc += is_true ? f->jt : f->jf;
			break;
		case BPF_RET | BPF_K:
			return (f->k);
		default:
			ck_abort_msg("unknown code %u", f->code);
		}
	}
	ck_abort_msg("the list has no end");

	return (0);
}

static uint32_t
call_(long call, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
	return (ask_(SECCOMP_ARCH, call, arg0, arg1, arg2));
}

static const long	refused[] = {
	SYS_execve, SYS_execveat, SYS_ptrace, SYS_fchmod, SYS_fchmodat,
	SYS_fchown, SYS_fchownat, SYS_truncate,
# ifdef SYS_chmod
	SYS_chmod,
# endif
# ifdef SYS_chown
	SYS_chown,
# endif
# ifdef SYS_lchown
	SYS_lchown,
# endif
# ifdef SYS_chown32
	SYS_chown32, SYS_fchown32, SYS_lchown32,
# endif
# ifdef SYS_creat
	SYS_creat,
# endif
# ifdef SYS_truncate64
	SYS_truncate64,
# endif
# ifdef SYS_fchmodat2
	SYS_fchmodat2,
# endif
# ifdef SYS_io_uring_setup
	SYS_io_uring_setup,
# endif
# ifdef SYS_openat2
	SYS_openat2,
# endif
# ifdef SYS_pidfd_send_signal
	SYS_pidfd_send_signal,
# endif
};
# define NUM_REFUSED	(int)(sizeof(refused) / sizeof(refused[0]))

START_TEST(test_seccomp_refused)
{
	const int	fd = hooks_next_fd();

	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	ck_assert_uint_eq(call_(refused[_i], 0, 0, 0), REFUSED);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST

START_TEST(test_seccomp_allowed)
{
	static const long	allowed[] = {
		SYS_read, SYS_write, SYS_close, SYS_munmap, SYS_brk,
		SYS_exit_group, SYS_rt_sigaction, SYS_connect, SYS_sendto,
		SYS_sendmsg, SYS_recvmsg, SYS_ppoll, SYS_socketpair
	};
	size_t			i;

	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++)
		ck_assert_uint_eq(call_(allowed[i], 1, 1, 1),
		    SECCOMP_RET_ALLOW);
}
END_TEST

/* The same calls by the numbers of another processor. */
START_TEST(test_seccomp_other_numbers)
{
	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	ck_assert_uint_eq(ask_(AUDIT_ARCH_S390, SYS_read, 0, 0, 0), REFUSED);
# ifdef __x86_64__
	ck_assert_uint_eq(call_(0x40000000 | SYS_read, 0, 0, 0), REFUSED);
	ck_assert_uint_eq(call_(0x40000000 | 520, 0, 0, 0), REFUSED);
# endif
}
END_TEST

START_TEST(test_seccomp_open)
{
	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	ck_assert_uint_eq(call_(SYS_openat, (uint64_t)AT_FDCWD, 0, O_RDWR),
	    SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(SYS_openat, O_TRUNC, O_TRUNC,
	    O_RDONLY | O_CLOEXEC), SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(SYS_openat, 0, 0, O_TRUNC), REFUSED);
	ck_assert_uint_eq(call_(SYS_openat, 0, 0, O_RDONLY | O_TRUNC |
	    O_CLOEXEC), REFUSED);
# ifdef SYS_open
	ck_assert_uint_eq(call_(SYS_open, O_TRUNC, O_RDWR, O_TRUNC),
	    SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(SYS_open, 0, O_RDONLY | O_TRUNC, 0), REFUSED);
# endif
}
END_TEST

START_TEST(test_seccomp_sockets)
{
	static const struct {
		int	error;
		int	type;
	}	logs[] = {
		{ 0, SOCK_DGRAM },
		{ ENOENT, SOCK_DGRAM },
		{ EPROTOTYPE, SOCK_STREAM }
	};
	int	type;

	kernel.log_error = logs[_i].error;
	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	for (type = SOCK_STREAM; type <= SOCK_SEQPACKET; type++) {
		ck_assert_uint_eq(call_(SYS_socket, AF_UNIX, (uint64_t)type,
		    0), type == logs[_i].type ? SECCOMP_RET_ALLOW : REFUSED);
		ck_assert_uint_eq(call_(SYS_socket, AF_UNIX, (uint64_t)type |
		    SOCK_CLOEXEC | SOCK_NONBLOCK, 0), type == logs[_i].type ?
		    SECCOMP_RET_ALLOW : REFUSED);
		ck_assert_uint_eq(call_(SYS_socket, AF_INET, (uint64_t)type,
		    0), REFUSED);
		ck_assert_uint_eq(call_(SYS_socket, AF_INET6, (uint64_t)type,
		    0), REFUSED);
	}
	ck_assert_uint_eq(call_(SYS_socket, AF_UNIX,
	    (uint64_t)logs[_i].type | 0x10, 0), REFUSED);
}
END_TEST

START_TEST(test_seccomp_connects)
{
	static const uint64_t	families[] = {
		AF_UNIX, AF_INET, AF_INET6, AF_NETLINK
	};
	size_t			i;

	ck_assert_int_eq(seccomp_confine(1, 0), 1);
	for (i = 0; i < sizeof(families) / sizeof(families[0]); i++) {
		ck_assert_uint_eq(call_(SYS_socket, families[i], SOCK_STREAM,
		    0), SECCOMP_RET_ALLOW);
		ck_assert_uint_eq(call_(SYS_socket, families[i], SOCK_DGRAM,
		    0), SECCOMP_RET_ALLOW);
	}
	ck_assert_int_eq(kernel.num_connects, 0);
	ck_assert_uint_eq(call_(SYS_execve, 0, 0, 0), REFUSED);
	ck_assert_uint_eq(call_(SYS_kill, (uint64_t)getpid() + 1, 0, 0),
	    REFUSED);
}
END_TEST

/* Without a descriptor, nobody can ask which kind of socket the log has. */
START_TEST(test_seccomp_no_socket)
{
	struct rlimit	limit, none;

	kernel.log_error = EPROTOTYPE;
	ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &limit), 0);
	none = limit;
	none.rlim_cur = (rlim_t)hooks_next_fd();
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &none), 0);
	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &limit), 0);
	ck_assert_int_eq(kernel.num_connects, 0);
	ck_assert_uint_eq(call_(SYS_socket, AF_UNIX, SOCK_DGRAM, 0),
	    SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(SYS_socket, AF_UNIX, SOCK_STREAM, 0),
	    REFUSED);
}
END_TEST

static const long	signals[] = {
	SYS_kill, SYS_tkill, SYS_tgkill, SYS_rt_sigqueueinfo,
	SYS_rt_tgsigqueueinfo
};
# define NUM_SIGNALS	(int)(sizeof(signals) / sizeof(signals[0]))

START_TEST(test_seccomp_signals)
{
	const uint64_t	self = (uint64_t)getpid();

	ck_assert_int_eq(seccomp_confine(0, 0), 1);
	ck_assert_uint_eq(call_(signals[_i], self, SIGABRT, SIGABRT),
	    SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(signals[_i], self + 1, self, self), REFUSED);
	ck_assert_uint_eq(call_(signals[_i], 0, 0, 0), REFUSED);
	ck_assert_uint_eq(call_(signals[_i], (uint64_t)-1, 0, 0), REFUSED);
}
END_TEST

START_TEST(test_seccomp_signals_to_others)
{
	ck_assert_int_eq(seccomp_confine(0, 1), 1);
	ck_assert_uint_eq(call_(signals[_i], (uint64_t)getpid() + 1, 0, 0),
	    SECCOMP_RET_ALLOW);
	ck_assert_uint_eq(call_(SYS_execve, 0, 0, 0), REFUSED);
	ck_assert_uint_eq(call_(SYS_openat, 0, 0, O_TRUNC), REFUSED);
	ck_assert_uint_eq(call_(SYS_socket, AF_INET, SOCK_STREAM, 0),
	    REFUSED);
	ck_assert_uint_eq(call_(SYS_socket, AF_UNIX, SOCK_DGRAM, 0),
	    SECCOMP_RET_ALLOW);
}
END_TEST

START_TEST(test_seccomp_missing)
{
	kernel.query_error = EINVAL;
	ck_assert_int_eq(seccomp_confine(0, 0), 0);
	ck_assert_int_eq(kernel.no_new_privs, 0);
	ck_assert_uint_eq(kernel.len, 0);
}
END_TEST

START_TEST(test_seccomp_query_failed)
{
	kernel.query_error = EPERM;
	ck_assert_int_eq(seccomp_confine(0, 0), -1);
	ck_assert_int_eq(errno, EPERM);
	ck_assert_uint_eq(kernel.len, 0);
}
END_TEST

START_TEST(test_seccomp_failed)
{
	const int	fd = hooks_next_fd();

	kernel.failing = _i ? PR_SET_SECCOMP : PR_SET_NO_NEW_PRIVS;
	kernel.error = EINVAL;
	ck_assert_int_eq(seccomp_confine(0, 0), -1);
	ck_assert_int_eq(errno, EINVAL);
	ck_assert_int_eq(hooks_next_fd(), fd);
}
END_TEST
#else
START_TEST(test_seccomp_not_built)
{
	ck_assert_int_eq(seccomp_confine(0, 0), 0);
}
END_TEST
#endif /* SECCOMP_ARCH */

Suite *
seccomp_suite(void)
{
	Suite	*s;
	TCase	*tc_seccomp;

	s = suite_create("Seccomp");

	tc_seccomp = tcase_create("Seccomp");
	tcase_add_checked_fixture(tc_seccomp, setup_checked, NULL);
#ifdef SECCOMP_ARCH
	tcase_add_loop_test(tc_seccomp, test_seccomp_refused, 0, NUM_REFUSED);
	tcase_add_test(tc_seccomp, test_seccomp_allowed);
	tcase_add_test(tc_seccomp, test_seccomp_other_numbers);
	tcase_add_test(tc_seccomp, test_seccomp_open);
	tcase_add_loop_test(tc_seccomp, test_seccomp_sockets, 0, 3);
	tcase_add_test(tc_seccomp, test_seccomp_connects);
	tcase_add_test(tc_seccomp, test_seccomp_no_socket);
	tcase_add_loop_test(tc_seccomp, test_seccomp_signals, 0, NUM_SIGNALS);
	tcase_add_loop_test(tc_seccomp, test_seccomp_signals_to_others, 0,
	    NUM_SIGNALS);
	tcase_add_test(tc_seccomp, test_seccomp_missing);
	tcase_add_test(tc_seccomp, test_seccomp_query_failed);
	tcase_add_loop_test(tc_seccomp, test_seccomp_failed, 0, 2);
#else
	tcase_add_test(tc_seccomp, test_seccomp_not_built);
#endif
	suite_add_tcase(s, tc_seccomp);

	return (s);
}

void
setup_checked(void)
{
#ifdef SECCOMP_ARCH
	memset(&kernel, 0, sizeof(kernel));
	kernel.query_error = EFAULT;
	kernel.failing = -1;
	seccomp_libc.prctl = prctl_;
	seccomp_libc.connect = connect_;
#endif
}

int
main(void)
{
	int	 num_failed;
	SRunner	*sr;

	sr = srunner_create(seccomp_suite());

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
