/* I01 (#17): types shared by persys.bpf.c and persys.c. */
#ifndef PERSYS_H
#define PERSYS_H

#define PERSYS_HIST_BUCKETS 5 /* same edges as the required histogram */
#define PERSYS_MAX_NR 512     /* syscall numbers tracked (x86_64 < 512) */

/* Per syscall number, per CPU (summed in user space). */
struct persys_stats {
	unsigned long long count;  /* completed calls */
	unsigned long long errors; /* negative return values */
	unsigned long long hist[PERSYS_HIST_BUCKETS];
};

#endif /* PERSYS_H */
