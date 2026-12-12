/*
 * A1: per-message latency (A2 breakdown, A3 culprit below), measured in the kernel with no change to the
 * application. On entry to read/recvfrom/readv we remember the user buffer;
 * on exit we read the packets the call returned, take the producer's
 * CLOCK_MONOTONIC timestamp from each one and emit an event per message.
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>
#include "blame.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

/* x86_64 syscall numbers. */
#define NR_READ 0
#define NR_READV 19
#define NR_RECVFROM 45

#define NSEC_PER_SEC 1000000000ULL
#define MAX_PLAUSIBLE_NS (60ULL * NSEC_PER_SEC)

const volatile __u32 target_tgid;
/* A3 enable point: set by blame.c before load. */
const volatile bool culprit_enabled = true;

struct pending_read {
	__u64 ptr; /* buffer, or iovec array for readv */
	__u64 len; /* requested bytes, or iovcnt for readv */
	__u32 is_iov;
	__u64 enter_ns; /* when the consumer entered this read (A2) */
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64); /* pid_tgid */
	__type(value, struct pending_read);
} pending SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 1 << 22);
} events SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, BLAME_NR_COUNTERS);
	__type(key, __u32);
	__type(value, __u64);
} counters SEC(".maps");

/*
 * A2: runnable intervals per consumer thread. A thread is runnable from
 * sched_wakeup (or from being preempted while TASK_RUNNING) until
 * sched_switch puts it on a CPU.
 */
struct runq {
	__u32 head; /* next slot to write */
	__u32 n;    /* valid slots, <= BLAME_RUNQ_HIST */
	__u64 start[BLAME_RUNQ_HIST];
	__u64 end[BLAME_RUNQ_HIST];
	/* A3: top task on the consumer's CPU during each interval. */
	struct culprit cul[BLAME_RUNQ_HIST];
	__u64 cul_total[BLAME_RUNQ_HIST]; /* all culprits of the interval */
};

/*
 * A3: the last BLAME_SEGS run segments on each CPU (who ran, from when to
 * when), written by sched_switch on that CPU. Idle is not recorded.
 */
struct seg {
	__u64 start, end;
	__u32 pid, tid;
	char comm[BLAME_COMM_LEN];
};

struct cpu_segs {
	__u64 cur_start; /* when the task now on this CPU was switched in */
	__u32 head;
	__u32 pad;
	struct seg s[BLAME_SEGS];
};

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct cpu_segs);
} cpu_segs SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32); /* tid */
	__type(value, __u64);
} runnable_since SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, __u32); /* tid */
	__type(value, struct runq);
} runq_hist SEC(".maps");

/* A3: the distinct culprits of one wait, merged by tid. */
struct culprit_set {
	struct culprit c[BLAME_CULPRITS];
};

/*
 * A3: add `src` (its ran_ns of run time) to the set. When the set is full,
 * the smallest one gives way to a bigger one. A global function: the
 * verifier checks it once instead of at every call site (else E2BIG).
 */
__noinline int add_culprit(struct culprit_set *set, const struct culprit *src)
{
	int j, slot = -1;
	__u64 min = ~0ULL;

	if (!set || !src || !src->ran_ns)
		return 0;
#pragma unroll
	for (j = 0; j < BLAME_CULPRITS; j++) {
		if (set->c[j].ran_ns && set->c[j].tid == src->tid) {
			set->c[j].ran_ns += src->ran_ns;
			return 0;
		}
		if (set->c[j].ran_ns < min) {
			min = set->c[j].ran_ns;
			slot = j;
		}
	}
	if (slot < 0 || slot >= BLAME_CULPRITS || src->ran_ns <= min)
		return 0;
	set->c[slot] = *src;
	return 0;
}

/*
 * Copy the biggest culprit of the set to *out and return the time of all of
 * them; *out is left alone (and 0 returned) if the set is empty.
 */
static __always_inline __u64 top_culprit(const struct culprit *c,
					 struct culprit *out)
{
	__u64 best = 0, total = 0;
	int j, top = -1;

#pragma unroll
	for (j = 0; j < BLAME_CULPRITS; j++) {
		total += c[j].ran_ns;
		if (c[j].ran_ns > best) {
			best = c[j].ran_ns;
			top = j;
		}
	}
#pragma unroll
	for (j = 0; j < BLAME_CULPRITS; j++)
		if (j == top)
			*out = c[j];
	return total;
}

