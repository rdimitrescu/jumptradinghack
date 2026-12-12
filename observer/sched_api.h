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
struct bpf_object *sched_object(void); /* NULL if not loaded (for --cost) */
void sched_close(void);

#endif /* SCHED_API_H */
