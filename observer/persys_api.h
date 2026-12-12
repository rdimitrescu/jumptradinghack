/*
 * I01 (#17) user side: per-syscall breakdown, behind --per-syscall.
 */
#ifndef PERSYS_API_H
#define PERSYS_API_H

#include <sys/types.h>
#include <bpf/libbpf.h>

#include "persys.h"

#define PERSYS_TOP 10 /* syscalls printed per Interval, by count */

/* Load and attach persys.bpf.c for tgid `pid`. 0 on success. */
int persys_open(pid_t pid);
/*
 * Append "per_syscall":{"<name>":{"count":..,"errors":..,"hist":[5]},...}
 * for the Interval: the PERSYS_TOP syscalls with the most calls, most first,
 * then every other syscall that returned an error in the Interval.
 */
void persys_print_keys(void);
/*
 * DI6 (#54): run totals for D, per syscall, since attach up to the last
 * Sample (the cumulative values persys_print_keys() took its deltas from),
 * so they equal the sum of the Interval deltas, printed or not.
 */
struct persys_total {
	unsigned int nr;
	const char *name; /* static; NULL if the number has no name */
	struct persys_stats stats;
};
/*
 * Fill `out` with up to `max` syscalls that were called at least once,
 * by syscall number. Returns how many, or -1 if --per-syscall is not loaded.
 */
int persys_run_totals(struct persys_total *out, int max);
struct bpf_object *persys_object(void); /* NULL if not loaded (for --cost) */
void persys_close(void);

#endif /* PERSYS_API_H */
