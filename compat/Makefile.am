AUTOMAKE_OPTIONS = 1.10 foreign subdir-objects

noinst_LTLIBRARIES = libcompat.la
noinst_HEADERS	 = compat.h
libcompat_la_SOURCES =
libcompat_la_DEPENDENCIES = @LTLIBOBJS@
libcompat_la_LIBADD = $(libcompat_la_DEPENDENCIES)

if BUNDLED_IMSG
noinst_LTLIBRARIES += libimsg.la
libcompat_la_DEPENDENCIES += libimsg.la
endif
libimsg_la_SOURCES = \
	imsg/htonll.c \
	imsg/imsg-buffer.c \
	imsg/imsg.c \
	imsg/imsg.h \
	imsg/ntohll.c
libimsg_la_CFLAGS = $(AM_CFLAGS) @IMSG_CFLAGS@

AM_CPPFLAGS	 = @EZ_CPPFLAGS@
AM_CFLAGS	 = @EZ_CFLAGS@
AM_LDFLAGS	 = @EZ_LDFLAGS@ -avoid-version

CLEANFILES	 = *~ *.core core *.gcno *.gcda