struct overlap_ctx {
	__u32 tid;
	__u32 want_cul; /* A3: also collect the intervals' culprits */
	__u64 a, b, sum;
	__u64 cul_total;
	struct culprit_set set;
	struct culprit tmp;
};

static long overlap_cb(__u32 i, void *data)
{
	struct overlap_ctx *c = data;
	struct runq *rq = bpf_map_lookup_elem(&runq_hist, &c->tid);
	__u32 k = i & (BLAME_RUNQ_HIST - 1);
	__u64 s, e, s0, e0, len;
	struct culprit *cu;

	if (!rq)
		return 1;
	s = s0 = rq->start[k];
	e = e0 = rq->end[k];
	if (s < c->a)
		s = c->a;
	if (e > c->b)
		e = c->b;
	if (e <= s)
		return 0;
	c->sum += e - s;
	if (!c->want_cul)
		return 0;
	/* Only part of the interval may fall in the window: scale. */
	len = e0 - s0;
	cu = &rq->cul[k];
	if (cu->ran_ns && len) {
		c->tmp = *cu;
		c->tmp.ran_ns = cu->ran_ns * (e - s) / len;
		add_culprit(&c->set, &c->tmp);
		c->cul_total += rq->cul_total[k] * (e - s) / len;
	}
	return 0;
}

/* Time thread `c->tid` spent runnable (not running) inside [a, b]. */
static __always_inline __u64 runnable_overlap(struct overlap_ctx *c, __u32 n,
					      __u64 a, __u64 b)
{
	c->a = a;
	c->b = b;
	c->sum = 0;
	if (b <= a || !n)
		return 0;
	bpf_loop(n, overlap_cb, c, 0);
	return c->sum;
}

static __always_inline void count(__u32 which)
{
	__u64 *c = bpf_map_lookup_elem(&counters, &which);

	if (c)
		(*c)++;
}

static __always_inline bool is_packet_size(__u64 len)
{
	return len == PKT_UNIX_SIZE || len == PKT_NET_SIZE;
}

/*
 * Decode one packet of `size` bytes at user address `ptr` and emit it.
 * A global (non-inlined) function: the verifier checks it once, instead of
 * once per call site in the readv loop.
 */
