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

#include <errno.h>

#include "landlock.h"
#include "landlock_private.h"

#ifdef HAVE_LANDLOCK
# include <sys/prctl.h>
# include <sys/stat.h>
# include <sys/syscall.h>

# include <fcntl.h>
# include <libgen.h>
# include <limits.h>
# include <stdint.h>
# include <stdlib.h>
# include <string.h>
# include <syslog.h>
# include <unistd.h>

/*
 * From linux/landlock.h, whose copy on the system may be older than the kernel
 * and then lacks what that can refuse.
 */
# define CREATE_RULESET_VERSION	(1U << 0)
# define RULE_PATH_BENEATH	1
# define RULE_NET_PORT		2
# define FS_ABI_1		((1ULL << 13) - 1)
# define FS_READ_FILE		(1ULL << 2)
# define FS_READ_DIR		(1ULL << 3)
# define FS_REFER		(1ULL << 13)
# define FS_TRUNCATE		(1ULL << 14)
# define FS_IOCTL_DEV		(1ULL << 15)
# define FS_RESOLVE_UNIX	(1ULL << 16)
# define NET_BIND_TCP		(1ULL << 0)
# define NET_CONNECT_TCP	(1ULL << 1)
# define NET_BIND_UDP		(1ULL << 2)
# define NET_CONNECT_SEND_UDP	(1ULL << 3)
# define SCOPE_ABSTRACT_UNIX	(1ULL << 0)
# define SCOPE_SIGNAL		(1ULL << 1)

struct landlock_ruleset {
	uint64_t	fs;
	uint64_t	net;
	uint64_t	scoped;
};

struct landlock_path_beneath {
	uint64_t	allowed;
	int32_t 	fd;
} __attribute__((packed));

struct landlock_net_port {
	uint64_t	allowed;
	uint64_t	port;
};

# define DNS_PORT	53

/* The sockets of nscd, Avahi, systemd-resolved and SSSD */
static const char *const	landlock_lookups[] = {
	"/run/nscd", "/run/avahi-daemon", "/run/systemd/resolve",
	"/var/lib/sss/pipes", NULL
};

static const struct {
	int			abi;
	struct landlock_ruleset adds;
}			landlock_abis[] = {
	{ 1, { FS_ABI_1, 0, 0 } },
	{ 2, { FS_REFER, 0, 0 } },
	{ 3, { FS_TRUNCATE, 0, 0 } },
	{ 4, { 0, NET_BIND_TCP | NET_CONNECT_TCP, 0 } },
	{ 5, { FS_IOCTL_DEV, 0, 0 } },
	{ 6, { 0, 0, SCOPE_ABSTRACT_UNIX | SCOPE_SIGNAL } },
	{ 9, { FS_RESOLVE_UNIX, 0, 0 } },
	{ 10, { 0, NET_BIND_UDP | NET_CONNECT_SEND_UDP, 0 } },
	{ INT_MAX, { 0, 0, 0 } }
};

# ifndef EZ_TEST_HOOKS
static const
# endif
struct landlock_libc	landlock_libc = {
	open,
	prctl,
	realpath,
	syscall
};

static void	landlock_handle_(struct landlock_ruleset *, int, int, int);
static int	landlock_allow_(int, const char *, uint64_t);
static int	landlock_allow_log_(int);
static int	landlock_allow_port_(int, uint64_t, uint64_t);
static int	landlock_allow_network_(int, const struct landlock_ruleset *,
		    const unsigned short []);
static int	landlock_apply_(int, const struct landlock_ruleset *,
		    const char *const [], const unsigned short []);

/* The kernel refuses a ruleset with rights that it doesn't know. */
static void
landlock_handle_(struct landlock_ruleset *handled, int abi, int may_read,
    int may_signal)
{
	int	i;

	handled->fs = handled->net = handled->scoped = 0;
	for (i = 0; landlock_abis[i].abi <= abi; i++) {
		handled->fs |= landlock_abis[i].adds.fs;
		handled->net |= landlock_abis[i].adds.net;
		handled->scoped |= landlock_abis[i].adds.scoped;
	}
	if (may_read)
		handled->fs &= ~(FS_READ_FILE | FS_READ_DIR);
	if (may_signal)
		handled->scoped &= ~SCOPE_SIGNAL;
}

