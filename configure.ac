dnl ###########
dnl ## SETUP ###########################################################
dnl ###########

AC_INIT([ezstream], [1.1.1], [https://gitlab.xiph.org/xiph/ezstream/issues])
AC_PREREQ([2.69])
AC_CONFIG_SRCDIR([src/ezstream.c])
AC_CONFIG_AUX_DIR([build-aux])
AM_INIT_AUTOMAKE
AC_CONFIG_HEADERS([src/config.h])
AC_CONFIG_LIBOBJ_DIR([compat])
AM_MAINTAINER_MODE
AC_USE_SYSTEM_EXTENSIONS
AC_PROG_CC_STDC
AC_PROG_FGREP
AC_CANONICAL_HOST

SOURCE_DATE=$(date '+%B %d, %Y')
if test -n "${SOURCE_DATE_EPOCH}"; then
	if test -n "$(date --version 2> /dev/null | head -n 1 | grep GNU)"; then
		SOURCE_DATE="$(LC_ALL=C date -u -d "@${SOURCE_DATE_EPOCH}" '+%B %d, %Y')"
	else
		# Assume BSD date
		SOURCE_DATE="$(LC_ALL=C date -u -r "${SOURCE_DATE_EPOCH}" '+%B %d, %Y')"
	fi
fi
AC_SUBST([SOURCE_DATE])

EXAMPLES_DIR="\$(datadir)/examples/${PACKAGE_TARNAME}"
AC_ARG_ENABLE([examplesdir],
	[AS_HELP_STRING([--enable-examplesdir=DIR],
		[examples installation directory (default: DATADIR/examples/ezstream)])],
[case "$enableval" in
	yes) ;;
	no) AC_MSG_ERROR([Must have an install directory for the examples.]) ;;
	*) EXAMPLES_DIR="$enableval" ;;
esac], [])
AC_SUBST([EXAMPLES_DIR])

LT_INIT
AC_SUBST([LIBTOOL_DEPS])

EZ_CFLAGS=""
EZ_CPPFLAGS=""
EZ_LDFLAGS=""
EZ_LIBS=""
IMSG_CFLAGS=""

AC_SYS_LARGEFILE

PKG_CHECK_MODULES([CHECK], [check >= 0.9.4])


dnl ##############
dnl ## COMPILER ########################################################
dnl ##############

if test -n "${GCC}"; then
	for _flag in Wall W Wshadow Wconversion Wmissing-declarations \
	    Wmissing-prototypes Wstrict-prototypes
	do
		AX_CHECK_CFLAG([${_flag}],
			[AX_UNIQVAR_APPEND([EZ_CFLAGS], [-${_flag}])], [])
	done
	AX_CHECK_CFLAG([Wformat=2],
		[AX_UNIQVAR_APPEND([EZ_CFLAGS], [-Wformat=2])],
		[
		  AX_CHECK_CFLAG([Wformat],
			[AX_UNIQVAR_APPEND([EZ_CFLAGS], [-Wformat])], [])
		])
	AX_CHECK_CFLAG([Wno-conversion], [IMSG_CFLAGS="-Wno-conversion"], [])
else
	case "${host}" in
	*-irix*)
		EZ_CFLAGS="-fullwarn"
		;;
	*-solaris*)
		EZ_CFLAGS="-v"
		;;
	*)
		;;
	esac
fi

have_attributes=no
CFG_ATTRIBUTE_UNUSED=0
AX_FUNC_ATTRIBUTE_UNUSED([
	CFG_ATTRIBUTE_UNUSED=1
	have_attributes=yes
], [])
AC_SUBST([CFG_ATTRIBUTE_UNUSED])

