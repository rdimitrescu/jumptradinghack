/*
 * I01 (#17) user side: sums the per-CPU counters of persys.bpf.c per syscall
 * number, takes the Interval's delta and prints the busiest syscalls by name.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/types.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "persys.h"
#include "persys.skel.h"
#include "persys_api.h"
#include "sysnames.h"

static struct persys_bpf *skel;
static struct persys_stats *percpu;
static struct persys_stats prev[PERSYS_MAX_NR];
static int ncpus;

int persys_open(pid_t pid)
{
	int err;

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0)
		return -1;
	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu)
		return -1;
	skel = persys_bpf__open();
	if (!skel) {
		persys_close();
		return -1;
	}
	skel->rodata->target_tgid = pid;
	err = persys_bpf__load(skel);
	if (!err)
		err = persys_bpf__attach(skel);
	if (err) {
		persys_close();
		return err;
	}
	return 0;
}

static void print_name(__u32 nr)
{
	if (nr < sizeof(syscall_names) / sizeof(syscall_names[0]) &&
	    syscall_names[nr])
		printf("\"%s\"", syscall_names[nr]);
	else
		printf("\"sys_%u\"", nr);
}

static void print_entry(int i, __u32 nr, const struct persys_stats *d)
{
	int b;

	printf("%s", i ? "," : "");
	print_name(nr);
	printf(":{\"count\":%llu,\"errors\":%llu,\"hist\":[", d->count,
	       d->errors);
	for (b = 0; b < PERSYS_HIST_BUCKETS; b++)
		printf("%s%llu", b ? "," : "", d->hist[b]);
	printf("]}");
}

void persys_print_keys(void)
{
	static struct persys_stats delta[PERSYS_MAX_NR];
	struct persys_stats tot;
	int top[PERSYS_TOP], ntop = 0;
	__u32 nr;
	int i, j, b;

	if (!skel)
		return;
	for (nr = 0; nr < PERSYS_MAX_NR; nr++) {
		memset(&delta[nr], 0, sizeof(delta[nr]));
		if (bpf_map__lookup_elem(skel->maps.persys_stats, &nr,
					 sizeof(nr), percpu,
					 ncpus * sizeof(*percpu), 0))
			continue;
		memset(&tot, 0, sizeof(tot));
		for (i = 0; i < ncpus; i++) {
			tot.count += percpu[i].count;
			tot.errors += percpu[i].errors;
			for (b = 0; b < PERSYS_HIST_BUCKETS; b++)
				tot.hist[b] += percpu[i].hist[b];
		}
		delta[nr].count = tot.count - prev[nr].count;
		delta[nr].errors = tot.errors - prev[nr].errors;
		for (b = 0; b < PERSYS_HIST_BUCKETS; b++)
			delta[nr].hist[b] = tot.hist[b] - prev[nr].hist[b];
		prev[nr] = tot;
		if (!delta[nr].count)
			continue;
		/* Insertion into the top list, most calls first. */
		for (i = 0; i < ntop; i++)
			if (delta[nr].count > delta[top[i]].count)
				break;
		if (i == PERSYS_TOP)
			continue;
		if (ntop < PERSYS_TOP)
			ntop++;
		for (j = ntop - 1; j > i; j--)
			top[j] = top[j - 1];
		top[i] = (int)nr;
	}

	printf(",\"per_syscall\":{");
	for (i = 0; i < ntop; i++) {
		print_entry(i, (__u32)top[i], &delta[top[i]]);
		delta[top[i]].errors = 0; /* printed: skip in the loop below */
	}
	/* Syscalls that failed are always shown, even outside the top. */
	for (nr = 0; nr < PERSYS_MAX_NR; nr++)
		if (delta[nr].errors)
			print_entry(i++, nr, &delta[nr]);
	printf("}");
}

int persys_run_totals(struct persys_total *out, int max)
{
	__u32 nr;
	int n = 0;

	if (!skel)
		return -1;
	for (nr = 0; nr < PERSYS_MAX_NR && n < max; nr++) {
		if (!prev[nr].count && !prev[nr].errors)
			continue;
		out[n].nr = nr;
		out[n].name =
			nr < sizeof(syscall_names) / sizeof(syscall_names[0])
				? syscall_names[nr]
				: NULL;
		out[n].stats = prev[nr];
		n++;
	}
	return n;
}

struct bpf_object *persys_object(void)
{
	return skel ? skel->obj : NULL;
}

void persys_close(void)
{
	persys_bpf__destroy(skel);
	skel = NULL;
	free(percpu);
	percpu = NULL;
}
