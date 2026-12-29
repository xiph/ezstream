#ifndef EZ_HOOKS_H
#define EZ_HOOKS_H

#include <stddef.h>
#include <stdio.h>

void	hooks_trust_environment(void);
void	hooks_restore(void);
void	hooks_codeset(const char *);
void	hooks_capture_log(void);
const char *
	hooks_logged(void);
int	hooks_logged_priority(void);
int	hooks_next_fd(void);
int	hooks_is_null(int);
int	hooks_exchange_settings(void);
void	hooks_capture_stdout(const char *);
char *	hooks_stdout(const char *);
char *	hooks_pack(size_t *, int, const char *const [6]);


#endif /* EZ_HOOKS_H */
