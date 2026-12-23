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

#include "ezstream.h"

#include <signal.h>

#include "cfg.h"
#include "cmdline.h"
#include "control.h"
#include "log.h"
#include "mdata.h"
#include "parser.h"
#include "playlist.h"
#include "process.h"
#include "reencode.h"
#include "stream.h"
#include "streamer.h"
#include "track.h"
#include "util.h"
#include "worker.h"
#include "xalloc.h"

#define STREAM_DONE	0
#define STREAM_CONT	1
#define STREAM_SKIP	2
#define STREAM_SERVERR	3
#define STREAM_UPDMDATA 4

stream_t		 main_stream;
playlist_t		 playlist;
int			 playlistMode;
unsigned int		 resource_errors;

const int		 ezstream_signals[] = {
	SIGHUP, SIGUSR1, SIGUSR2
};

volatile sig_atomic_t	 rereadPlaylist;
volatile sig_atomic_t	 rereadPlaylist_notify;
volatile sig_atomic_t	 skipTrack;
volatile sig_atomic_t	 queryMetadata;

void		sig_handler(int);
static void	receive_signals(void);

static FILE *	openResource(stream_t, const char *, int *, mdata_t *, int);
int		reconnect(stream_t);
const char *	getTimeString(long);
int		sendStream(stream_t, FILE *, const char *, int, const char *,
			   struct timespec *);
int		streamFile(stream_t, const char *);
int		streamPlaylist(stream_t);
int		ez_shutdown(int);
static int	run_control(char *[]);
static int	run_worker(const char *, int);
static int	run_stream(char *[]);

void
sig_handler(int sig)
{
	int	saved_errno = errno;

	(void)sig;
	receive_signals();
	errno = saved_errno;
}

static void
receive_signals(void)
{
	int	sig;

	while (0 != (sig = worker_next_signal())) {
		switch (sig) {
		case SIGHUP:
			rereadPlaylist = 1;
			rereadPlaylist_notify = 1;
			break;
		case SIGUSR1:
			skipTrack = 1;
			break;
		case SIGUSR2:
			queryMetadata = 1;
			break;
		default:
			abort();
		}
	}
}

static FILE *
openResource(stream_t stream, const char *filename, int *popenFlag,
	     mdata_t *md_p, int isStdin)
{
	FILE		*filep = NULL;
	char		*extension;
	char		*pCommandString = NULL;
	mdata_t 	 md;
	cfg_stream_t	 cfg_stream = stream_get_cfg_stream(stream);

	*md_p = NULL;

	if (isStdin) {
		if (cfg_get_metadata_program()) {
			md = track_mdata(NULL);
			if (NULL == md ||
			    0 > stream_set_metadata(stream, md, NULL)) {
				mdata_destroy(&md);
				return (NULL);
			}

			*md_p = md;
		}

		filep = stdin;
		return (filep);
	}

	extension = track_ext(filename);
	if (NULL == extension)
		return (filep);

	md = track_mdata(filename);
	if (NULL == md) {
		xfree(extension);
		return (NULL);
	}

	*popenFlag = 0;
	if (cfg_stream_get_encoder(cfg_stream)) {
		int	stderr_fd = -1;

		pCommandString = reencode_build_cmd(extension, filename,
		    cfg_stream, md);
		xfree(extension);
		if (NULL == pCommandString) {
			mdata_destroy(&md);
			return (NULL);
		}
		*md_p = md;
		log_info("running command: %s", pCommandString);

		if (cfg_get_program_quiet_stderr()) {
			int fd;

			stderr_fd = dup(fileno(stderr));
			if (0 > stderr_fd) {
				log_alert("dup: %s", strerror(errno));
				exit(1);
			}
			if ((fd = open("/dev/null", O_RDWR, 0)) == -1) {
				log_alert("/dev/null: %s", strerror(errno));
				exit(1);
			}

			dup2(fd, fileno(stderr));
			close(fd);
		}

		fflush(NULL);
		errno = 0;
		if ((filep = popen(pCommandString, "r")) == NULL) {
			/* popen() does not set errno reliably ... */
			if (errno)
				log_error("execution error: %s: %s",
				    pCommandString, strerror(errno));
			else
				log_error("execution error: %s",
				    pCommandString);
		} else {
			*popenFlag = 1;
		}
		xfree(pCommandString);

		if (cfg_get_program_quiet_stderr())
			dup2(stderr_fd, fileno(stderr));

		if (stderr_fd != -1)
			close(stderr_fd);

		return (filep);
	}

	xfree(extension);
	*md_p = md;

	if ((filep = fopen(filename, "rb")) == NULL) {
		log_error("%s: %s", filename, strerror(errno));
		return (NULL);
	}

	return (filep);
}