CFG_HAVE_ATTRIBUTES=0
CFG_ATTRIBUTE_FORMAT=0
CFG_ATTRIBUTE_NONNULL=0
if test x"${have_attributes}" = "xyes"; then
	CFG_HAVE_ATTRIBUTES=1
	AX_FUNC_ATTRIBUTE([const char *a, ...],
		[format], [(printf, 1, 2)],
		[CFG_ATTRIBUTE_FORMAT=1], [])
	AX_FUNC_ATTRIBUTE([const char *a],
		[nonnull], [(1)],
		[CFG_ATTRIBUTE_NONNULL=1], [])
fi
AC_SUBST([CFG_HAVE_ATTRIBUTES])
AC_SUBST([CFG_ATTRIBUTE_FORMAT])
AC_SUBST([CFG_ATTRIBUTE_NONNULL])

AC_C_CONST
AC_C_VOLATILE

want_asan="no"
AC_ARG_WITH([asan],
	[AS_HELP_STRING([--with-asan=yes],
		[build with AddressSanitizer (for debugging) (default: no)])],
	[
case "${withval}" in
	no)
		;;
	*)
		want_asan="yes"
		;;
esac
	]
)
if test x"${want_asan}" = "xyes"; then
	AX_UNIQVAR_APPEND([EZ_CFLAGS], [-fsanitize=address -fno-omit-frame-pointer])
	AX_UNIQVAR_APPEND([EZ_LDFLAGS], [-fsanitize=address -fno-omit-frame-pointer])
fi

dnl #############
dnl ## HEADERS #########################################################
dnl #############

AC_CHECK_HEADERS([ \
	sys/random.h sys/time.h libgen.h \
], [], [],
[
#ifdef HAVE_SYS_TYPES_H
# include <sys/types.h>
#endif
])


dnl ###########
dnl ## TYPES ###########################################################
dnl ###########

AC_TYPE_SIZE_T
AC_TYPE_SSIZE_T


dnl ###############
dnl ## LIBRARIES #######################################################
dnl ###############

AC_CHECK_LIB([gen], [basename],
	[AX_UNIQVAR_PREPEND([EZ_LIBS], [-lgen]) ])

AX_CHECK_LIBSHOUT([], [],
	[AC_MSG_ERROR([libshout is missing], [1])])
AX_UNIQVAR_APPEND([EZ_CPPFLAGS], [${LIBSHOUT_CPPFLAGS}])
AX_UNIQVAR_APPEND([EZ_CFLAGS], [${LIBSHOUT_CFLAGS}])
AX_UNIQVAR_APPEND([EZ_LDFLAGS], [${LIBSHOUT_LDFLAGS}])
AX_UNIQVAR_PREPEND([EZ_LIBS], [${LIBSHOUT_LIBS}])

AX_CHECK_LIBXML2([>= 2.9.5], [],
	[AC_MSG_ERROR([libxml 2.9.5 or newer is missing], [1])])
AX_UNIQVAR_APPEND([EZ_CPPFLAGS], [${LIBXML2_CPPFLAGS}])
AX_UNIQVAR_APPEND([EZ_CFLAGS], [${LIBXML2_CFLAGS}])
AX_UNIQVAR_APPEND([EZ_LDFLAGS], [${LIBXML2_LDFLAGS}])
AX_UNIQVAR_PREPEND([EZ_LIBS], [${LIBXML2_LIBS}])

AX_CHECK_TAGLIB_C([], [],
	[AC_MSG_ERROR([libtag_c is missing], [1])])
AX_UNIQVAR_APPEND([EZ_CFLAGS], [${TAGLIB_CFLAGS}])
AX_UNIQVAR_APPEND([EZ_CPPFLAGS], [${TAGLIB_CPPFLAGS}])
AX_UNIQVAR_APPEND([EZ_LDFLAGS], [${TAGLIB_LDFLAGS}])
AX_UNIQVAR_PREPEND([EZ_LIBS], [${TAGLIB_C_LIBS}])

EZ_LIBICONV=""
AM_ICONV
if test -n "${LTLIBICONV}"; then
	EZ_LIBICONV="${LTLIBICONV}"
