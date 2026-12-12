/*
 * I01 (#17) user side: per-syscall breakdown, behind --per-syscall.
 */
#ifndef PERSYS_API_H
#define PERSYS_API_H

#include <sys/types.h>
#include <bpf/libbpf.h>

#define PERSYS_TOP 10 /* syscalls printed per Interval, by count */

/* Load and attach persys.bpf.c for tgid `pid`. 0 on success. */
int persys_open(pid_t pid);
/*
 * Append "per_syscall":{"<name>":{"count":..,"errors":..,"hist":[5]},...}
 * for the Interval: the PERSYS_TOP syscalls with the most calls, most first,
 * then every other syscall that returned an error in the Interval.
 */
void persys_print_keys(void);
struct bpf_object *persys_object(void); /* NULL if not loaded (for --cost) */
void persys_close(void);

#endif /* PERSYS_API_H */
