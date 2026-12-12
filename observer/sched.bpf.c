/*
 * I05/I06 (#21, #22): CPU time, context switches and CPU migrations of the
 * Target, aggregated over its threads. Loaded only with --sched.
 *
 * sched_switch: when a Target thread is switched in, its timestamp goes to
 * oncpu[tid]; when it is switched out, the slice is added to cpu_ns and the
 * switch is counted as voluntary (it blocked: prev_state != TASK_RUNNING and
 * not preempted) or involuntary (preempted while runnable), the same split
 * as the kernel's nvcsw/nivcsw. User space adds the still-open slices from
 * oncpu at sample time, so a thread running at the end of an Interval is
 * counted in that Interval.
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>
#include "sched.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;

/* Switch-in time of each Target thread that is on a CPU now. */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32);   /* tid */
	__type(value, __u64); /* bpf_ktime_get_ns() at switch-in */
} oncpu SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct sched_stats);
} sched_stats SEC(".maps");

static __always_inline struct sched_stats *this_cpu_stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&sched_stats, &zero);
}

SEC("tp_btf/sched_switch")
int BPF_PROG(sched_on_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	__u64 now = bpf_ktime_get_ns();
	struct sched_stats *s;
	__u64 *start;
	__u32 tid;

	if (BPF_CORE_READ(prev, tgid) == (int)target_tgid) {
		tid = BPF_CORE_READ(prev, pid);
		s = this_cpu_stats();
		if (s) {
			start = bpf_map_lookup_elem(&oncpu, &tid);
			if (start && now > *start)
				s->cpu_ns += now - *start;
			if (!preempt && prev_state)
				s->voluntary++;
			else
				s->involuntary++;
		}
		bpf_map_delete_elem(&oncpu, &tid);
	}
	if (BPF_CORE_READ(next, tgid) == (int)target_tgid) {
		tid = BPF_CORE_READ(next, pid);
		bpf_map_update_elem(&oncpu, &tid, &now, BPF_ANY);
	}
	return 0;
}

SEC("tp_btf/sched_migrate_task")
int BPF_PROG(sched_on_migrate, struct task_struct *p, int dest_cpu)
{
	struct sched_stats *s;

	if (BPF_CORE_READ(p, tgid) != (int)target_tgid)
		return 0;
	s = this_cpu_stats();
	if (s)
		s->migrations++;
	return 0;
}
