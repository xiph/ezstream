#ifndef EZ_COMPAT_H
#define EZ_COMPAT_H

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <sys/types.h>

#ifndef HAVE_CLOSEFROM
void	closefrom(int);
#endif /* !HAVE_CLOSEFROM */

#ifndef HAVE_EXPLICIT_BZERO
void	explicit_bzero(void *, size_t);
#endif /* !HAVE_EXPLICIT_BZERO */

#ifndef HAVE_FREEZERO
void	freezero(void *, size_t);
#endif /* !HAVE_FREEZERO */

#ifndef HAVE_GETOPT
extern int	 opterr;
extern int	 optind;
extern int	 optopt;
extern int	 optreset;
extern char	*optarg;

int	getopt(int, char * const *, const char *);
#endif /* !HAVE_GETOPT */

#ifndef HAVE_IMSG
# include <sys/queue.h>
# include <limits.h>
# include <stdint.h>

# ifndef IOV_MAX
#  define IOV_MAX	16	/* the least POSIX allows */
# endif /* !IOV_MAX */

# undef htonll
# undef ntohll
uint64_t htonll(uint64_t);
uint64_t ntohll(uint64_t);
#endif /* !HAVE_IMSG */

#ifndef HAVE_STRLCAT
size_t strlcat(char *, const char *, size_t);
#endif /* !HAVE_STRLCAT */

#ifndef HAVE_STRLCPY
size_t strlcpy(char *, const char *, size_t);
#endif /* !HAVE_STRLCPY */

#ifndef HAVE_STRTONUM
long long strtonum(const char *, long long, long long, const char **);
#endif /* !HAVE_STROTONUM */

#ifndef HAVE_REALLOCARRAY
void *	reallocarray(void *, size_t, size_t);
#endif /* !HAVE_REALLOCARRAY */

#endif /* EZ_COMPAT_H */
