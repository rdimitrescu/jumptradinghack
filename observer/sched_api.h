/*
 * I05/I06 (#21, #22) user side: CPU time, context switches and CPU
 * migrations of the Target, behind --sched. All from sched.bpf.c.
 */
#ifndef SCHED_API_H
#define SCHED_API_H

#include <sys/types.h>
#include <bpf/libbpf.h>

/* Load and attach sched.bpf.c for tgid `pid`. 0 on success. */
int sched_open(pid_t pid);
/*
 * Append the keys for the Interval to the Sample line:
 *   "cpu_time_ms" (cumulative), "cpu_percent" (this Interval, can exceed
 *   100 with several threads), "context_switches", "voluntary_switches",
 *   "involuntary_switches", "cpu_migrations" (this Interval).
 */
void sched_print_keys(void);
/*
 * DI6 (#54): run totals for D, since attach up to the last Sample (the
 * cumulative values sched_print_keys() printed last), so they equal the sum
 * of the Interval keys. All 0 before the first Sample.
 */
struct sched_totals {
	unsigned long long cpu_ns;  /* the last "cpu_time_ms" */
	unsigned long long wall_ns; /* attach to the last Sample */
	unsigned long long voluntary;
	unsigned long long involuntary;
	unsigned long long migrations;
};
/* Fill `t`. 0 on success, -1 if --sched is not loaded. */
int sched_run_totals(struct sched_totals *t);
struct bpf_object *sched_object(void); /* NULL if not loaded (for --cost) */
void sched_close(void);

#endif /* SCHED_API_H */
