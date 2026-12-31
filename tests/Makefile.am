AUTOMAKE_OPTIONS = 1.10 foreign subdir-objects

TESTS		 = \
	check_cfg \
	check_cfg_decoder \
	check_cfg_encoder \
	check_cfg_intake \
	check_cfg_msg \
	check_cfg_server \
	check_cfg_stream \
	check_cfgfile_xml \
	check_child \
	check_cmdline \
	check_confine \
	check_confined \
	check_control \
	check_imsg \
	check_intake \
	check_intake_2 \
	check_intake_3 \
	check_intake_4 \
	check_landlock \
	check_log \
	check_mdata \
	check_parser \
	check_playlist \
	check_process \
	check_program \
	check_programme \
	check_progress \
	check_rate \
	check_reencode \
	check_relay \
	check_seccomp \
	check_sender \
	check_status \
	check_stream \
	check_streamer \
	check_streamer_2 \
	check_tags \
	check_track \
	check_util \
	check_worker \
	check_xalloc
check_PROGRAMS	 = $(TESTS)

noinst_HEADERS = check_cfg.h

check_cfg_SOURCES = check_cfg.c hooks.c hooks.h
check_cfg_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_cfg_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_cfg_LDADD = $(check_cfg_DEPENDENCIES) @CHECK_LIBS@

check_cfg_decoder_SOURCES = check_cfg_decoder.c
check_cfg_decoder_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cfg_decoder_LDADD = $(check_cfg_decoder_DEPENDENCIES) @CHECK_LIBS@

check_cfg_encoder_SOURCES = check_cfg_encoder.c
check_cfg_encoder_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cfg_encoder_LDADD = $(check_cfg_encoder_DEPENDENCIES) @CHECK_LIBS@

check_cfg_intake_SOURCES = check_cfg_intake.c
check_cfg_intake_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cfg_intake_LDADD = $(check_cfg_intake_DEPENDENCIES) @CHECK_LIBS@

check_cfg_msg_SOURCES = check_cfg_msg.c hooks.c hooks.h
check_cfg_msg_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_cfg_msg_DEPENDENCIES = $(top_builddir)/src/libcommon_test.la
check_cfg_msg_LDADD = $(check_cfg_msg_DEPENDENCIES) @CHECK_LIBS@

check_cfg_server_SOURCES = check_cfg_server.c
check_cfg_server_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cfg_server_LDADD = $(check_cfg_server_DEPENDENCIES) @CHECK_LIBS@

check_cfg_stream_SOURCES = check_cfg_stream.c
check_cfg_stream_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cfg_stream_LDADD = $(check_cfg_stream_DEPENDENCIES) @CHECK_LIBS@

check_cfgfile_xml_SOURCES = check_cfgfile_xml.c hooks.c hooks.h
check_cfgfile_xml_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_cfgfile_xml_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_cfgfile_xml_LDADD = $(check_cfgfile_xml_DEPENDENCIES) @CHECK_LIBS@

check_child_SOURCES = check_child.c hooks.c hooks.h
check_child_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_child_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_child_LDADD = $(check_child_DEPENDENCIES) @CHECK_LIBS@

check_cmdline_SOURCES = check_cmdline.c
check_cmdline_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_cmdline_LDADD = $(check_cmdline_DEPENDENCIES) @CHECK_LIBS@

check_confine_SOURCES = check_confine.c hooks.c hooks.h
check_confine_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_confine_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_confine_LDADD = $(check_confine_DEPENDENCIES) @CHECK_LIBS@

check_confined_SOURCES = check_confined.c
check_confined_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_confined_LDADD = $(check_confined_DEPENDENCIES) @CHECK_LIBS@

check_control_SOURCES = check_control.c hooks.c hooks.h
check_control_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_control_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_control_LDADD = $(check_control_DEPENDENCIES) @CHECK_LIBS@

check_imsg_SOURCES = check_imsg.c
check_imsg_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_imsg_LDADD = $(check_imsg_DEPENDENCIES) @CHECK_LIBS@

