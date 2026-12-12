/*
 * I01 (#17): count, errors and duration histogram per syscall number for the
 * Target's threads. Its own sys_enter/sys_exit pair (the required programs in
 * observer.bpf.c are untouched); loaded only with --per-syscall. The duration
 * buckets are the required ones (bucket.h).
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include "bucket.h"
#include "persys.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;

/* Syscall entry time per thread. */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64);   /* pid_tgid */
	__type(value, __u64); /* entry time, ns */
} persys_start SEC(".maps");

/* Indexed by syscall number. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, PERSYS_MAX_NR);
	__type(key, __u32);
	__type(value, struct persys_stats);
} persys_stats SEC(".maps");

SEC("tracepoint/raw_syscalls/sys_enter")
int persys_enter(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u64 now;

	if ((pid_tgid >> 32) != target_tgid)
		return 0;
	now = bpf_ktime_get_ns();
	bpf_map_update_elem(&persys_start, &pid_tgid, &now, BPF_ANY);
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int persys_exit(struct trace_event_raw_sys_exit *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct persys_stats *s;
	__u64 *start, duration;
	__u32 nr;

	if ((pid_tgid >> 32) != target_tgid)
		return 0;
	start = bpf_map_lookup_elem(&persys_start, &pid_tgid);
	if (!start)
		return 0;
	duration = bpf_ktime_get_ns() - *start;
	bpf_map_delete_elem(&persys_start, &pid_tgid);

	nr = (__u32)ctx->id;
	s = bpf_map_lookup_elem(&persys_stats, &nr);
	if (!s)
		return 0; /* out of range (-1 or >= PERSYS_MAX_NR) */
	s->count++;
	if (ctx->ret < 0)
		s->errors++;
	s->hist[duration_bucket(duration)]++;
	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int persys_thread_exit(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();

	if ((pid_tgid >> 32) == target_tgid)
		bpf_map_delete_elem(&persys_start, &pid_tgid);
	return 0;
}