int
reconnect(stream_t stream)
{
	unsigned int	i;
	cfg_server_t	cfg_server = stream_get_cfg_server(stream);

	i = 0;
	while (++i) {
		if (cfg_server_get_reconnect_attempts(cfg_server) > 0)
			log_notice("reconnect: %s: attempt #%u/%u ...",
			    cfg_server_get_hostname(cfg_server), i,
			    cfg_server_get_reconnect_attempts(cfg_server));
		else
			log_notice("reconnect: %s: attempt #%u ...",
			    cfg_server_get_hostname(cfg_server), i);

		stream_disconnect(stream);
		if (0 == stream_connect(stream)) {
			log_notice("reconnect: %s: success",
			    cfg_server_get_hostname(cfg_server));
			return (0);
		}

		if (cfg_server_get_reconnect_attempts(cfg_server) > 0 &&
		    i >= cfg_server_get_reconnect_attempts(cfg_server))
			break;

		sleep(5);
	};

	log_warning("reconnect failed: giving up");

	return (-1);
}

const char *
getTimeString(long seconds)
{
	static char	str[25];
	long		secs, mins, hours;

	if (seconds < 0)
		return (NULL);

	secs = seconds;
	hours = secs / 3600;
	secs %= 3600;
	mins = secs / 60;
	secs %= 60;

	snprintf(str, sizeof(str), "%ldh%02ldm%02lds", hours, mins, secs);
	return ((const char *)str);
}

int
sendStream(stream_t stream, FILE *filepstream, const char *fileName,
	   int isStdin, const char *songLenStr, struct timespec *tv)
{
	char		  buff[4096];
	size_t		  bytes_read, total, oldTotal;
	int		  ret;
	double		  kbps = -1.0;
	struct timespec	  timeStamp, *startTime = tv;
	struct timespec	  callTime, currentTime;
	cfg_server_t	  cfg_server = stream_get_cfg_server(stream);
	cfg_intake_t	  cfg_intake = stream_get_cfg_intake(stream);

	clock_gettime(CLOCK_MONOTONIC, &callTime);

	timeStamp.tv_sec = startTime->tv_sec;
	timeStamp.tv_nsec = startTime->tv_nsec;

	total = oldTotal = 0;
	ret = STREAM_DONE;
	while ((bytes_read = fread(buff, 1, sizeof(buff), filepstream)) > 0) {
		if (!stream_get_connected(stream)) {
			log_warning("%s: connection lost",
			    cfg_server_get_hostname(cfg_server));
			if (0 > reconnect(stream)) {
				ret = STREAM_SERVERR;
				break;
			}
		}

		stream_sync(stream);

		if (0 > stream_send(stream, buff, bytes_read)) {
			if (0 > reconnect(stream))
				ret = STREAM_SERVERR;
			break;
		}

		if (rereadPlaylist_notify) {
			rereadPlaylist_notify = 0;
			log_info("HUP signal received: playlist re-read scheduled");
		}
		if (skipTrack) {
			skipTrack = 0;
			ret = STREAM_SKIP;
			break;
		}

		clock_gettime(CLOCK_MONOTONIC, &currentTime);

		if (queryMetadata ||
		    (0 <= cfg_get_metadata_refresh_interval() &&
			(currentTime.tv_sec - callTime.tv_sec >=
			    cfg_get_metadata_refresh_interval()))) {
			queryMetadata = 0;
			if (cfg_get_metadata_program()) {
				ret = STREAM_UPDMDATA;
				break;
			}
		}

		total += bytes_read;
		if (cfg_get_program_rtstatus_output()) {
			double	oldTime, newTime;

			if (playlistMode) {
				if (CFG_INTAKE_PROGRAM == cfg_intake_get_type(cfg_intake)) {
					char *tmp = xstrdup(cfg_intake_get_filename(cfg_intake));
					printf("  [%s]", basename(tmp));
					xfree(tmp);
				} else
					printf("  [%4lu/%-4lu]",
					    playlist_get_position(playlist),
					    playlist_get_num_items(playlist));
			}

			oldTime = (double)timeStamp.tv_sec
			    + (double)timeStamp.tv_nsec / 1000000000.0;
			newTime = (double)currentTime.tv_sec
			    + (double)currentTime.tv_nsec / 1000000000.0;
			if (songLenStr == NULL)
				printf("  [ %s]",
				    getTimeString(currentTime.tv_sec -
					startTime->tv_sec));
			else
				printf("  [ %s/%s]",
				    getTimeString(currentTime.tv_sec -
					startTime->tv_sec),
				    songLenStr);
			if (newTime - oldTime >= 1.0) {
				kbps = (((double)(total - oldTotal)
				    / (newTime - oldTime)) * 8.0) / 1000.0;
				timeStamp.tv_sec = currentTime.tv_sec;
				timeStamp.tv_nsec = currentTime.tv_nsec;
				oldTotal = total;
			}
			if (kbps < 0)
				printf("                 ");
			else
				printf("  [%8.2f kbps]", kbps);

			printf("  \r");
			fflush(stdout);
		}
	}
	if (ferror(filepstream)) {
		if (errno == EINTR) {
			clearerr(filepstream);
			ret = STREAM_CONT;
		} else if (errno == EBADF && isStdin)
			log_notice("no (more) data available on standard input");
		else
			log_error("sendStream: %s: %s", fileName,
			    strerror(errno));
	}

	return (ret);
}