check_intake_SOURCES = check_intake.c hooks.c hooks.h script.c script.h
check_intake_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=1
check_intake_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_intake_LDADD = $(check_intake_DEPENDENCIES) @CHECK_LIBS@

check_intake_2_SOURCES = $(check_intake_SOURCES)
check_intake_2_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=2
check_intake_2_DEPENDENCIES = $(check_intake_DEPENDENCIES)
check_intake_2_LDADD = $(check_intake_LDADD)

check_intake_3_SOURCES = $(check_intake_SOURCES)
check_intake_3_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=3
check_intake_3_DEPENDENCIES = $(check_intake_DEPENDENCIES)
check_intake_3_LDADD = $(check_intake_LDADD)

check_intake_4_SOURCES = $(check_intake_SOURCES)
check_intake_4_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=4
check_intake_4_DEPENDENCIES = $(check_intake_DEPENDENCIES)
check_intake_4_LDADD = $(check_intake_LDADD)

check_landlock_SOURCES = check_landlock.c hooks.c hooks.h
check_landlock_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_landlock_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_landlock_LDADD = $(check_landlock_DEPENDENCIES) @CHECK_LIBS@

check_log_SOURCES = check_log.c hooks.c hooks.h
check_log_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_log_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_log_LDADD	 = $(check_log_DEPENDENCIES) @CHECK_LIBS@

check_mdata_SOURCES = check_mdata.c hooks.c hooks.h
check_mdata_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_mdata_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_mdata_LDADD = $(check_mdata_DEPENDENCIES) @CHECK_LIBS@

check_parser_SOURCES = check_parser.c hooks.c hooks.h
check_parser_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_parser_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_parser_LDADD = $(check_parser_DEPENDENCIES) @CHECK_LIBS@

check_playlist_SOURCES = check_playlist.c hooks.c hooks.h
check_playlist_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_playlist_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_playlist_LDADD = $(check_playlist_DEPENDENCIES) @CHECK_LIBS@

check_process_SOURCES = check_process.c hooks.c hooks.h
check_process_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_process_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_process_LDADD = $(check_process_DEPENDENCIES) @CHECK_LIBS@

check_program_SOURCES = check_program.c hooks.c hooks.h
check_program_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_program_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_program_LDADD = $(check_program_DEPENDENCIES) @CHECK_LIBS@

check_programme_SOURCES = check_programme.c hooks.c hooks.h
check_programme_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_programme_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_programme_LDADD = $(check_programme_DEPENDENCIES) @CHECK_LIBS@

check_progress_SOURCES = check_progress.c hooks.c hooks.h
check_progress_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_progress_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_progress_LDADD = $(check_progress_DEPENDENCIES) @CHECK_LIBS@

check_rate_SOURCES = check_rate.c
check_rate_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_rate_LDADD = $(check_rate_DEPENDENCIES) @CHECK_LIBS@

check_reencode_SOURCES = check_reencode.c hooks.c hooks.h
check_reencode_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_reencode_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_reencode_LDADD = $(check_reencode_DEPENDENCIES) @CHECK_LIBS@

check_relay_SOURCES = check_relay.c
check_relay_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_relay_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_relay_LDADD = $(check_relay_DEPENDENCIES) @CHECK_LIBS@

check_seccomp_SOURCES = check_seccomp.c hooks.c hooks.h
check_seccomp_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_seccomp_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_seccomp_LDADD = $(check_seccomp_DEPENDENCIES) @CHECK_LIBS@

check_sender_SOURCES = check_sender.c hooks.c hooks.h script.c script.h
check_sender_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_sender_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_sender_LDADD = $(check_sender_DEPENDENCIES) @CHECK_LIBS@

check_status_SOURCES = check_status.c hooks.c hooks.h
check_status_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_status_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_status_LDADD = $(check_status_DEPENDENCIES) @CHECK_LIBS@

check_stream_SOURCES = check_stream.c hooks.c hooks.h
check_stream_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_stream_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_stream_LDADD = $(check_stream_DEPENDENCIES) @CHECK_LIBS@