/* What nobody can reach under its name needs no rule. */
static int
landlock_allow_(int ruleset, const char *path, uint64_t rights)
{
	struct landlock_path_beneath	rule;
	struct stat			st;
	long				ret;
	int				error;

	rule.fd = landlock_libc.open(path, O_PATH | O_CLOEXEC);
	if (0 > rule.fd)
		return (ENOENT == errno || ENOTDIR == errno ||
		    EACCES == errno || ELOOP == errno ? 0 : -1);
	memset(&st, 0, sizeof(st));
	(void)fstat(rule.fd, &st);
	if (!S_ISDIR(st.st_mode))
		rights &= ~FS_READ_DIR;
	rule.allowed = rights;
	ret = landlock_libc.syscall(SYS_landlock_add_rule, ruleset,
	    RULE_PATH_BENEATH, &rule, 0U);
	error = errno;
	(void)close(rule.fd);
	errno = error;

	return (0 > ret ? -1 : 0);
}

/* Its daemon makes a new socket there when it restarts. */
static int
landlock_allow_log_(int ruleset)
{
	char	path[PATH_MAX];

	if (NULL == landlock_libc.realpath(_PATH_LOG, path))
		(void)strlcpy(path, _PATH_LOG, sizeof(path));

	return (landlock_allow_(ruleset, dirname(path), FS_RESOLVE_UNIX));
}

/* A rule without any rights is an error. */
static int
landlock_allow_port_(int ruleset, uint64_t port, uint64_t rights)
{
	const struct landlock_net_port	rule = { rights, port };

	if (0 == rights)
		return (0);

	return (0 > landlock_libc.syscall(SYS_landlock_add_rule, ruleset,
	    RULE_NET_PORT, &rule, 0U) ? -1 : 0);
}

/*
 * The C library also connects UDP sockets to a server's port, without sending
 * anything, to put its addresses in order. They need a port of their own.
 */
static int
landlock_allow_network_(int ruleset, const struct landlock_ruleset *handled,
    const unsigned short ports[])
{
	const uint64_t	rights = handled->net &
			    (NET_CONNECT_TCP | NET_CONNECT_SEND_UDP);
	int		i;

	for (i = 0; FS_RESOLVE_UNIX & handled->fs &&
	    NULL != landlock_lookups[i]; i++)
		if (0 > landlock_allow_(ruleset, landlock_lookups[i],
		    FS_RESOLVE_UNIX))
			return (-1);
	if (0 > landlock_allow_port_(ruleset, DNS_PORT, rights))
		return (-1);
	for (i = 0; 0 != ports[i]; i++)
		if (0 > landlock_allow_port_(ruleset, ports[i], rights))
			return (-1);

	return (landlock_allow_port_(ruleset, 0,
	    handled->net & NET_BIND_UDP));
}

static int
landlock_apply_(int ruleset, const struct landlock_ruleset *handled,
    const char *const readable[], const unsigned short ports[])
{
	int	i;

	for (i = 0; NULL != readable && NULL != readable[i]; i++)
		if (0 > landlock_allow_(ruleset, readable[i],
		    FS_READ_FILE | FS_READ_DIR))
			return (-2);
	if (FS_RESOLVE_UNIX & handled->fs && 0 > landlock_allow_log_(ruleset))
		return (-1);
	if (NULL != ports &&
	    0 > landlock_allow_network_(ruleset, handled, ports))
		return (-2);
	if (0 > landlock_libc.prctl(PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL))
		return (-1);

	return (0 > landlock_libc.syscall(SYS_landlock_restrict_self, ruleset,
	    0U) ? -1 : 0);
}

int
landlock_find(void)
{
	const long	abi = landlock_libc.syscall(
			    SYS_landlock_create_ruleset, (void *)NULL,
			    (size_t)0, CREATE_RULESET_VERSION);

	if (0 > abi)
		return (ENOSYS == errno || EOPNOTSUPP == errno ? 0 : -1);

	return ((int)abi);
}

int
landlock_confine(const char *const readable[], const unsigned short ports[],
    int may_signal)
{
	const int		abi = landlock_find();
	struct landlock_ruleset handled;
	int			ruleset, ret, error;

	if (0 >= abi)
		return (abi);

	landlock_handle_(&handled, abi, NULL == readable, may_signal);
	ruleset = (int)landlock_libc.syscall(SYS_landlock_create_ruleset,
	    &handled, sizeof(handled), 0U);
	if (0 > ruleset)
		return (-1);
	ret = landlock_apply_(ruleset, &handled, readable, ports);
	error = errno;
	(void)close(ruleset);
	errno = error;

	return (0 > ret ? ret : 1);
}
#else
int
landlock_find(void)
{
	return (0);
}

int
landlock_confine(const char *const readable[], const unsigned short ports[],
    int may_signal)
{
	(void)readable;
	(void)ports;
	(void)may_signal;

	return (0);
}
#endif /* HAVE_LANDLOCK */
