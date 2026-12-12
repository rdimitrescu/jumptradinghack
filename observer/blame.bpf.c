/*
 * A1: per-message latency, measured in the kernel with no change to the
 * application. On entry to read/recvfrom/readv we remember the user buffer;
 * on exit we read the packets the call returned, take the producer's
 * CLOCK_MONOTONIC timestamp from each one and emit an event per message.
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include "blame.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

/* x86_64 syscall numbers. */
#define NR_READ 0
#define NR_READV 19
#define NR_RECVFROM 45

#define NSEC_PER_SEC 1000000000ULL
#define MAX_PLAUSIBLE_NS (60ULL * NSEC_PER_SEC)

const volatile __u32 target_tgid;

struct pending_read {
	__u64 ptr; /* buffer, or iovec array for readv */
	__u64 len; /* requested bytes, or iovcnt for readv */
	__u32 is_iov;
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

/* Decode one packet of `size` bytes at user address `ptr` and emit it. */
static __always_inline void emit_packet(__u64 ptr, __u64 size, __u64 now,
					__u32 tid)
{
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

	e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
	if (!e) {
		count(BLAME_RB_DROPS);
		return;
	}
	e->now_ns = now;
	e->latency_ns = now - ts;
	e->tid = tid;
	e->cpu = bpf_get_smp_processor_id();
	e->price = price;
	__builtin_memcpy(e->symbol, symbol, 8);
	e->symbol[7] = 0;
	bpf_ringbuf_submit(e, 0);
	count(BLAME_MESSAGES);
	return;
bad:
	count(BLAME_BAD_TIMESTAMPS);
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
			emit_packet(p.ptr, p.len, now, (__u32)pid_tgid);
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
			    (__u32)pid_tgid);
		done += iov.iov_len;
	}
	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int blame_thread_exit(void *ctx)
{
	__u64 pid_tgid = bpf_get_current_pid_tgid();

	if ((pid_tgid >> 32) == target_tgid)
		bpf_map_delete_elem(&pending, &pid_tgid);
	return 0;
}
