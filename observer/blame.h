/* Types shared by blame.bpf.c and blame.c (A1 latency, A2 breakdown, A3 culprit). */
#ifndef BLAME_H
#define BLAME_H

/*
 * The workloads send one PacketData per message, in two layouts:
 *   unix-sock / shm:  { timespec ts; uint price; char symbol[7]; } -> 32 bytes
 *   net-sock(-iovec): #pragma pack(1) { char symbol[7]; uint price; timespec ts; } -> 27 bytes
 * The producer stamps ts with CLOCK_MONOTONIC, the clock bpf_ktime_get_ns() reads.
 */
#define PKT_UNIX_SIZE 32
#define PKT_NET_SIZE 27
#define BLAME_MAX_IOV 64

#define BLAME_COMM_LEN 16

/* A3: a task that held the consumer's CPU while the consumer waited. */
struct culprit {
	__u64 ran_ns; /* its run time inside the wait */
	__u32 pid;    /* tgid */
	__u32 tid;
	__u32 cpu;
	__u32 pad;
	char comm[BLAME_COMM_LEN];
};

struct msg_event {
	__u64 now_ns;	  /* bpf_ktime_get_ns() when the read returned */
	__u64 latency_ns; /* now_ns - producer timestamp */
	__u32 tid;
	__u32 cpu;
	__u32 price;
	char symbol[8];
	/* A2 breakdown: queued + wait_cpu + kernel == latency */
	__u64 queued_ns; /* in the socket while the consumer was busy (not in this read) */
	__u64 wait_cpu_ns; /* consumer runnable but not running */
	__u64 kernel_ns;   /* rest: delivery, wakeup and syscall path */
	__u32 truncated;   /* runnable history shorter than the message's age */
	__u32 pad;
	/* A3: who ran on the consumer's CPU during wait_cpu (top one). */
	struct culprit culprit; /* culprit.ran_ns == 0: none found */
	__u64 culprit_total_ns; /* time of all culprits, <= wait_cpu_ns */
};

/* Runnable intervals kept per consumer thread for the breakdown. */
#define BLAME_RUNQ_HIST 64
/* A3: run segments kept per CPU, and distinct culprits kept per wait. */
#define BLAME_SEGS 32
#define BLAME_CULPRITS 4

enum blame_counter {
	BLAME_MESSAGES,	 /* packets decoded and sent to user space */
	BLAME_UNDECODED, /* packet-sized reads that did not hold whole packets */
	BLAME_BAD_TIMESTAMPS, /* decoded, but the timestamp is not plausible */
	BLAME_RB_DROPS,	      /* ring buffer full */
	BLAME_NR_COUNTERS,
};

#endif /* BLAME_H */
