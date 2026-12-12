/*
 * C (#11) user side: per-Interval run time of the observer's own BPF
 * programs, from bpf_enable_stats(BPF_STATS_RUN_TIME) and
 * bpf_prog_get_info_by_fd() (run_time_ns, run_cnt).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <linux/bpf.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "cost.h"

#define COST_MAX_PROGS 32

struct cost_prog {
	int fd;
	char name[64]; /* "<object>.<program>" */
	__u64 prev_run_time_ns;
	__u64 prev_run_cnt;
};

static int stats_fd = -1;
static struct cost_prog progs[COST_MAX_PROGS];
static int nprogs;
static __u64 total_run_time_ns, total_messages; /* DI10 (#58) */

int cost_open(void)
{
	stats_fd = bpf_enable_stats(BPF_STATS_RUN_TIME);
	return stats_fd < 0 ? stats_fd : 0;
}

static int read_prog(int fd, __u64 *run_time_ns, __u64 *run_cnt)
{
	struct bpf_prog_info info;
	__u32 len = sizeof(info);
	int err;

	memset(&info, 0, sizeof(info));
	err = bpf_prog_get_info_by_fd(fd, &info, &len);
	if (err)
		return err;
	*run_time_ns = info.run_time_ns;
	*run_cnt = info.run_cnt;
	return 0;
}

void cost_add_object(const struct bpf_object *obj)
{
	struct bpf_program *prog;
	struct cost_prog *p;
	int fd;

	if (stats_fd < 0 || !obj)
		return;
	bpf_object__for_each_program(prog, obj)
	{
		fd = bpf_program__fd(prog);
		if (fd < 0 || nprogs == COST_MAX_PROGS)
			continue;
		p = &progs[nprogs];
		snprintf(p->name, sizeof(p->name), "%s.%s",
			 bpf_object__name(obj), bpf_program__name(prog));
		p->fd = fd;
		if (read_prog(fd, &p->prev_run_time_ns, &p->prev_run_cnt))
			continue;
		nprogs++;
	}
}

void cost_print_keys(unsigned long long syscalls, unsigned long long messages)
{
	__u64 dt[COST_MAX_PROGS], dc[COST_MAX_PROGS];
	__u64 run_time_ns = 0, run_cnt = 0, t, c;
	int i;

	if (stats_fd < 0)
		return;
	for (i = 0; i < nprogs; i++) {
		dt[i] = dc[i] = 0;
		if (read_prog(progs[i].fd, &t, &c))
			continue;
		dt[i] = t - progs[i].prev_run_time_ns;
		dc[i] = c - progs[i].prev_run_cnt;
		progs[i].prev_run_time_ns = t;
		progs[i].prev_run_cnt = c;
		run_time_ns += dt[i];
		run_cnt += dc[i];
	}

	total_run_time_ns += run_time_ns;
	total_messages += messages;

	printf(",\"bpf_run_time_ns\":%llu,\"bpf_run_cnt\":%llu",
	       (unsigned long long)run_time_ns, (unsigned long long)run_cnt);
	if (syscalls)
		printf(",\"bpf_ns_per_syscall\":%.1f",
		       (double)run_time_ns / syscalls);
	if (messages)
		printf(",\"bpf_ns_per_message\":%.1f",
		       (double)run_time_ns / messages);
	printf(",\"bpf_progs\":{");
	for (i = 0; i < nprogs; i++)
		printf("%s\"%s\":{\"run_time_ns\":%llu,\"run_cnt\":%llu}",
		       i ? "," : "", progs[i].name, (unsigned long long)dt[i],
		       (unsigned long long)dc[i]);
	printf("}");
}

int cost_run_totals(unsigned long long *run_time_ns,
		    unsigned long long *messages)
{
	if (stats_fd < 0)
		return -1;
	*run_time_ns = total_run_time_ns;
	*messages = total_messages;
	return 0;
}

void cost_close(void)
{
	nprogs = 0;
	total_run_time_ns = total_messages = 0;
	if (stats_fd >= 0)
		close(stats_fd);
	stats_fd = -1;
}