int
streamFile(stream_t stream, const char *fileName)
{
	FILE		*filepstream = NULL;
	int		 popenFlag = 0;
	char		*songLenStr = NULL;
	int		 ret, retval = 0;
	long		 songLen = 0;
	mdata_t 	 md = NULL;
	struct timespec	 startTime;
	cfg_stream_t	 cfg_stream = stream_get_cfg_stream(stream);
	cfg_intake_t	 cfg_intake = stream_get_cfg_intake(stream);
	int		 isStdin = cfg_intake_reads_stdin(cfg_intake);

	stream_forget_metadata(stream);
	if ((filepstream = openResource(stream, fileName, &popenFlag, &md,
	    isStdin)) == NULL) {
		mdata_destroy(&md);
		if (++resource_errors > 100) {
			log_error("too many errors; giving up");
			return (0);
		}
		/* Continue with next resource on failure: */
		return (1);
	}
	resource_errors = 0;

	if (md != NULL) {
		const char	*tmp;
		char		*metaData;

		tmp = mdata_get_songinfo(md) ?
		    mdata_get_songinfo(md) : mdata_get_name(md);
		metaData = util_utf82char(tmp);
		log_notice("streaming: %s (%s)", metaData,
		    isStdin ? "stdin" : fileName);
		xfree(metaData);

		/* MP3 streams are special, so set the metadata explicitly: */
		if (CFG_STREAM_MP3 == cfg_stream_get_format(cfg_stream))
			stream_set_metadata(stream, md, NULL);

		songLen = mdata_get_length(md);
		mdata_destroy(&md);
	} else if (isStdin)
		log_notice("streaming: standard input");

	if (songLen > 0)
		songLenStr = xstrdup(getTimeString(songLen));
	clock_gettime(CLOCK_MONOTONIC, &startTime);
	do {
		ret = sendStream(stream, filepstream, fileName, isStdin,
		    songLenStr, &startTime);
		if (ret != STREAM_DONE) {
			if ((skipTrack && rereadPlaylist) ||
			    (skipTrack && queryMetadata)) {
				skipTrack = 0;
				ret = STREAM_CONT;
			}
			if (queryMetadata && rereadPlaylist) {
				queryMetadata = 0;
				ret = STREAM_CONT;
			}
			if (ret == STREAM_SKIP || skipTrack) {
				skipTrack = 0;
				if (!isStdin)
					log_notice("USR1 signal received: skipping current track");
				retval = 1;
				ret = STREAM_DONE;
			}
			if (ret == STREAM_UPDMDATA || queryMetadata) {
				queryMetadata = 0;
				if (cfg_get_metadata_no_updates())
					continue;
				if (cfg_get_metadata_program()) {
					char		*mdataStr = NULL;

					log_info("running metadata program: %s",
					    cfg_get_metadata_program());
					md = track_mdata(isStdin ? NULL : fileName);
					if (NULL == md ||
					    0 > stream_set_metadata(stream, md, &mdataStr)) {
						log_warning("metadata update failed; keeping the current metadata");
					} else if (mdataStr != NULL) {
						log_info("new metadata: %s", mdataStr);
						xfree(mdataStr);
					}
					mdata_destroy(&md);
				}
			}
			if (ret == STREAM_SERVERR) {
				retval = 0;
				ret = STREAM_DONE;
			}
		} else
			retval = 1;
	} while (ret != STREAM_DONE);

	if (popenFlag)
		pclose(filepstream);
	else if (!isStdin)
		fclose(filepstream);

	if (songLenStr != NULL)
		xfree(songLenStr);

	return (retval);
}

