/* I05/I06 (#21, #22): types shared by sched.bpf.c and sched.c. */
#ifndef SCHED_H
#define SCHED_H

/* Per-CPU counters for the Target's threads (summed in user space). */
struct sched_stats {
	unsigned long long cpu_ns;	/* closed on-CPU slices, cumulative */
	unsigned long long voluntary;	/* switched out while blocking */
	unsigned long long involuntary; /* preempted while still runnable */
	unsigned long long migrations;	/* sched_migrate_task */
};

#endif /* SCHED_H */
