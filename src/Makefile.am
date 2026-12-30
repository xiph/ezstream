AUTOMAKE_OPTIONS = 1.10 foreign subdir-objects

noinst_LTLIBRARIES = libcommon.la libezstream.la
noinst_HEADERS	 = \
	attributes.h \
	cfg.h \
	cfg_decoder.h \
	cfg_encoder.h \
	cfg_intake.h \
	cfg_msg.h \
	cfg_msg_private.h \
	cfg_private.h \
	cfg_server.h \
	cfg_stream.h \
	cfgfile_xml.h \
	child.h \
	child_private.h \
	cmdline.h \
	confine.h \
	confine_private.h \
	control.h \
	ezconfig0.h \
	intake.h \
	intake_private.h \
	landlock.h \
	landlock_private.h \
	log.h \
	log_private.h \
	mdata.h \
	parser.h \
	parser_private.h \
	playlist.h \
	process.h \
	process_private.h \
	program.h \
	programme.h \
	progress.h \
	progress_private.h \
	rate.h \
	reencode.h \
	relay.h \
	relay_private.h \
	seccomp.h \
	seccomp_private.h \
	sender.h \
	sender_private.h \
	status.h \
	stream.h \
	stream_private.h \
	streamer.h \
	streamer_private.h \
	tags.h \
	track.h \
	util.h \
	util_private.h \
	worker.h \
	worker_private.h \
	xalloc.h

libcommon_la_SOURCES = \
	cfg.c \
	cfg_decoder.c \
	cfg_encoder.c \
	cfg_intake.c \
	cfg_msg.c \
	cfg_server.c \
	cfg_stream.c \
	cfgfile_xml.c \
	log.c \
	util.c \
	xalloc.c

check_LTLIBRARIES = libcommon_test.la libezstream_test.la
libcommon_test_la_SOURCES = $(libcommon_la_SOURCES)
libcommon_test_la_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
libcommon_test_la_DEPENDENCIES = $(top_builddir)/compat/libcompat.la
libcommon_test_la_LIBADD = @EZ_LIBS@ \
	$(libcommon_test_la_DEPENDENCIES)

libezstream_la_SOURCES = \
	child.c \
	cmdline.c \
	confine.c \
	control.c \
	intake.c \
	landlock.c \
	mdata.c \
	parser.c \
	playlist.c \
	process.c \
	program.c \
	programme.c \
	progress.c \
	rate.c \
	reencode.c \
	relay.c \
	seccomp.c \
	sender.c \
	status.c \
	stream.c \
	streamer.c \
	tags.c \
	track.c \
	worker.c
libezstream_la_DEPENDENCIES = \
	$(builddir)/libcommon.la \
	$(top_builddir)/compat/libcompat.la
libezstream_la_LIBADD = @EZ_LIBS@ \
	$(libezstream_la_DEPENDENCIES)

libezstream_test_la_SOURCES = $(libezstream_la_SOURCES)
libezstream_test_la_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
libezstream_test_la_DEPENDENCIES = \
	$(builddir)/libcommon_test.la \
	$(top_builddir)/compat/libcompat.la
libezstream_test_la_LIBADD = @EZ_LIBS@ \
	$(libezstream_test_la_DEPENDENCIES)

bin_SCRIPTS	 = ezstream-file.sh
bin_PROGRAMS	 = ezstream ezstream-cfgmigrate

ezstream_SOURCES = ezstream.c
ezstream_DEPENDENCIES = libezstream.la
ezstream_LDADD	 = $(ezstream_DEPENDENCIES)

ezstream_cfgmigrate_SOURCES = ezstream-cfgmigrate.c ezconfig0.c
ezstream_cfgmigrate_DEPENDENCIES = \
	$(builddir)/libcommon.la \
	$(top_builddir)/compat/libcompat.la
ezstream_cfgmigrate_LDADD = @EZ_LIBS@ \
	$(ezstream_cfgmigrate_DEPENDENCIES)

if BUNDLED_IMSG
IMSG_CPPFLAGS	 = -I$(top_srcdir)/compat/imsg
endif
AM_CPPFLAGS	 = @EZ_CPPFLAGS@ $(IMSG_CPPFLAGS) -I$(top_srcdir)/compat
AM_CFLAGS	 = @EZ_CFLAGS@
AM_LDFLAGS	 = @EZ_LDFLAGS@ -avoid-version

CLEANFILES	 = core *.core *~ .*~ *.gcno *.gcda