check_streamer_SOURCES = check_streamer.c hooks.c hooks.h
check_streamer_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=1
check_streamer_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_streamer_LDADD = $(check_streamer_DEPENDENCIES) @CHECK_LIBS@

check_streamer_2_SOURCES = $(check_streamer_SOURCES)
check_streamer_2_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS -DPART=2
check_streamer_2_DEPENDENCIES = $(check_streamer_DEPENDENCIES)
check_streamer_2_LDADD = $(check_streamer_LDADD)

check_tags_SOURCES = check_tags.c hooks.c hooks.h
check_tags_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_tags_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_tags_LDADD = $(check_tags_DEPENDENCIES) @CHECK_LIBS@

check_track_SOURCES = check_track.c hooks.c hooks.h
check_track_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_track_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_track_LDADD = $(check_track_DEPENDENCIES) @CHECK_LIBS@

check_util_SOURCES = check_util.c hooks.c hooks.h
check_util_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_util_DEPENDENCIES = $(top_builddir)/src/libcommon_test.la
check_util_LDADD = $(check_util_DEPENDENCIES) @CHECK_LIBS@

$(top_builddir)/src/libcommon_test.la: FORCE
	cd $(top_builddir)/src && $(MAKE) $(AM_MAKEFLAGS) libcommon_test.la

$(top_builddir)/src/libezstream_test.la: \
    $(top_builddir)/src/libcommon_test.la FORCE
	cd $(top_builddir)/src && $(MAKE) $(AM_MAKEFLAGS) libezstream_test.la

FORCE:

check_worker_SOURCES = check_worker.c hooks.c hooks.h
check_worker_CPPFLAGS = $(AM_CPPFLAGS) -DEZ_TEST_HOOKS
check_worker_DEPENDENCIES = $(top_builddir)/src/libezstream_test.la
check_worker_LDADD = $(check_worker_DEPENDENCIES) @CHECK_LIBS@

check_xalloc_SOURCES = check_xalloc.c
check_xalloc_DEPENDENCIES = $(top_builddir)/src/libezstream.la
check_xalloc_LDADD = $(check_xalloc_DEPENDENCIES) @CHECK_LIBS@

if BUNDLED_IMSG
IMSG_CPPFLAGS	 = -I$(top_srcdir)/compat/imsg
endif
AM_CPPFLAGS	 = @EZ_CPPFLAGS@ $(IMSG_CPPFLAGS) \
	-I$(top_srcdir)/compat \
	-I$(top_srcdir)/src \
	-I$(top_builddir)/src
AM_CFLAGS	 = @EZ_CFLAGS@ @CHECK_CFLAGS@ \
	-DSRCDIR="\"$(srcdir)\"" \
	-DBUILDDIR="\"$(builddir)\"" \
	-DEXAMPLESDIR="\"$(top_srcdir)/examples\""
AM_LDFLAGS	 = @EZ_LDFLAGS@

EXTRA_DIST	 = \
	config-bad.xml \
	config-bad2.xml \
	config-bad3.xml \
	config-bad4.xml \
	config-bad5.xml \
	config-bad6.xml \
	config-bad7.xml \
	config-unknown.xml \
	playlist-bad.txt \
	playlist-bad2.txt \
	playlist.txt \
	null.raw \
	test01-artist+album+title.ogg \
	test02-whitespace.ogg \
	test03-apostrophe.ogg \
	test04-backticks.ogg \
	test05-spawnshell.ogg \
	test06-shellvar.ogg \
	test07-japanese.ogg \
	test08-arabic.ogg \
	test09-apostrophe+spawnshell.ogg \
	test10-apostrophe+backticks.ogg \
	test11-artist+album.ogg \
	test12-artist.ogg \
	test13-album+title.ogg \
	test14-album.ogg \
	test15-title.ogg \
	test16-nometa.ogg \
	.test17ogg \
	test18-emptymeta.ogg \
	test19-onlywhitespace.ogg

CLEANFILES	 = *~ *.core core *.gcno *.gcda
