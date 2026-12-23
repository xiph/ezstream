#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <check.h>
#include <stdio.h>
#include <unistd.h>

#include "mdata.h"
#include "mdata_private.h"
#include "playlist.h"
#include "playlist_private.h"
#include "util.h"
#include "xalloc.h"

#include "programs.h"

static FILE *	programs_run_(char *);
static FILE *	programs_metadata_(const char *, enum mdata_request);
static FILE *	programs_playlist_(const char *);
static int	programs_end_(FILE *, const char *);
static FILE *	programs_open_unreadable_(void);
static FILE *	programs_metadata_unreadable_(const char *,
		    enum mdata_request);
static FILE *	programs_playlist_unreadable_(const char *);
static int	programs_close_(FILE *, const char *);
static FILE *	programs_metadata_fail_(const char *, enum mdata_request);
static FILE *	programs_playlist_fail_(const char *);

static struct mdata_programs	programs_mdata;
static struct playlist_programs programs_playlist;
static int			programs_saved;

static FILE *
programs_run_(char *command)
{
	FILE	*output;

	if (NULL == command)
		return (NULL);
	output = popen(command, "r");
	xfree(command);
	ck_assert_ptr_ne(output, NULL);

	return (output);
}

static FILE *
programs_metadata_(const char *program, enum mdata_request request)
{
	return (programs_run_(mdata_build_cmd(program, request)));
}

static FILE *
programs_playlist_(const char *program)
{
	return (programs_run_(playlist_build_cmd(program)));
}

static int
programs_end_(FILE *output, const char *name)
{
	return (util_check_status(name, pclose(output)));
}

static FILE *
programs_open_unreadable_(void)
{
	int	 fds[2];
	FILE	*output;

	ck_assert_int_eq(pipe(fds), 0);
	ck_assert_int_eq(close(fds[0]), 0);
	output = fdopen(fds[1], "w");
	ck_assert_ptr_ne(output, NULL);

	return (output);
}

static FILE *
programs_metadata_unreadable_(const char *program, enum mdata_request request)
{
	(void)program;
	(void)request;

	return (programs_open_unreadable_());
}

static FILE *
programs_playlist_unreadable_(const char *program)
{
	(void)program;

	return (programs_open_unreadable_());
}

static int
programs_close_(FILE *output, const char *name)
{
	(void)name;

	return (fclose(output));
}

static FILE *
programs_metadata_fail_(const char *program, enum mdata_request request)
{
	(void)program;
	(void)request;

	return (NULL);
}

static FILE *
programs_playlist_fail_(const char *program)
{
	(void)program;

	return (NULL);
}

void
programs_run_directly(void)
{
	if (!programs_saved) {
		programs_mdata = mdata_programs;
		programs_playlist = playlist_programs;
		programs_saved = 1;
	}
	mdata_programs.start = programs_metadata_;
	mdata_programs.end = programs_end_;
	playlist_programs.start = programs_playlist_;
	playlist_programs.end = programs_end_;
}

void
programs_fail(void)
{
	programs_run_directly();
	mdata_programs.start = programs_metadata_fail_;
	playlist_programs.start = programs_playlist_fail_;
}

void
programs_unreadable(void)
{
	programs_run_directly();
	mdata_programs.start = programs_metadata_unreadable_;
	mdata_programs.end = programs_close_;
	playlist_programs.start = programs_playlist_unreadable_;
	playlist_programs.end = programs_close_;
}

void
programs_restore(void)
{
	if (!programs_saved)
		return;
	mdata_programs = programs_mdata;
	playlist_programs = programs_playlist;
	programs_saved = 0;
}