else
	EZ_LIBICONV="${LIBICONV}"
fi
AX_UNIQVAR_APPEND([EZ_CPPFLAGS], [$INCICONV])
AX_UNIQVAR_PREPEND([EZ_LIBS], [$EZ_LIBICONV])
use_iconv="No"
if test x"${am_cv_func_iconv}" = "xyes"; then
	use_iconv="Yes"
fi


dnl #######################
dnl ## FUNCTIONS / MACROS ##############################################
dnl #######################

AC_CHECK_FUNCS([ \
	arc4random \
	getrandom \
])

AC_REPLACE_FUNCS([ \
	closefrom \
	explicit_bzero \
	freezero \
	getopt \
	reallocarray \
	strlcat \
	strlcpy \
	strtonum \
])

AS_IF([test x"${ac_cv_func_closefrom}" != "xyes"], [
	AC_CHECK_HEADERS([dirent.h fcntl.h libproc.h])
	AC_CHECK_FUNCS([dirfd proc_pidinfo sysconf])
	AC_MSG_CHECKING([for /proc/PID])
	AS_IF([test x"${cross_compiling}" = "xno" && test -d "/proc/$$"], [
		AC_DEFINE([HAVE_PROC_PID], [1],
			[Define to 1 if /proc has a directory for each process.])
		AC_MSG_RESULT([yes])
	], [AC_MSG_RESULT([no])])
])

AC_CHECK_FUNC([clock_gettime], [], [
	AC_CHECK_LIB([rt], [clock_gettime], [
		AX_UNIQVAR_PREPEND([EZ_LIBS], [-lrt])
	])
])

AC_CHECK_LIB([util], [imsgbuf_get], [
	AC_DEFINE([HAVE_IMSG], [1], [Define to 1 if libutil has imsg.])
	AX_UNIQVAR_PREPEND([EZ_LIBS], [-lutil])
	use_imsg="libutil"
], [use_imsg="bundled"])
AM_CONDITIONAL([BUNDLED_IMSG], [test x"${use_imsg}" = "xbundled"])


dnl #################
dnl ## CONFINEMENT #####################################################
dnl #################