int
streamPlaylist(stream_t stream)
{
	int		 ret;
	int		 have_entry = 0;
	const char	*song_next;
	char		 song_prev[PATH_MAX];
	char		*song_path;
	cfg_intake_t	 cfg_intake = stream_get_cfg_intake(stream);

	if (playlist == NULL) {
		switch (cfg_intake_get_type(cfg_intake)) {
		case CFG_INTAKE_PROGRAM:
			if ((playlist = playlist_program(cfg_intake_get_filename(cfg_intake))) == NULL)
				return (0);
			break;
		default:
			if ((playlist = playlist_read(cfg_intake_get_filename(cfg_intake))) == NULL)
				return (0);
			if (playlist_get_num_items(playlist) == 0)
				log_warning("%s: playlist empty",
				    cfg_intake_get_filename(cfg_intake));
			break;
		}
	} else {
		/*
		 * XXX: This preserves traditional behavior, however,
		 *      rereading the playlist after each walkthrough seems a
		 *      bit more logical.
		 */
		playlist_rewind(playlist);
	}

	if (CFG_INTAKE_PROGRAM != cfg_intake_get_type(cfg_intake) &&
	    cfg_intake_get_shuffle(cfg_intake))
		playlist_shuffle(playlist);

	while ((song_next = playlist_get_next(playlist)) != NULL) {
		have_entry = 1;
		strlcpy(song_prev, song_next, sizeof(song_prev));

		song_path = playlist_entry_path(playlist, song_next,
		    cfg_intake_get_rel_to_list(cfg_intake));
		ret = streamFile(stream, song_path);
		xfree(song_path);

		if (!ret)
			return (0);

		if (rereadPlaylist) {
			rereadPlaylist = rereadPlaylist_notify = 0;
			if (CFG_INTAKE_PROGRAM == cfg_intake_get_type(cfg_intake))
				continue;
			log_notice("rereading playlist");
			if (!playlist_reread(&playlist))
				return (0);
			if (cfg_intake_get_shuffle(cfg_intake))
				playlist_shuffle(playlist);
			else {
				if (playlist_goto_entry(playlist, song_prev))
					playlist_skip_next(playlist);
				else
					log_notice("%s: no longer in playlist; starting from the top",
					    song_prev);
			}
			continue;
		}
	}

	if (!have_entry) {
		log_error("%s: nothing to stream; giving up",
		    cfg_intake_get_filename(cfg_intake));
		return (0);
	}

	return (1);
}

int
ez_shutdown(int exitval)
{
	if (main_stream)
		stream_destroy(&main_stream);

	stream_exit();
	log_exit();
	cfg_exit();

	return (exitval);
}

static int
run_control(char *argv[])
{
	int	cfg_fd;

	if (0 > (cfg_fd = cfg_file_open(cfg_get_program_config_file())))
		return (ez_shutdown(1));
	log_set_verbosity(cfg_get_program_verbosity());

	control_init();
	if (0 > util_write_pid_file(cfg_get_program_pid_file())) {
		log_syserr(ERROR, errno, cfg_get_program_pid_file());
		return (ez_shutdown(1));
	}

	return (ez_shutdown(control_run(argv, cfg_fd)));
}

