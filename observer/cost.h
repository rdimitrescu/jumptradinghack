/*
 * C (#11): the observer's own cost. Enables BPF run-time stats and appends,
 * to every Sample, how much CPU time the observer's BPF programs used in the
 * Interval. Read with bpf_prog_get_info_by_fd(), not from /proc.
 */
#ifndef COST_H
#define COST_H

#include <bpf/libbpf.h>

/*
 * Turn on BPF_STATS_RUN_TIME and keep its fd open until cost_close().
 * 0 on success; on failure (old kernel, no CAP_SYS_ADMIN) the cost keys are
 * left out and nothing else changes.
 */
int cost_open(void);
/* Track every loaded program of obj (call after load). NULL is ignored. */
void cost_add_object(const struct bpf_object *obj);
/*
 * Append the cost keys for the Interval to the Sample line:
 *   "bpf_run_time_ns", "bpf_run_cnt", "bpf_ns_per_syscall" (syscalls > 0),
 *   "bpf_ns_per_message" (messages > 0), "bpf_progs" (per program).
 */
void cost_print_keys(unsigned long long syscalls, unsigned long long messages);
/*
 * DI10 (#58): run totals since cost_open() up to the last Sample, i.e. the
 * sums of the Samples' bpf_run_time_ns and of the messages passed to
 * cost_print_keys(). 0 on success; -1 if the cost keys are off.
 */
int cost_run_totals(unsigned long long *run_time_ns,
		    unsigned long long *messages);
void cost_close(void);

#endif /* COST_H */
