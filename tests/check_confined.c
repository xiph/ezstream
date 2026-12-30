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

/*
 * Unlike the other tests, this one asks the system to refuse something, and
 * starts ezstream itself. If a part of the confinement is missing, it tests
 * the other one and counts as skipped.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include "compat.h"

#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>

#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <imsg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfg.h"
#include "cfg_server.h"
#include "confine.h"
#include "mdata.h"
#include "parser.h"
#include "process.h"
#include "streamer.h"
#include "tags.h"

#ifdef HAVE_LANDLOCK
# include <sys/syscall.h>
#endif
#ifdef SECCOMP_ARCH
# include <linux/seccomp.h>
# include <sys/prctl.h>
#endif

#define EZSTREAM	BUILDDIR "/../src/ezstream"
#define TAGGED		SRCDIR "/test01-artist+album+title.ogg"
#define CONFIG		EXAMPLESDIR "/ezstream-minimal.xml"
#define TRACK		BUILDDIR "/check_confined-track"
#define OTHER		BUILDDIR "/check_confined-other"
#define NEW		BUILDDIR "/check_confined-new"

#define TEST_TIMEOUT_S	20
#define EXIT_SKIPPED	77

/* What Landlock refuses since its first version, and the list of calls */
#define FILES		(1 << 0)
#define CALLS		(1 << 1)
#define ALL_PARTS	(FILES | CALLS)
/* and what it refuses only since version 4 */
#define PORTS		(1 << 2)
/* What only unveil(2) can do: refuse one file among those below "/" */
#define HIDING		(1 << 3)

/* What some of the processes need */
#define OTHER_FILES	(1 << 0)
#define DIRECTORIES	(1 << 1)
#define SIGNALS 	(1 << 2)
#define SOCKETS 	(1 << 3)
#define PROGRAMS	(1 << 4)

enum outcome {
	WORKS = 0,
	REFUSED,
	NOT_CONFINED
};

Suite * confined_suite(void);
void	setup_checked(void);
void	teardown_checked(void);

static int	confine_track_(void);
static int	confine_control_(void);
static int	confine_worker_(void);
static int	confine_programme_(void);
static int	confine_radio_(void);
static int	read_track_(void);
static int	read_other_(void);
static int	read_config_(void);
static int	read_root_(void);
static int	write_other_(void);
static int	create_(void);
static int	shorten_(void);
static int	change_mode_(void);
static int	start_program_(void);
static int	start_ezstream_(void);
static int	remove_track_(void);
static int	open_socket_(void);
static int	connect_(int);
static int	connect_server_(void);
static int	connect_other_(void);
static int	send_signal_(void);
static int	find_parts_(void);
static int	outcome_(int (*)(void), int (*)(void));
static void	write_file_(const char *);

static int	parts;

static const struct {
	const char	*name;
	int		(*confine)(void);
	int		 needs;
}	processes[] = {
#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
	{ "control", confine_control_, SIGNALS },
	{ "worker", confine_worker_,
	    OTHER_FILES | DIRECTORIES | PROGRAMS | SIGNALS },
#endif
	{ "programme", confine_programme_, OTHER_FILES | DIRECTORIES },
	/* It may read the other file if the tree is in /usr. */
	{ "stream", confine_radio_, OTHER_FILES | SOCKETS },
	{ "watcher", confine_watcher, SIGNALS },
	{ "parser", confine_parser, OTHER_FILES },
	{ "tags", confine_track_, 0 }
};
#define NUM_PROCESSES	(int)(sizeof(processes) / sizeof(processes[0]))

/*
 * An access is refused if one of these parts is there, but not for a process
 * that needs it.
 */
static const struct {
	const char	*name;
	int		(*attempt)(void);
	int		 parts;
	int		 need;
}	accesses[] = {
	{ "read another file", read_other_, FILES, OTHER_FILES },
	{ "read the configuration", read_config_, HIDING, 0 },
	{ "read the root directory", read_root_, FILES, DIRECTORIES },
	{ "write a file", write_other_, FILES, 0 },
	{ "create a file", create_, FILES, 0 },
	{ "shorten a file", shorten_, CALLS, 0 },
	{ "change a file's mode", change_mode_, CALLS, 0 },
	{ "start a program", start_program_, FILES | CALLS, PROGRAMS },
	{ "open a connection", open_socket_, CALLS, SOCKETS },
	{ "connect to another port", connect_other_, PORTS, 0 },
	{ "signal a process", send_signal_, CALLS, SIGNALS }
};
#define NUM_ACCESSES	(int)(sizeof(accesses) / sizeof(accesses[0]))

static int
confine_track_(void)
{
	return (confine_tags(TRACK));
}

static int
confine_control_(void)
{
	return (confine_control(EZSTREAM, TRACK));
}

static int
confine_worker_(void)
{
	return (confine_worker(EZSTREAM, CONFIG));
}

static int
confine_programme_(void)
{
	return (confine_programme(CONFIG));
}

static int
confine_radio_(void)
{
	const cfg_server_t	server = cfg_server_create("radio");

	if (0 > cfg_server_set_port(server, NULL, "1", NULL))
		return (-1);

	return (confine_stream("radio", server));
}