__noinline int emit_packet(__u64 ptr, __u64 size, __u64 now, __u32 tid,
			   __u64 enter_ns)
{
	struct runq *rq;
	__u64 total, wait, queued = 0, kernel, oldest, cul_total;
	struct overlap_ctx oc = {.tid = tid};
	__u32 n = 0, truncated = 0;
	__u8 buf[PKT_UNIX_SIZE] = {};
	struct msg_event *e;
	__s64 sec, nsec;
	__u64 ts;
	__u32 price;
	char symbol[8] = {};

	if (size == PKT_UNIX_SIZE) {
		if (bpf_probe_read_user(buf, PKT_UNIX_SIZE, (void *)ptr))
			goto bad;
		__builtin_memcpy(&sec, buf, 8);
		__builtin_memcpy(&nsec, buf + 8, 8);
		__builtin_memcpy(&price, buf + 16, 4);
		__builtin_memcpy(symbol, buf + 20, 7);
	} else {
		if (bpf_probe_read_user(buf, PKT_NET_SIZE, (void *)ptr))
			goto bad;
		__builtin_memcpy(symbol, buf, 7);
		__builtin_memcpy(&price, buf + 7, 4);
		__builtin_memcpy(&sec, buf + 11, 8);
		__builtin_memcpy(&nsec, buf + 19, 8);
	}

	if (sec < 0 || nsec < 0 || nsec >= (__s64)NSEC_PER_SEC)
		goto bad;
	ts = (__u64)sec * NSEC_PER_SEC + (__u64)nsec;
	if (ts == 0 || ts > now || now - ts > MAX_PLAUSIBLE_NS)
		goto bad;

	/* A2: split total = queued + wait_cpu + kernel. */
	total = now - ts;
	rq = bpf_map_lookup_elem(&runq_hist, &tid);
	if (rq) {
		n = rq->n;
		if (n > BLAME_RUNQ_HIST)
			n = BLAME_RUNQ_HIST;
		if (n == BLAME_RUNQ_HIST) {
			oldest = rq->start[rq->head & (BLAME_RUNQ_HIST - 1)];
			truncated = oldest > ts;
		}
	}
	if (enter_ns > ts) {
		/* The packet waited in the socket before this read started. */
		queued = enter_ns - ts;
		queued -= runnable_overlap(&oc, n, ts, enter_ns);
	}
	oc.want_cul = culprit_enabled;
	wait = runnable_overlap(&oc, n, ts, now);
	if (wait > total)
		wait = total;
	if (queued > total - wait)
		queued = total - wait;
	kernel = total - wait - queued;

	e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
	if (!e) {
		count(BLAME_RB_DROPS);
		return 0;
	}
	e->now_ns = now;
	e->latency_ns = now - ts;
	e->tid = tid;
	e->cpu = bpf_get_smp_processor_id();
	e->price = price;
	__builtin_memcpy(e->symbol, symbol, 8);
	e->symbol[7] = 0;
	e->queued_ns = queued;
	e->wait_cpu_ns = wait;
	e->kernel_ns = kernel;
	e->truncated = truncated;
	e->pad = 0;
	/* A3: the task that held the CPU longest during this wait. */
	__builtin_memset(&e->culprit, 0, sizeof(e->culprit));
	cul_total = top_culprit(oc.set.c, &e->culprit);
	if (e->culprit.ran_ns > wait)
		e->culprit.ran_ns = wait;
	/* Interval totals see culprits beyond the BLAME_CULPRITS kept here. */
	if (oc.cul_total > cul_total)
		cul_total = oc.cul_total;
	e->culprit_total_ns = cul_total < wait ? cul_total : wait;
	bpf_ringbuf_submit(e, 0);
	count(BLAME_MESSAGES);
	return 0;
bad:
	count(BLAME_BAD_TIMESTAMPS);
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_enter")
int blame_sys_enter(struct trace_event_raw_sys_enter *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct pending_read p = {};
	long id;

	if ((pid_tgid >> 32) != target_tgid)
		return 0;

	id = ctx->id;
	if (id == NR_READ || id == NR_RECVFROM) {
		p.ptr = ctx->args[1];
		p.len = ctx->args[2];
		if (!is_packet_size(p.len))
			return 0;
	} else if (id == NR_READV) {
		p.ptr = ctx->args[1];
		p.len = ctx->args[2];
		p.is_iov = 1;
	} else {
		return 0;
	}
	p.enter_ns = bpf_ktime_get_ns();
	bpf_map_update_elem(&pending, &pid_tgid, &p, BPF_ANY);
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int blame_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct pending_read *pp, p;
	__u64 now, done = 0;
	long ret;
	int i;

	if ((pid_tgid >> 32) != target_tgid)
		return 0;
	pp = bpf_map_lookup_elem(&pending, &pid_tgid);
	if (!pp)
		return 0;
	p = *pp;
	bpf_map_delete_elem(&pending, &pid_tgid);

	ret = ctx->ret;
	if (ret <= 0)
		return 0;
	now = bpf_ktime_get_ns();

	if (!p.is_iov) {
		/* recv_all() asks for one whole packet; a short read splits it. */
		if ((__u64)ret == p.len)
			emit_packet(p.ptr, p.len, now, (__u32)pid_tgid,
				    p.enter_ns);
		else
			count(BLAME_UNDECODED);
		return 0;
	}

	/* readv: one packet per iovec, as net-sock-iovec's consumer sets up. */
	for (i = 0; i < BLAME_MAX_IOV; i++) {
		struct iovec iov;

		if (i >= p.len || done >= (__u64)ret)
			break;
		if (bpf_probe_read_user(&iov, sizeof(iov),
					(void *)(p.ptr + i * sizeof(iov))))
			break;
		if (!is_packet_size(iov.iov_len) ||
		    done + iov.iov_len > (__u64)ret) {
			count(BLAME_UNDECODED);
			break;
		}
		emit_packet((__u64)iov.iov_base, iov.iov_len, now,
			    (__u32)pid_tgid, p.enter_ns);
		done += iov.iov_len;
	}
	return 0;
}

static __always_inline void mark_runnable(struct task_struct *p, __u64 now)
{
	__u32 tid;

	if (BPF_CORE_READ(p, tgid) != (int)target_tgid)
		return;
	tid = BPF_CORE_READ(p, pid);
	/* Keep the earliest start if woken twice before running. */
	bpf_map_update_elem(&runnable_since, &tid, &now, BPF_NOEXIST);
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(blame_wakeup, struct task_struct *p)
{
	mark_runnable(p, bpf_ktime_get_ns());
	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(blame_wakeup_new, struct task_struct *p)
{
	mark_runnable(p, bpf_ktime_get_ns());
	return 0;
}

struct seg_ctx {
	__u64 a, b;
	__u32 cpu;
	__u32 pad;
	struct culprit_set set;
	struct culprit tmp;
};

/* A3: add segment i of this CPU's ring, clipped to [a, b], to the culprits. */
static long seg_cb(__u32 i, void *data)
{
	struct seg_ctx *c = data;
	__u32 zero = 0;
	struct cpu_segs *cs = bpf_map_lookup_elem(&cpu_segs, &zero);
	struct seg *sg;
	__u64 s, e;

	if (!cs)
		return 1;
	sg = &cs->s[i & (BLAME_SEGS - 1)];
	s = sg->start;
	e = sg->end;
	if (s < c->a)
		s = c->a;
	if (e > c->b)
		e = c->b;
	if (e > s && sg->tid) {
		c->tmp.ran_ns = e - s;
		c->tmp.tid = sg->tid;
		c->tmp.pid = sg->pid;
		c->tmp.cpu = c->cpu;
		__builtin_memcpy(c->tmp.comm, sg->comm, BLAME_COMM_LEN);
		add_culprit(&c->set, &c->tmp);
	}
	return 0;
}

/* A3: close the segment of `prev` on this CPU and open the next one. */
static __always_inline void record_segment(struct task_struct *prev, __u64 now)
{
	__u32 zero = 0;
	struct cpu_segs *cs = bpf_map_lookup_elem(&cpu_segs, &zero);
	struct seg *sg;
	__u32 tid;

	if (!cs)
		return;
	tid = BPF_CORE_READ(prev, pid);
	if (cs->cur_start && tid) {
		sg = &cs->s[cs->head & (BLAME_SEGS - 1)];
		sg->start = cs->cur_start;
		sg->end = now;
		sg->tid = tid;
		sg->pid = BPF_CORE_READ(prev, tgid);
		bpf_probe_read_kernel_str(sg->comm, sizeof(sg->comm),
					  prev->comm);
		cs->head++;
	}
	cs->cur_start = now;
}

SEC("tp_btf/sched_switch")
int BPF_PROG(blame_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	static const struct runq zero_rq;
	__u64 now = bpf_ktime_get_ns();
	struct seg_ctx sc = {};
	struct runq *rq;
	__u64 *since;
	__u32 tid, i;

	if (culprit_enabled)
		record_segment(prev, now);

	/* Preempted while still runnable: it waits for a CPU from now on. */
	if (prev_state == 0)
		mark_runnable(prev, now);

	if (BPF_CORE_READ(next, tgid) != (int)target_tgid)
		return 0;
	tid = BPF_CORE_READ(next, pid);
	since = bpf_map_lookup_elem(&runnable_since, &tid);
	if (!since)
		return 0;

	rq = bpf_map_lookup_elem(&runq_hist, &tid);
	if (!rq) {
		bpf_map_update_elem(&runq_hist, &tid, &zero_rq, BPF_NOEXIST);
		rq = bpf_map_lookup_elem(&runq_hist, &tid);
	}
	if (rq) {
		i = rq->head & (BLAME_RUNQ_HIST - 1);
		rq->start[i] = *since;
		rq->end[i] = now;
		/* A3: who ran on this CPU while the consumer waited for it. */
		__builtin_memset(&rq->cul[i], 0, sizeof(rq->cul[i]));
		rq->cul_total[i] = 0;
		if (culprit_enabled) {
			sc.a = *since;
			sc.b = now;
			sc.cpu = bpf_get_smp_processor_id();
			bpf_loop(BLAME_SEGS, seg_cb, &sc, 0);
			rq->cul_total[i] = top_culprit(sc.set.c, &rq->cul[i]);
		}
		rq->head++;
		if (rq->n < BLAME_RUNQ_HIST)
			rq->n++;
	}
	bpf_map_delete_elem(&runnable_since, &tid);
	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int blame_thread_exit(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	__u32 tid = (__u32)pid_tgid;

	if ((pid_tgid >> 32) == target_tgid) {
		bpf_map_delete_elem(&pending, &pid_tgid);
		bpf_map_delete_elem(&runnable_since, &tid);
		bpf_map_delete_elem(&runq_hist, &tid);
	}
	return 0;
}
