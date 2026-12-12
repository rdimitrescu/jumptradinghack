/* A1 per-message latency (A2 breakdown, A3 culprit): interface used by main.c. */
#ifndef BLAME_API_H
#define BLAME_API_H

#include <stdbool.h>
#include <sys/types.h>

/* What to print (from the CLI, #47). Filters only drop message event lines. */
struct blame_cfg {
	bool breakdown;	       /* A2 keys in events and Samples */
	bool culprit;	       /* A3: who held the consumer's CPU */
	bool rank;	       /* B: fix ranking (needs culprit) */
	bool diagnose;	       /* D: findings (needs culprit) */
	double slower_than_us; /* 0 = all messages */
	char symbol[8];	       /* "" = all symbols */
};

/* Call before blame_open(); defaults: no breakdown, no filters. */
void blame_configure(const struct blame_cfg *cfg);

/* Load and attach for `pid`; 0 on success. Failure is not fatal for main.c. */
int blame_open(pid_t pid);
/* Pollable fd that becomes readable when message events are pending, or -1. */
int blame_fd(void);
/* Print pending message events (one JSON line each). */
void blame_consume(void);
/* Append ,"messages":... keys to the current Sample line; reset the Interval. */
void blame_print_keys(void);
void blame_close(void);
/* B (#10): print the run's {"event":"fix_ranking",...} line (--rank only). */
void blame_print_rank(void);
/* C (#11): the loaded BPF object (or NULL), and the last Interval's messages. */
struct bpf_object *blame_object(void);
unsigned long long blame_last_messages(void);

#endif /* BLAME_API_H */
