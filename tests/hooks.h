#ifndef EZ_HOOKS_H
#define EZ_HOOKS_H

#include <stdio.h>

void	hooks_trust_environment(void);
void	hooks_restore(void);
void	hooks_codeset(const char *);
void	hooks_capture_log(void);
const char *
	hooks_logged(void);
int	hooks_logged_priority(void);
int	hooks_next_fd(void);
int	hooks_exchange_settings(void);

FILE *	hooks_popen_fail(const char *, const char *);
FILE *	hooks_popen_unreadable(const char *, const char *);
int	hooks_pclose_fclose(FILE *);

#endif /* EZ_HOOKS_H */