dnl AddressSanitizer and process confinement have conflicting requirements
want_confinement="yes"
AS_IF([test x"${want_asan}" = "xyes"], [want_confinement="no"])
AC_ARG_WITH([confinement],
	[AS_HELP_STRING([--without-confinement],
		[do not restrict ezstream's processes (default with --with-asan)])],
	[want_confinement="${withval}"], [])
AS_IF([test x"${want_confinement}" = "xno"], [
	AC_DEFINE([WITHOUT_CONFINEMENT], [1],
		[Define to 1 to leave ezstream's processes unrestricted.])
])

confinement="No"
landlock_lacks=""
seccomp_lacks=""
if test x"${want_confinement}" != "xno"; then
	AC_CHECK_FUNCS([pledge unveil])
	AS_IF([test x"${ac_cv_func_pledge}${ac_cv_func_unveil}" = "xyesyes"],
		[confinement="pledge, unveil"])

	case "${host_os}" in
	linux*)
		AC_CHECK_DECL([SYS_landlock_create_ruleset], [
			AC_DEFINE([HAVE_LANDLOCK], [1],
				[Define to 1 if the system knows the calls of Landlock.])
		], [landlock_lacks="system headers are too old"],
			[#include <sys/syscall.h>])

		seccomp_lacks="not supported on this processor"
		AC_CHECK_HEADERS([linux/audit.h linux/filter.h linux/seccomp.h],
			[], [seccomp_lacks="kernel headers are missing"])
		AC_MSG_CHECKING([for the processor's name for seccomp])
		for _arch in \
		    "X86_64 defined(__x86_64__) && !defined(__ILP32__)" \
		    "AARCH64 defined(__AARCH64EL__) && defined(__LP64__)" \
		    "ARM defined(__ARM_EABI__) && defined(__ARMEL__)" \
		    "RISCV64 defined(__riscv) && defined(__LP64__)"
		do
			AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#if !(${_arch#* })
# error
#endif
]], [[return (AUDIT_ARCH_${_arch%% *} == PR_SET_SECCOMP);]])], [
				seccomp_arch="AUDIT_ARCH_${_arch%% *}"
				seccomp_lacks=""
				break
			], [seccomp_arch="unknown"])
		done
		AC_MSG_RESULT([${seccomp_arch}])
		AS_IF([test -z "${seccomp_lacks}"], [
			AC_DEFINE_UNQUOTED([SECCOMP_ARCH], [${seccomp_arch}],
				[Define to the processor's name in linux/audit.h to use seccomp.])
		])

		AC_RUN_IFELSE([AC_LANG_SOURCE([[
#include <sys/types.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#ifdef SECCOMP_ARCH
# include <linux/seccomp.h>
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int
main(void)
{
	FILE	*file = fopen("conftest.lacks", "w");

	if (!file)
		return (1);
#ifdef HAVE_LANDLOCK
	if (0 > syscall(SYS_landlock_create_ruleset, (void *)0, (size_t)0, 1U))
		fprintf(file, "Landlock: %s\n", EOPNOTSUPP == errno ?
		    "turned off in this kernel" : ENOSYS == errno ?
		    "not in this kernel" : strerror(errno));
#endif
#ifdef SECCOMP_ARCH
	(void)prctl(PR_SET_SECCOMP, (unsigned long)SECCOMP_MODE_FILTER,
	    (void *)0, 0UL, 0UL);
	if (EFAULT != errno)
		fprintf(file, "seccomp: %s\n", EINVAL == errno ?
		    "not in this kernel" : strerror(errno));
#endif
	return (0 != fclose(file));
}
]])], [
			test -n "${landlock_lacks}" ||
			    landlock_lacks="$(sed -n 's/^Landlock: //p' conftest.lacks)"
			test -n "${seccomp_lacks}" ||
			    seccomp_lacks="$(sed -n 's/^seccomp: //p' conftest.lacks)"
		], [], [:])

		case "${landlock_lacks:+x}-${seccomp_lacks:+x}" in
		-)	confinement="Landlock, seccomp" ;;
		-x)	confinement="Landlock" ;;
		x-)	confinement="seccomp" ;;
		esac
		;;
	esac
fi


dnl ##################
dnl ## MISCELLANEOUS ###################################################
dnl ##################

AX_CHECK___PROGNAME


dnl ############
dnl ## OUTPUT ##########################################################
dnl ############

AC_SUBST([EZ_CPPFLAGS])
AC_SUBST([EZ_CFLAGS])
AC_SUBST([EZ_LDFLAGS])
AC_SUBST([EZ_LIBS])
AC_SUBST([IMSG_CFLAGS])

AC_CONFIG_FILES([
	Makefile
	build-aux/Makefile
	compat/Makefile
	doc/Makefile
	doc/ezstream-cfgmigrate.1.in
	doc/ezstream-file.sh.1.in
	doc/ezstream.1.in
	examples/Makefile
	m4/Makefile
	src/Makefile
	src/attr_config.h
	src/ezstream-file.sh
	tests/Makefile
])

AC_OUTPUT

cat << __EOT

${PACKAGE_STRING} has been configured successfully.

Configuration:
    Charset conversion support ......... : ${use_iconv}
    imsg implementation ................ : ${use_imsg}
    Confinement ........................ : ${confinement}
    Prefix ............................. : ${prefix}
    AddressSanitizer (for debugging) ... : ${want_asan}

__EOT

AS_IF([test -n "${landlock_lacks}"],
	[AC_MSG_WARN([confinement: Landlock: ${landlock_lacks}])])
AS_IF([test -n "${seccomp_lacks}"],
	[AC_MSG_WARN([confinement: seccomp: ${seccomp_lacks}])])
