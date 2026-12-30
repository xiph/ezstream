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

#include "seccomp.h"
#include "seccomp_private.h"

#ifdef SECCOMP_ARCH
# include <linux/audit.h>
# include <linux/filter.h>
# include <linux/seccomp.h>
# include <sys/prctl.h>
# include <sys/syscall.h>
# include <sys/un.h>

# include <errno.h>
# include <fcntl.h>
# include <stddef.h>
# include <stdint.h>
# include <string.h>
# include <syslog.h>
# include <unistd.h>

# define SECCOMP_NUM(array)	(sizeof(array) / sizeof((array)[0]))
# define SECCOMP_ALL_BITS	0xffffffffU
# define SECCOMP_X32_BIT	0x40000000U
# define SECCOMP_MAX_RULES	(4 + SECCOMP_NUM(seccomp_signals))
# define SECCOMP_MAX_LEN	(7 + 2 * SECCOMP_NUM(seccomp_refused) + \
				    6 * SECCOMP_MAX_RULES)

static const unsigned int	seccomp_refused[] = {
	SYS_execve,
	SYS_execveat,
	SYS_ptrace,
	SYS_fchmod,
	SYS_fchmodat,
	SYS_fchown,
	SYS_fchownat,
	SYS_truncate,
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
	SYS_chown32,
	SYS_fchown32,
	SYS_lchown32,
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
# ifdef SYS_pidfd_send_signal
	SYS_pidfd_send_signal,
# endif
	/* Their arguments are in memory, where the list can't see them. */
# ifdef SYS_io_uring_setup
	SYS_io_uring_setup,
# endif
# ifdef SYS_openat2
	SYS_openat2,
# endif
};

/* Their first argument says who gets the signal. */
static const unsigned int	seccomp_signals[] = {
	SYS_kill,
	SYS_tkill,
	SYS_tgkill,
	SYS_rt_sigqueueinfo,
	SYS_rt_tgsigqueueinfo
};

# ifndef EZ_TEST_HOOKS
static const
# endif
struct seccomp_libc	seccomp_libc = {
	connect,
	prctl
};

static void		seccomp_add_(struct sock_fprog *, unsigned int,
			    unsigned int, unsigned char, unsigned char);
static void		seccomp_load_(struct sock_fprog *, size_t);
static void		seccomp_refuse_(struct sock_fprog *);
static void		seccomp_refuse_unless_(struct sock_fprog *,
			    unsigned int, unsigned int, unsigned int,
			    unsigned int);
static unsigned int	seccomp_log_type_(void);

static void
seccomp_add_(struct sock_fprog *list, unsigned int code, unsigned int value,
    unsigned char skip_if_true, unsigned char skip_if_false)
{
	struct sock_filter	*next = &list->filter[list->len++];

	next->code = (unsigned short)code;
	next->jt = skip_if_true;
	next->jf = skip_if_false;
	next->k = value;
}

static void
seccomp_load_(struct sock_fprog *list, size_t offset)
{
	seccomp_add_(list, BPF_LD | BPF_W | BPF_ABS, (unsigned int)offset, 0,
	    0);
}

static void
seccomp_refuse_(struct sock_fprog *list)
{
	seccomp_add_(list, BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM, 0, 0);
}

/* The lower half of an argument comes first on all supported processors. */
static void
seccomp_refuse_unless_(struct sock_fprog *list, unsigned int call,
    unsigned int argument, unsigned int mask, unsigned int value)
{
	seccomp_load_(list, offsetof(struct seccomp_data, nr));
	seccomp_add_(list, BPF_JMP | BPF_JEQ | BPF_K, call, 0, 4);
	seccomp_load_(list, offsetof(struct seccomp_data, args) +
	    argument * sizeof(uint64_t));
	seccomp_add_(list, BPF_ALU | BPF_AND | BPF_K, mask, 0, 0);
	seccomp_add_(list, BPF_JMP | BPF_JEQ | BPF_K, value, 1, 0);
	seccomp_refuse_(list);
}

/* syslog(3) opens a new socket if its daemon has restarted. */
static unsigned int
seccomp_log_type_(void)
{
	struct sockaddr_un	log;
	const int		fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	int			is_stream;

	memset(&log, 0, sizeof(log));
	log.sun_family = AF_UNIX;
	(void)strlcpy(log.sun_path, _PATH_LOG, sizeof(log.sun_path));
	is_stream = 0 <= fd && 0 > seccomp_libc.connect(fd,
	    (struct sockaddr *)&log, sizeof(log)) && EPROTOTYPE == errno;
	(void)close(fd);

	return (is_stream ? SOCK_STREAM : SOCK_DGRAM);
}

/* As in PR_SET_SECCOMP(2): a kernel without it never looks at the list. */
int
seccomp_find(void)
{
	(void)seccomp_libc.prctl(PR_SET_SECCOMP,
	    (unsigned long)SECCOMP_MODE_FILTER, (void *)NULL, 0UL, 0UL);
	if (EINVAL == errno)
		return (0);

	return (EFAULT == errno ? 1 : -1);
}

int
seccomp_confine(int may_connect, int may_signal)
{
	struct sock_filter	filter[SECCOMP_MAX_LEN];
	struct sock_fprog	list = { 0, filter };
	const int		found = seccomp_find();
	size_t			i;

	if (0 >= found)
		return (found);

	seccomp_load_(&list, offsetof(struct seccomp_data, arch));
	seccomp_add_(&list, BPF_JMP | BPF_JEQ | BPF_K, SECCOMP_ARCH, 1, 0);
	seccomp_refuse_(&list);
	seccomp_load_(&list, offsetof(struct seccomp_data, nr));
# ifdef __x86_64__
	seccomp_add_(&list, BPF_JMP | BPF_JGE | BPF_K, SECCOMP_X32_BIT, 0, 1);
	seccomp_refuse_(&list);
# endif
	for (i = 0; i < SECCOMP_NUM(seccomp_refused); i++) {
		seccomp_add_(&list, BPF_JMP | BPF_JEQ | BPF_K,
		    seccomp_refused[i], 0, 1);
		seccomp_refuse_(&list);
	}
# ifdef SYS_open
	seccomp_refuse_unless_(&list, SYS_open, 1, O_TRUNC, 0);
# endif
	seccomp_refuse_unless_(&list, SYS_openat, 2, O_TRUNC, 0);
	if (!may_connect) {
		seccomp_refuse_unless_(&list, SYS_socket, 0, SECCOMP_ALL_BITS,
		    AF_UNIX);
		seccomp_refuse_unless_(&list, SYS_socket, 1,
		    ~(unsigned int)(SOCK_CLOEXEC | SOCK_NONBLOCK),
		    seccomp_log_type_());
	}
	for (i = 0; !may_signal && i < SECCOMP_NUM(seccomp_signals); i++)
		seccomp_refuse_unless_(&list, seccomp_signals[i], 0,
		    SECCOMP_ALL_BITS, (unsigned int)getpid());
	seccomp_add_(&list, BPF_RET | BPF_K, SECCOMP_RET_ALLOW, 0, 0);

	if (0 > seccomp_libc.prctl(PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL) ||
	    0 > seccomp_libc.prctl(PR_SET_SECCOMP,
	    (unsigned long)SECCOMP_MODE_FILTER, &list, 0UL, 0UL))
		return (-1);

	return (1);
}
#else
int
seccomp_find(void)
{
	return (0);
}

int
seccomp_confine(int may_connect, int may_signal)
{
	(void)may_connect;
	(void)may_signal;

	return (0);
}
#endif /* SECCOMP_ARCH */
