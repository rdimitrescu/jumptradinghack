/*
 * D (#12): structured findings. Collects every message of the run (fed by
 * blame.c through blame_cfg.on_message) and, at the end of the run, prints
 * one {"event":"finding",...} JSON line per diagnosed cause:
 *
 *   cpu_contention        the consumer waited for its CPU behind a named task
 *   cpu_quota_throttling  it waited, but the CPU was mostly free: its cgroup's
 *                         cpu.max (CFS bandwidth) held it back
 *   slow_consumer         the latency is queued behind a slow syscall the
 *                         consumer makes per message (DI7 #55; needs the
 *                         --per-syscall run totals below); fix is advice
 *
 * No libbpf and no BPF: the classifier is unit-tested (diagnose_test.c).
 */
#ifndef OBSERVER_DIAGNOSE_H
#define OBSERVER_DIAGNOSE_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#define DIAG_COMM_LEN 16

/* One message, as the diagnosis sees it (from A1-A3's msg_event). */
struct diag_msg {
	double latency_us;
	double wait_cpu_us;
	double queued_us; /* A2: in the socket while the consumer was busy */
	double kernel_us; /* A2: delivery, wakeup and syscall path */
	int truncated;	  /* A2: wait_cpu_us is a lower bound */
	double culprits_ran_us; /* all tasks seen on the CPU during the wait */
	double culprit_ran_us;	/* the top one; 0 = no culprit */
	pid_t culprit_pid;	/* tgid of the top culprit */
	unsigned int culprit_cpu; /* the consumer's CPU during the wait */
	char culprit_comm[DIAG_COMM_LEN];
};

enum diag_kind {
	DIAG_CPU_CONTENTION,
	DIAG_CPU_QUOTA_THROTTLING,
	DIAG_SLOW_CONSUMER, /* DI7 (#55), printed by its own finder */
};

/* A finding, before it is printed. */
struct diag_finding {
	enum diag_kind kind;
	pid_t target_pid;
	int cpu;	   /* the contended CPU; -1 = unknown */
	pid_t culprit_pid; /* 0 for cpu_quota_throttling */
	char culprit_comm[DIAG_COMM_LEN];
	unsigned long long messages_affected;
	double avg_wait_cpu_us; /* over the affected messages */
	double p99_before_us;	/* p99 latency of the whole run */
};

/* Start a run for `target_pid`. Resets everything collected so far. */
void diagnose_start(pid_t target_pid);
/* Add one message (in arrival order). */
void diagnose_add(const struct diag_msg *m);
/*
 * Override what diagnose_start()/the first message read from the system:
 * the target's cgroup v2 path and its cpu.max ("max 100000" = no quota),
 * and the online CPU list ("0-19"). For tests; NULL keeps the current value.
 */
void diagnose_set_system(const char *cgroup, const char *cpu_max,
			 const char *online_cpus);
/* Print the run's findings, one JSON line each; returns how many. */
int diagnose_finish(FILE *out);

/*
 * DI2 (#50): expected_p99_us.after, computed by D for every finding. The p99
 * latency of the run (same rank as the Sample's p99) once each message loses
 *   comm != NULL: the run time of culprit group `comm` inside its wait_cpu
 *                (cpu_contention; equals B's p99_after_us for that group),
 *   comm == NULL: the part of its wait_cpu no culprit covers (the throttled
 *                part, cpu_quota_throttling).
 * A first-order estimate: nothing else takes the freed time, no queueing.
 * NAN with no messages. Call between diagnose_add() and the next start.
 */
double diagnose_p99_without_group(const char *comm);

/*
 * DI6 (#54): run totals of --sched (I05/I06) and --per-syscall (I01), since
 * attach up to the last Sample. main.c sets them before diagnose_finish();
 * slow_consumer (DI7 #55) reads the syscall totals; DI8 (#56) the rest.
 */
#define DIAG_HIST_BUCKETS 5 /* the required histogram's buckets */

struct diag_sched_totals {
	double cpu_time_ms;
	double wall_ms;
	unsigned long long voluntary;
	unsigned long long involuntary;
	unsigned long long migrations;
};

struct diag_syscall_totals {
	const char *name; /* static string, e.g. "recvfrom"; NULL = unknown */
	unsigned int nr;
	unsigned long long count;
	unsigned long long errors;
	unsigned long long hist[DIAG_HIST_BUCKETS];
};

/* Store a copy; NULL clears. diagnose_start() clears both. */
void diagnose_set_sched_totals(const struct diag_sched_totals *t);
/* Store a copy of `n` entries; n = 0 clears. Returns 0, -1 if out of memory. */
int diagnose_set_syscall_totals(const struct diag_syscall_totals *t, size_t n);
/* What was stored: NULL / 0 if nothing was set. */
const struct diag_sched_totals *diagnose_sched_totals(void);
const struct diag_syscall_totals *diagnose_syscall_totals(size_t *n);

/*
 * DI10 (#58): the observer's own cost over the run (C, --cost, which
 * --diagnose turns on): its BPF run time and the messages of the same
 * Samples. Each finding then carries evidence.observer
 * {ns_per_message, share_of_latency_pct}. messages = 0 clears;
 * diagnose_start() clears it.
 */
void diagnose_set_observer_cost(unsigned long long bpf_run_time_ns,
				unsigned long long messages);

#endif /* OBSERVER_DIAGNOSE_H */
