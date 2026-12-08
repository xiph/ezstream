#ifndef EZ_HOOKS_H
#define EZ_HOOKS_H

#include <stdio.h>

void	hooks_trust_environment(void);
void	hooks_restore(void);
void	hooks_codeset(const char *);

FILE *	hooks_popen_fail(const char *, const char *);
FILE *	hooks_popen_unreadable(const char *, const char *);
int	hooks_pclose_fclose(FILE *);

#endif /* EZ_HOOKS_H */
