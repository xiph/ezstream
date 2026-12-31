/*
 *  ezstream - source client for Icecast with external en-/decoder support
 *  Copyright (C) 2003 - 2006 Ed Zaleski <oddsock@oddsock.org>
 *  Copyright (C) 2007 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 2 as
 *  published by the Free Software Foundation.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "compat.h"

#include <sys/types.h>

#include <errno.h>
#include <imsg.h>
#include <stdint.h>
#include <unistd.h>

#include "cfg.h"
#include "cmdline.h"
#include "confine.h"
#include "control.h"
#include "intake.h"
#include "log.h"
#include "parser.h"
#include "playlist.h"
#include "process.h"
#include "programme.h"
#include "sender.h"
#include "stream.h"
#include "streamer.h"
#include "tags.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

static int	ez_shutdown_(int);
static int	run_control_(char *[]);
static int	run_worker_(const char *, int);
static int	run_intake_(char *[]);
static int	run_stream_(char *[]);

static int
ez_shutdown_(int exitval)
{
	log_exit();
	cfg_exit();

	return (exitval);
}

static int
run_control_(char *argv[])
{
	char	*self;
	int	 cfg_fd, ret;

	if (0 > (cfg_fd = cfg_file_open(cfg_get_program_config_file())))
		return (ez_shutdown_(1));
	log_set_verbosity(cfg_get_program_verbosity());

	control_init();
	if (0 > util_write_pid_file(cfg_get_program_pid_file())) {
		log_syserr(ERROR, errno, cfg_get_program_pid_file());
		return (ez_shutdown_(1));
	}
	/* control_run() reports a missing path. */
	self = process_path(argv[0]);
	ret = NULL == self ? 0 :
	    confine_control(self, cfg_get_program_pid_file());
	xfree(self);
	if (0 > ret)
		return (ez_shutdown_(1));

	return (ez_shutdown_(control_run(argv, cfg_fd)));
}

static int
run_worker_(const char *path, int cfg_fd)
{
	struct programme	  programme;
	const char		**streams;
	const char		 *errstr;
	int			  ret;

	if (0 > confine_worker(path, cfg_get_program_config_file()) ||
	    0 > parser_load(path, cfg_fd))
		return (ez_shutdown_(1));

	log_set_verbosity(cfg_get_program_verbosity());

	if (0 > cfg_check(&errstr)) {
		log_error("%s: %s", cfg_get_program_config_file(), errstr);
		return (ez_shutdown_(2));
	}

	streams = programme_find_streams(&programme.num_streams);
	if (NULL == streams)
		return (ez_shutdown_(1));
	programme.streams = streams;
	ret = streamer_run(path, &programme, 1);
	xfree(streams);

	return (ez_shutdown_(ret));
}

static int
run_intake_(char *argv[])
{
	struct imsgbuf		 worker;
	struct streamer_peer	*streams;
	int			 num, ret;

	if (0 > confine_programme(argv[4]) ||
	    0 > playlist_init() ||
	    0 > (num = streamer_init(argv, &worker, &streams)))
		return (ez_shutdown_(1));
	log_set_verbosity(cfg_get_program_verbosity());

	ret = intake_run(streams, num, &worker);
	streamer_exit(&worker, streams, num);

	return (ez_shutdown_(ret));
}

static int
run_stream_(char *argv[])
{
	struct imsgbuf		 worker;
	struct streamer_peer	*intake;
	stream_t		 stream;
	int			 num, ret = 1;

	if (0 > (num = streamer_init(argv, &worker, &intake)) ||
	    0 > stream_init())
		return (ez_shutdown_(1));
	log_set_verbosity(cfg_get_program_verbosity());

	stream = stream_create(intake->stream);
	if (0 == stream_configure(stream) &&
	    0 == confine_stream(intake->stream, stream_get_cfg_server(stream)))
		ret = sender_run(stream, &intake->channel, &worker);
	stream_destroy(&stream);
	stream_exit();
	streamer_exit(&worker, intake, num);

	return (ez_shutdown_(ret));
}

int
main(int argc, char *argv[])
{
	const char	*path;
	int		 ret, is_worker, cfg_fd;

	if (0 > util_open_std_fds()) {
		log_syserr(ERROR, errno, "/dev/null");
		return (1);
	}

	if (process_is_watcher(argc, argv))
		closefrom(STDERR_FILENO + 1);
	if (parser_is_requested(argc, argv) ||
	    tags_is_requested(argc, argv) ||
	    STREAMER_STREAM == streamer_requested(argc, argv))
		closefrom(PROCESS_PARENT_CHANNEL + 1);

	ret = 1;
	if (0 > cfg_init() ||
	    0 > log_init(util_get_progname(argv[0])))
		return (ez_shutdown_(ret));
	if (process_is_watcher(argc, argv)) {
		if (0 > confine_watcher())
			return (ez_shutdown_(1));
		return (ez_shutdown_(process_watch()));
	}
	if (parser_is_requested(argc, argv)) {
		if (0 > confine_parser())
			return (ez_shutdown_(1));
		return (ez_shutdown_(parser_run(argv)));
	}
	if (tags_is_requested(argc, argv)) {
		if (0 > confine_tags(argv[2]))
			return (ez_shutdown_(TAGS_NOT_CONFINED));
		return (ez_shutdown_(tags_run(argv)));
	}
	switch (streamer_requested(argc, argv)) {
	case STREAMER_INTAKE:
		return (run_intake_(argv));
	case STREAMER_STREAM:
		return (run_stream_(argv));
	default:
		break;
	}

	if (0 > (is_worker = worker_init(&argc, &argv, &path, &cfg_fd)) ||
	    0 > cmdline_parse(argc, argv, &ret))
		return (ez_shutdown_(ret));

	if (!is_worker)
		return (run_control_(argv));
	ret = run_worker_(path, cfg_fd);
	xfree(argv);

	return (ret);
}
