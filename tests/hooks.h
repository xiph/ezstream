#ifndef __HOOKS_H__
#define __HOOKS_H__

#include <stdio.h>

void	hooks_trust_environment(void);
void	hooks_restore(void);

FILE *	hooks_popen_fail(const char *, const char *);
FILE *	hooks_popen_unreadable(const char *, const char *);
int	hooks_pclose_fclose(FILE *);

#endif /* __HOOKS_H__ */
