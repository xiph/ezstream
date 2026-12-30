/*
 * Copyright (C) 2015 - 2026 Moritz Grimm <mgrimm@mrsserver.net>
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

#include <assert.h>
#include <stdio.h>
#ifdef HAVE_UNISTD_H
# include <unistd.h>
#endif /* HAVE_UNISTD_H */

#include <string.h>

#include "cfg.h"
#include "cmdline.h"
#include "confine.h"
#include "playlist.h"
#include "util.h"

#define OPTSTRING	"c:hp:qrs:Vv"
enum opt_vals {
	OPT_CONFIGFILE		= 'c',
	OPT_HELP		= 'h',
	OPT_PIDFILE		= 'p',
	OPT_QUIETSTDERR 	= 'q',
	OPT_RTSTATUS		= 'r',
	OPT_SHUFFLEFILE 	= 's',
	OPT_VERSION		= 'V',
	OPT_VERBOSE		= 'v',
	OPT_INVALID		= '?'
};

static void	usage_(void);
static void	usage_help_(void);

static void
usage_(void)
{
	fprintf(stderr, "usage: %s [-hqrVv] -c cfgfile [-p pidfile]\n",
	    cfg_get_program_name());
	fprintf(stderr, "       %s -s file\n",
	    cfg_get_program_name());
}

static void
usage_help_(void)
{
	fprintf(stderr, "\n");
	fprintf(stderr, "    -c cfgfile  use XML configuration in cfgfile\n");
	fprintf(stderr, "    -h          print this help and exit\n");
	fprintf(stderr, "    -p pidfile  write PID to pidfile\n");
	fprintf(stderr, "    -q          suppress STDERR output from external en-/decoders\n");
	fprintf(stderr, "    -r          show real-time stream information on stdout\n");
	fprintf(stderr, "    -s file     read lines from file, shuffle, print to STDOUT, then exit\n");
	fprintf(stderr, "    -V          print the version number and exit\n");
	fprintf(stderr, "    -v          increase logging verbosity\n");
}

int
cmdline_parse(int argc, char *argv[], int *ret_p)
{
	const char	*playlistFile = NULL;
	unsigned int	 verbosity = 0;
	const char	*err_str;
	char		 confinement[256];

	(void)cfg_set_program_name(util_get_progname(argv[0]), NULL);

	optind = 1;
	for (;;) {
		int	ch;
		int	ret;

		ch = getopt(argc, argv, OPTSTRING);
		if (0 > ch)
			break;

		switch (ch) {
		case OPT_CONFIGFILE:
			ret = cfg_set_program_config_type(CFG_TYPE_XMLFILE, NULL);
			assert(0 == ret);
			(void)ret;
			if (0 > cfg_set_program_config_file(optarg, &err_str)) {
				fprintf(stderr, "-%c: argument %s\n",
				    OPT_CONFIGFILE, err_str);
				usage_();
				*ret_p = 2;
				return (-1);
			}
			break;
		case OPT_HELP:
			usage_();
			usage_help_();
			*ret_p = 0;
			return (-1);
		case OPT_PIDFILE:
			if (0 > cfg_set_program_pid_file(optarg, &err_str)) {
				fprintf(stderr, "-%c: argument %s\n",
				    OPT_PIDFILE, err_str);
				usage_();
				*ret_p = 2;
				return (-1);
			}
			break;
		case OPT_RTSTATUS:
			cfg_set_program_rtstatus_output(1, NULL);
			/* FALLTHROUGH */
		case OPT_QUIETSTDERR:
			cfg_set_program_quiet_stderr(1, NULL);
			break;
		case OPT_SHUFFLEFILE:
			playlistFile = optarg;
			break;
		case OPT_VERSION:
			confine_describe(confinement, sizeof(confinement));
			fprintf(stdout, "%s version %s (confinement %s)\n",
			    PACKAGE_NAME, PACKAGE_VERSION, confinement);
			*ret_p = 0;
			return (-1);
		case OPT_VERBOSE:
			verbosity++;
			break;
		case OPT_INVALID:
		default:
			usage_();
			*ret_p = 2;
			return (-1);
		}
	}
	argc -= optind;
	argv += optind;

	cfg_set_program_verbosity(verbosity, NULL);

	if (playlistFile) {
		playlist_t	 pl;

		if (0 > playlist_init()) {
			*ret_p = 1;
			return (-1);
		}
		if (0 == strcmp(playlistFile, "-")) {
			pl = playlist_read(NULL);
		} else {
			pl = playlist_read(playlistFile);
		}
		if (pl == NULL) {
			*ret_p = 1;
		} else {
			const char	*entry;

			playlist_shuffle(pl);
			while (NULL != (entry = playlist_get_next(pl)))
				printf("%s\n", entry);
			playlist_free(&pl);
			*ret_p = 0;
		}
		return (-1);
	}

	if (!cfg_get_program_config_file()) {
		fprintf(stderr, "either -%c or -%c must be provided\n",
		    OPT_CONFIGFILE, OPT_SHUFFLEFILE);
		usage_();
		*ret_p = 2;
		return (-1);
	}

	return (0);
}
