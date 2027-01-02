/*
 * Copyright (C) 2026 - 2027 Moritz Grimm <mgrimm@mrsserver.net>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifndef EZ_PROCESS_H
#define EZ_PROCESS_H

#include <sys/types.h>

#include <unistd.h>

#define PROCESS_PARENT_CHANNEL	(STDERR_FILENO + 1)
#define PROCESS_NO_INPUT	(-1)

struct process {
	pid_t	pid;
	pid_t	watcher;
	int	lifeline;
};

struct process_child {
	pid_t	pid;
	int	channel;
};

char *	process_path(const char *);
int	process_start(struct process *, const char *, const char *,
	    char *const []);
int	process_channel(int [2]);
int	process_start_child(struct process_child *, const char *,
	    char *const [], int);
char **	process_environment_create(const char *, const char *);
void	process_environment_destroy(char *[]);
int	process_start_shell(const char *, int, int, char *const [], pid_t *);
int	process_rewatch(struct process *, const char *);
void	process_unwatch(struct process *);
int	process_group_exists(pid_t);

void	process_log_start(const char *, pid_t, const char *, char *const []);
void	process_log_watcher(const struct process *, const char *);

int	process_is_watcher(int, char *[]);
int	process_watch(void);

#endif /* EZ_PROCESS_H */
