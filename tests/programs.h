#ifndef EZ_PROGRAMS_H
#define EZ_PROGRAMS_H

#include <stdio.h>

/*
 * Programs that mdata.c and playlist.c start through the worker process.  A
 * test that has none lets them run directly.
 */
void	programs_run_directly(void);
void	programs_fail(void);
void	programs_unreadable(void);
void	programs_restore(void);

#endif /* EZ_PROGRAMS_H */
