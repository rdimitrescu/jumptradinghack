/*
 * Pure user-side helpers of the observer: interval delta, per-CPU
 * aggregation and the JSON sample line. No libbpf, so they can be unit
 * tested without BPF or root (stats_test.c).
 */
#ifndef OBSERVER_STATS_H
#define OBSERVER_STATS_H

#include <stdio.h>
#include <sys/types.h>
#include <linux/types.h>

#include "observer.h"

/* dst += src, field by field. */
void stats_add(struct syscall_stats *dst, const struct syscall_stats *src);

/* dst -= src, field by field. */
void stats_sub(struct syscall_stats *dst, const struct syscall_stats *src);

/* total = sum of the ncpus entries of percpu (one per CPU). */
void stats_sum(struct syscall_stats *total, const struct syscall_stats *percpu,
	       int ncpus);

/*
 * Write the start of one JSON sample line to out: the opening brace and the
 * required keys, up to the closing "]" of syscall_duration_histogram. The
 * caller appends any optional keys (",\"key\":value") and then "}\n".
 */
void stats_print_json_keys(FILE *out, long long timestamp, pid_t pid,
			   const struct syscall_stats *s);

#endif /* OBSERVER_STATS_H */
