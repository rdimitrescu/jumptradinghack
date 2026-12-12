/* A1 per-message latency: interface used by main.c. */
#ifndef BLAME_API_H
#define BLAME_API_H

#include <sys/types.h>

/* Load and attach for `pid`; 0 on success. Failure is not fatal for main.c. */
int blame_open(pid_t pid);
/* Pollable fd that becomes readable when message events are pending, or -1. */
int blame_fd(void);
/* Print pending message events (one JSON line each). */
void blame_consume(void);
/* Append ,"messages":... keys to the current Sample line; reset the Interval. */
void blame_print_keys(void);
void blame_close(void);

#endif /* BLAME_API_H */