static int
read_track_(void)
{
	return (open(TRACK, O_RDONLY));
}

static int
read_other_(void)
{
	return (open(OTHER, O_RDONLY));
}

static int
read_config_(void)
{
	return (open(CONFIG, O_RDONLY));
}

static int
read_root_(void)
{
	return (open("/", O_RDONLY));
}

static int
write_other_(void)
{
	return (open(OTHER, O_WRONLY));
}

static int
create_(void)
{
	return (open(NEW, O_WRONLY | O_CREAT | O_EXCL, 0600));
}

static int
shorten_(void)
{
	return (truncate(OTHER, 1));
}

static int
change_mode_(void)
{
	return (chmod(OTHER, 0600));
}

static int
start_program_(void)
{
	return (execl("/bin/sh", "sh", "-c", "exit 0", (char *)NULL));
}

static int
start_ezstream_(void)
{
	return (execl(EZSTREAM, "ezstream", "-V", (char *)NULL));
}

static int
remove_track_(void)
{
	return (unlink(TRACK));
}

static int
open_socket_(void)
{
	return (socket(AF_INET, SOCK_STREAM, 0));
}

/* Nobody has to answer: a connection that is refused fails before that. */
static int
connect_(int port)
{
	const int		fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in	to;

	if (0 > fd)
		return (-1);
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port = htons((unsigned short)port);
	to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	return (0 > connect(fd, (struct sockaddr *)&to, sizeof(to)) &&
	    EACCES == errno ? -1 : 0);
}

static int
connect_server_(void)
{
	return (connect_(1));
}

static int
connect_other_(void)
{
	return (connect_(2));
}

static int
send_signal_(void)
{
	return (kill(getppid(), 0));
}

/* By the system's documentation, without ezstream's own code. */
static int
find_parts_(void)
{
#if defined(HAVE_PLEDGE) && defined(HAVE_UNVEIL)
	return (ALL_PARTS | HIDING);
#else
	int	found = 0;
# ifdef HAVE_LANDLOCK
	const long	version = syscall(SYS_landlock_create_ruleset,
			    (void *)NULL, (size_t)0, 1U);

	if (0 < version)
		found |= 4 > version ? FILES : FILES | PORTS;
	else
		printf("Landlock: %s\n", strerror(errno));
# else
	printf("Landlock: not in this build\n");
# endif
# ifdef SECCOMP_ARCH
	(void)prctl(PR_SET_SECCOMP, (unsigned long)SECCOMP_MODE_FILTER,
	    (void *)NULL, 0UL, 0UL);
	if (EFAULT == errno)
		found |= CALLS;
	else
		printf("seccomp: %s\n", strerror(errno));
# else
	printf("seccomp: not in this build\n");
# endif

	return (found);
#endif
}

/* pledge(2) doesn't refuse, it ends the process. */
static int
outcome_(int (*confine)(void), int (*attempt)(void))
{
	const struct rlimit	no_core = { 0, 0 };
	pid_t			pid;
	int			status;

	(void)fflush(NULL);
	pid = fork();
	ck_assert_int_ge((int)pid, 0);
	if (0 == pid) {
		(void)setrlimit(RLIMIT_CORE, &no_core);
		if (NULL != confine && 0 > confine())
			_exit(NOT_CONFINED);
		_exit(0 > attempt() ? REFUSED : WORKS);
	}
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	if (WIFSIGNALED(status) && SIGABRT == WTERMSIG(status))
		return (REFUSED);
	ck_assert(WIFEXITED(status));

	return (WEXITSTATUS(status));
}

static void
write_file_(const char *path)
{
	FILE	*file = fopen(path, "w");

	ck_assert_ptr_ne(file, NULL);
	ck_assert_int_ge(fputs("four", file), 0);
	ck_assert_int_eq(fclose(file), 0);
}

START_TEST(test_confined_refuses)
{
	const int	process = _i / NUM_ACCESSES;
	const int	access = _i % NUM_ACCESSES;
	int		outcome;

	outcome = outcome_(NULL, accesses[access].attempt);
	ck_assert_msg(WORKS == outcome, "unconfined: %s: %d",
	    accesses[access].name, outcome);
	(void)unlink(NEW);
	outcome = outcome_(processes[process].confine,
	    accesses[access].attempt);
	ck_assert_msg(REFUSED == outcome, "%s: %s: %d",
	    processes[process].name, accesses[access].name, outcome);
}
END_TEST

