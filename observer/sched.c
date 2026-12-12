/*
 * I05/I06 (#21, #22) user side: sums the per-CPU counters of sched.bpf.c,
 * adds the slices still open in `oncpu` (threads on a CPU right now), and
 * prints per-Interval deltas. cpu_time_ms is cumulative, as the README
 * defines it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/types.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "sched.h"
#include "sched.skel.h"
#include "sched_api.h"

static struct sched_bpf *skel;
static struct sched_stats *percpu;
static int ncpus;
static struct sched_stats prev;
static unsigned long long prev_cpu_ns, prev_wall_ns;
static unsigned long long attach_ns; /* DI6: start of the run totals */

/* Same clock as bpf_ktime_get_ns(). */
static unsigned long long mono_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

int sched_open(pid_t pid)
{
	int err;

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0)
		return -1;
	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu)
		return -1;
	skel = sched_bpf__open();
	if (!skel) {
		sched_close();
		return -1;
	}
	skel->rodata->target_tgid = pid;
	err = sched_bpf__load(skel);
	if (!err)
		err = sched_bpf__attach(skel);
	if (err) {
		sched_close();
		return err;
	}
	prev_wall_ns = attach_ns = mono_ns();
	return 0;
}

/* On-CPU time of slices that are still open at `now`. */
static unsigned long long open_slices_ns(unsigned long long now)
{
	int fd = bpf_map__fd(skel->maps.oncpu);
	unsigned long long sum = 0;
	__u32 key, next;
	__u32 *cur = NULL;
	__u64 start;

	while (!bpf_map_get_next_key(fd, cur, &next)) {
		key = next;
		cur = &key;
		if (!bpf_map_lookup_elem(fd, &key, &start) && now > start)
			sum += now - start;
	}
	return sum;
}

void sched_print_keys(void)
{
	struct sched_stats tot = {0};
	unsigned long long now, cpu_ns, dwall;
	__u32 zero = 0;
	double pct = 0;
	int i;

	if (!skel)
		return;
	if (bpf_map__lookup_elem(skel->maps.sched_stats, &zero, sizeof(zero),
				 percpu, ncpus * sizeof(*percpu), 0))
		return;
	for (i = 0; i < ncpus; i++) {
		tot.cpu_ns += percpu[i].cpu_ns;
		tot.voluntary += percpu[i].voluntary;
		tot.involuntary += percpu[i].involuntary;
		tot.migrations += percpu[i].migrations;
	}
	now = mono_ns();
	cpu_ns = tot.cpu_ns + open_slices_ns(now);
	/*
	 * A slice that closes between the two reads is missed this time (and
	 * counted next time): keep the cumulative value monotonic.
	 */
	if (cpu_ns < prev_cpu_ns)
		cpu_ns = prev_cpu_ns;
	dwall = now - prev_wall_ns;
	if (dwall)
		pct = 100.0 * (double)(cpu_ns - prev_cpu_ns) / (double)dwall;

	printf(",\"cpu_time_ms\":%.1f,\"cpu_percent\":%.1f", cpu_ns / 1e6, pct);
	printf(",\"context_switches\":%llu,\"voluntary_switches\":%llu,"
	       "\"involuntary_switches\":%llu,\"cpu_migrations\":%llu",
	       (tot.voluntary - prev.voluntary) +
		       (tot.involuntary - prev.involuntary),
	       tot.voluntary - prev.voluntary,
	       tot.involuntary - prev.involuntary,
	       tot.migrations - prev.migrations);
	prev = tot;
	prev_cpu_ns = cpu_ns;
	prev_wall_ns = now;
}

int sched_run_totals(struct sched_totals *t)
{
	if (!skel)
		return -1;
	t->cpu_ns = prev_cpu_ns;
	t->wall_ns = prev_wall_ns - attach_ns;
	t->voluntary = prev.voluntary;
	t->involuntary = prev.involuntary;
	t->migrations = prev.migrations;
	return 0;
}

struct bpf_object *sched_object(void)
{
	return skel ? skel->obj : NULL;
}

void sched_close(void)
{
	sched_bpf__destroy(skel);
	skel = NULL;
	free(percpu);
	percpu = NULL;
}