static int
run_worker(const char *path, int cfg_fd)
{
	const char	*errstr;

	if (0 > parser_load(path, cfg_fd))
		return (ez_shutdown(1));

	log_set_verbosity(cfg_get_program_verbosity());

	if (0 > cfg_check(&errstr)) {
		log_error("%s: %s", cfg_get_program_config_file(), errstr);
		return (ez_shutdown(2));
	}

	return (ez_shutdown(streamer_run(path)));
}

static int
run_stream(char *argv[])
{
	int		 cont, stdinMode;
	struct sigaction act;
	unsigned int	 i;
	cfg_server_t	 cfg_server;
	cfg_stream_t	 cfg_stream;
	cfg_intake_t	 cfg_intake;

	if (0 > playlist_init() ||
	    0 > streamer_init(argv) ||
	    0 > stream_init())
		return (ez_shutdown(1));

	log_set_verbosity(cfg_get_program_verbosity());

	main_stream = stream_create(CFG_DEFAULT);
	if (0 > stream_configure(main_stream)) {
		stream_destroy(&main_stream);
		return (ez_shutdown(1));
	}
	cfg_server = stream_get_cfg_server(main_stream);
	cfg_stream = stream_get_cfg_stream(main_stream);
	cfg_intake = stream_get_cfg_intake(main_stream);

	memset(&act, 0, sizeof(act));
	act.sa_handler = sig_handler;
#ifdef SA_RESTART
	act.sa_flags = SA_RESTART;
#endif
	for (i = 0; i < sizeof(ezstream_signals) / sizeof(int); i++) {
		if (sigaction(ezstream_signals[i], &act, NULL) == -1) {
			log_syserr(ERROR, errno, "sigaction");
			stream_destroy(&main_stream);
			return (ez_shutdown(1));
		}
	}
	/*
	 * Ignore SIGPIPE, which has been seen to give a long-running ezstream
	 * process trouble. EOF and/or EPIPE are also easier to handle.
	 */
	act.sa_handler = SIG_IGN;
	if (sigaction(SIGPIPE, &act, NULL) == -1) {
		log_syserr(ERROR, errno, "sigaction");
		stream_destroy(&main_stream);
		return (ez_shutdown(1));
	}

	receive_signals();

	if (0 > stream_connect(main_stream)) {
		log_error("initial server connection failed");
		stream_destroy(&main_stream);
		return (ez_shutdown(1));
	}
	log_notice("connected: %s://%s:%u%s",
	    cfg_server_get_protocol_str(cfg_server),
	    cfg_server_get_hostname(cfg_server),
	    cfg_server_get_port(cfg_server),
	    cfg_stream_get_mountpoint(cfg_stream));

	playlistMode = cfg_intake_reads_playlist(cfg_intake);
	stdinMode = cfg_intake_reads_stdin(cfg_intake);

	do {
		if (playlistMode) {
			cont = streamPlaylist(main_stream);
		} else {
			cont = streamFile(main_stream,
			    cfg_intake_get_filename(cfg_intake));
		}
		if (cfg_intake_get_stream_once(cfg_intake) ||
		    (stdinMode && (feof(stdin) || ferror(stdin))))
			break;
	} while (cont);

	stream_disconnect(main_stream);
	stream_destroy(&main_stream);

	log_info("exiting");

	playlist_free(&playlist);

	return (ez_shutdown(cont ? 0 : 1));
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

	ret = 1;
	if (0 > cfg_init() ||
	    0 > log_init(util_get_progname(argv[0])))
		return (ez_shutdown(ret));
	if (process_is_watcher(argc, argv))
		return (ez_shutdown(process_watch()));
	if (parser_is_requested(argc, argv))
		return (ez_shutdown(parser_run(argv)));
	if (streamer_is_requested(argc, argv))
		return (run_stream(argv));

	if (0 > (is_worker = worker_init(&argc, &argv, &path, &cfg_fd)) ||
	    0 > cmdline_parse(argc, argv, &ret))
		return (ez_shutdown(ret));

	return (is_worker ? run_worker(path, cfg_fd) : run_control(argv));
}