START_TEST(test_confined_allows)
{
	ck_assert_int_eq(outcome_(confine_track_, read_track_), WORKS);
	ck_assert_int_eq(outcome_(confine_watcher, send_signal_), WORKS);
	ck_assert_int_eq(outcome_(confine_programme_, read_other_), WORKS);
	ck_assert_int_eq(outcome_(confine_programme_, read_root_), WORKS);
	ck_assert_int_eq(outcome_(confine_radio_, connect_server_), WORKS);
	ck_assert_int_eq(outcome_(confine_worker_, read_other_), WORKS);
	ck_assert_int_eq(outcome_(confine_worker_, start_program_), WORKS);
	ck_assert_int_eq(outcome_(confine_worker_, start_ezstream_), WORKS);
	ck_assert_int_eq(outcome_(confine_worker_, send_signal_), WORKS);
	ck_assert_int_eq(outcome_(confine_control_, start_ezstream_), WORKS);
	ck_assert_int_eq(outcome_(confine_control_, send_signal_), WORKS);
	ck_assert_int_eq(outcome_(confine_control_, remove_track_), WORKS);
}
END_TEST

START_TEST(test_confined_tags)
{
	struct imsgbuf	channel;
	mdata_t 	tags;
	pid_t		pid;
	int		fd, ret, status;

	fd = tags_start(EZSTREAM, TAGGED, &pid);
	ck_assert_int_ge(fd, 0);
	ck_assert_int_eq(imsgbuf_init(&channel, fd), 0);
	(void)imsgbuf_set_maxsize(&channel, STREAMER_MSG_MAX);
	while (0 == (ret = tags_receive(&channel, &tags)))
		;
	ck_assert_int_eq(ret, 1);
	ck_assert_ptr_ne(tags, NULL);
	ck_assert_str_eq(mdata_get_artist(tags), "test artist");
	ck_assert_str_eq(mdata_get_title(tags), "test title");
	mdata_destroy(&tags);
	imsgbuf_clear(&channel);
	(void)close(fd);
	ck_assert_int_eq(waitpid(pid, &status, 0), pid);
	ck_assert_int_eq(status, 0);
}
END_TEST

START_TEST(test_confined_parser)
{
	cfg_server_t	server;

	ck_assert_int_eq(cfg_init(), 0);
	ck_assert_int_eq(cfg_set_program_config_file(CONFIG, NULL), 0);
	ck_assert_int_eq(parser_load(EZSTREAM, open(CONFIG, O_RDONLY)), 0);
	server = cfg_server_list_find(cfg_get_servers(), CFG_DEFAULT);
	ck_assert_ptr_ne(server, NULL);
	ck_assert_str_eq(cfg_server_get_hostname(server), "127.0.0.1");
	cfg_exit();
}
END_TEST

/* The program holds the pipe until the watcher ends it. */
START_TEST(test_confined_watcher)
{
	char		 sh[] = "sh", option[] = "-c";
	char		 script[] = "echo; exec sleep 60";
	char		*const argv[] = { sh, option, script, NULL };
	struct process	 p;
	pid_t		 control;
	int		 fds[2], status;
	char		 c;

	ck_assert_int_eq(pipe(fds), 0);
	(void)fflush(NULL);
	control = fork();
	ck_assert_int_ge((int)control, 0);
	if (0 == control) {
		(void)dup2(fds[1], STDOUT_FILENO);
		(void)close(fds[0]);
		(void)close(fds[1]);
		if (0 > process_start(&p, EZSTREAM, "/bin/sh", argv))
			_exit(1);
		(void)pause();
		_exit(1);
	}
	ck_assert_int_eq(close(fds[1]), 0);
	ck_assert_int_eq(read(fds[0], &c, 1), 1);
	ck_assert_int_eq(kill(control, SIGKILL), 0);
	ck_assert_int_eq(waitpid(control, &status, 0), control);
	ck_assert_int_eq(read(fds[0], &c, 1), 0);
	ck_assert_int_eq(close(fds[0]), 0);
}
END_TEST

Suite *
confined_suite(void)
{
	Suite	*s;
	TCase	*tc_confined;
	int	 i, access;

	s = suite_create("Confined");

	tc_confined = tcase_create("Confined");
	tcase_add_checked_fixture(tc_confined, setup_checked,
	    teardown_checked);
	tcase_set_timeout(tc_confined, TEST_TIMEOUT_S);
	for (i = 0; i < NUM_PROCESSES * NUM_ACCESSES; i++) {
		access = i % NUM_ACCESSES;
		if (parts & accesses[access].parts &&
		    0 == (processes[i / NUM_ACCESSES].needs &
		    accesses[access].need))
			tcase_add_loop_test(tc_confined, test_confined_refuses,
			    i, i + 1);
	}
	tcase_add_test(tc_confined, test_confined_allows);
	tcase_add_test(tc_confined, test_confined_tags);
	tcase_add_test(tc_confined, test_confined_parser);
	tcase_add_test(tc_confined, test_confined_watcher);
	suite_add_tcase(s, tc_confined);

	return (s);
}

void
setup_checked(void)
{
	write_file_(TRACK);
	write_file_(OTHER);
	(void)unlink(NEW);
}

void
teardown_checked(void)
{
	(void)unlink(TRACK);
	(void)unlink(OTHER);
	(void)unlink(NEW);
}

int
main(void)
{
	int	 num_failed;
	SRunner	*sr;

	parts = find_parts_();
	sr = srunner_create(confined_suite());

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (ALL_PARTS == (ALL_PARTS & parts) ? 0 : EXIT_SKIPPED);
}
