/*
 * A1 user side (A2 breakdown, A3 culprit): loads blame.bpf.c, prints one event line per message and
 * appends per-Interval message keys to the Sample line.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "blame.h"
#include "blame_api.h"
#include "blame.skel.h"
#include "diagnose.h"
#include "rank.h"

/* log2 buckets in microseconds: <1, <2, <4, ... <2^(N-2), >=2^(N-2) */
#define LAT_BUCKETS 18

static struct blame_bpf *skel;
static struct blame_cfg cfg;
static struct ring_buffer *rb;
static int ncpus;
static __u64 prev_counters[BLAME_NR_COUNTERS];
static __u64 last_messages; /* C (#11) */

/* Latencies of the current Interval, for exact percentiles. */
static __u64 *lat;
static size_t lat_len, lat_cap;
static __u64 lat_hist[LAT_BUCKETS];
/* A2: per-Interval sums of the breakdown. */
static __u64 sum_queued, sum_wait_cpu, sum_kernel, n_truncated;

/* A3: culprits of the current Interval, by tid. */
#define MAX_CULPRITS 256
#define TOP_CULPRITS 3
struct culprit_sum {
	__u32 tid, pid;
	char comm[BLAME_COMM_LEN];
	__u64 ran_ns;
	__u64 messages;
};
static struct culprit_sum culprits[MAX_CULPRITS];
static size_t n_culprits;
static __u64 sum_culprit; /* time of all culprits, <= sum_wait_cpu */

/* Print a comm as a JSON string body (comms are user-controlled). */
static void print_comm(const char *comm)
{
	size_t i;

	for (i = 0; i < BLAME_COMM_LEN && comm[i]; i++) {
		unsigned char ch = comm[i];

		if (ch == '"' || ch == '\\')
			printf("\\%c", ch);
		else if (ch < 0x20 || ch >= 0x7f)
			printf("\\u%04x", ch);
		else
			putchar(ch);
	}
}

static void add_culprit_sum(const struct culprit *c)
{
	size_t i;

	for (i = 0; i < n_culprits; i++)
		if (culprits[i].tid == c->tid)
			break;
	if (i == n_culprits) {
		if (n_culprits == MAX_CULPRITS)
			return;
		n_culprits++;
		culprits[i].tid = c->tid;
		culprits[i].pid = c->pid;
		memcpy(culprits[i].comm, c->comm, BLAME_COMM_LEN);
		culprits[i].comm[BLAME_COMM_LEN - 1] = 0;
		culprits[i].ran_ns = 0;
		culprits[i].messages = 0;
	}
	culprits[i].ran_ns += c->ran_ns;
	culprits[i].messages++;
}

static int cmp_culprit(const void *a, const void *b)
{
	__u64 x = ((const struct culprit_sum *)a)->ran_ns;
	__u64 y = ((const struct culprit_sum *)b)->ran_ns;

	return x > y ? -1 : x < y;
}

/* A3: ,"top_culprits":[...],"culprit_attributed_pct":N for the Interval. */
static void print_culprit_keys(void)
{
	size_t i;

	qsort(culprits, n_culprits, sizeof(*culprits), cmp_culprit);
	printf(",\"top_culprits\":[");
	for (i = 0; i < n_culprits && i < TOP_CULPRITS; i++) {
		printf("%s{\"comm\":\"", i ? "," : "");
		print_comm(culprits[i].comm);
		printf("\",\"pid\":%u,\"tid\":%u,\"ran_us\":%.3f"
		       ",\"messages\":%llu}",
		       culprits[i].pid, culprits[i].tid,
		       culprits[i].ran_ns / 1000.0,
		       (unsigned long long)culprits[i].messages);
	}
	printf("],\"culprit_attributed_pct\":%.1f",
	       sum_wait_cpu ? 100.0 * sum_culprit / sum_wait_cpu : 0.0);
	n_culprits = 0;
	sum_culprit = 0;
}

/* Per-Interval aggregates count every message, whatever the filters. */
static void account(const struct msg_event *e)
{
	__u64 us = e->latency_ns / 1000;
	int b = 0;

	if (lat_len == lat_cap) {
		size_t cap = lat_cap ? lat_cap * 2 : 4096;
		__u64 *n = realloc(lat, cap * sizeof(*lat));

		if (!n)
			return;
		lat = n;
		lat_cap = cap;
	}
	lat[lat_len++] = e->latency_ns;

	while (b < LAT_BUCKETS - 1 && us >= (1ULL << b))
		b++;
	lat_hist[b]++;

	sum_queued += e->queued_ns;
	sum_wait_cpu += e->wait_cpu_ns;
	sum_kernel += e->kernel_ns;
	n_truncated += e->truncated != 0;
	if (cfg.culprit && e->culprit.ran_ns) {
		sum_culprit += e->culprit_total_ns;
		add_culprit_sum(&e->culprit);
	}
	if (cfg.rank) /* B: the whole run, not reset per Interval */
		rank_add(e->latency_ns, e->culprit.comm, e->culprit.pid,
			 e->culprit.cpu, e->culprit.ran_ns);
	if (cfg.diagnose) { /* D: the whole run */
		struct diag_msg d = {
			.latency_us = e->latency_ns / 1000.0,
			.wait_cpu_us = e->wait_cpu_ns / 1000.0,
			.queued_us = e->queued_ns / 1000.0,
			.kernel_us = e->kernel_ns / 1000.0,
			.truncated = e->truncated != 0,
			.culprits_ran_us = e->culprit_total_ns / 1000.0,
			.culprit_ran_us = e->culprit.ran_ns / 1000.0,
			.culprit_pid = (pid_t)e->culprit.pid,
			.culprit_cpu =
				e->culprit.ran_ns ? e->culprit.cpu : e->cpu,
		};

		memcpy(d.culprit_comm, e->culprit.comm, DIAG_COMM_LEN);
		diagnose_add(&d);
	}
}

static bool passes_filters(const struct msg_event *e)
{
	if (cfg.slower_than_us > 0 &&
	    e->latency_ns / 1000.0 < cfg.slower_than_us)
		return false;
	if (cfg.symbol[0] && strcmp(cfg.symbol, e->symbol))
		return false;
	return true;
}

static int on_event(void *ctx, void *data, size_t size)
{
	const struct msg_event *e = data;

	(void)ctx;
	if (size < sizeof(*e))
		return 0;
	account(e);
	if (!passes_filters(e))
		return 0;

	printf("{\"event\":\"message\",\"ts_ns\":%llu,\"tid\":%u,\"cpu\":%u,"
	       "\"symbol\":\"%s\",\"price\":%u,\"latency_us\":%.3f",
	       (unsigned long long)e->now_ns, e->tid, e->cpu, e->symbol,
	       e->price, e->latency_ns / 1000.0);
	if (cfg.breakdown)
		printf(",\"queued_us\":%.3f,\"wait_cpu_us\":%.3f,"
		       "\"kernel_us\":%.3f%s",
		       e->queued_ns / 1000.0, e->wait_cpu_ns / 1000.0,
		       e->kernel_ns / 1000.0,
		       e->truncated ? ",\"wait_cpu_lower_bound\":true" : "");
	if (cfg.culprit && e->culprit.ran_ns) {
		/* A3: the task that held the consumer's CPU longest. */
		printf(",\"culprit\":{\"comm\":\"");
		print_comm(e->culprit.comm);
		printf("\",\"pid\":%u,\"tid\":%u,\"cpu\":%u,\"ran_us\":%.3f}"
		       ",\"culprits_ran_us\":%.3f",
		       e->culprit.pid, e->culprit.tid, e->culprit.cpu,
		       e->culprit.ran_ns / 1000.0,
		       e->culprit_total_ns / 1000.0);
	}
	printf("}\n");
	return 0;
}

void blame_configure(const struct blame_cfg *c)
{
	cfg = *c;
}

int blame_open(pid_t pid)
{
	int err;

	ncpus = libbpf_num_possible_cpus();
	skel = blame_bpf__open();
	if (!skel)
		return -1;
	skel->rodata->target_tgid = pid;
	skel->rodata->culprit_enabled = cfg.culprit; /* A3 enable point */
	err = blame_bpf__load(skel);
	if (!err)
		err = blame_bpf__attach(skel);
	if (!err) {
		rb = ring_buffer__new(bpf_map__fd(skel->maps.events), on_event,
				      NULL, NULL);
		if (!rb)
			err = -1;
	}
	if (err) {
		blame_close();
		return err;
	}
	return 0;
}

int blame_fd(void)
{
	return rb ? ring_buffer__epoll_fd(rb) : -1;
}

void blame_consume(void)
{
	if (rb)
		ring_buffer__consume(rb);
}

static int cmp_u64(const void *a, const void *b)
{
	__u64 x = *(const __u64 *)a, y = *(const __u64 *)b;

	return x < y ? -1 : x > y;
}

static double pct_us(double p)
{
	size_t i;

	if (!lat_len)
		return 0;
	i = (size_t)(p * (lat_len - 1) + 0.5);
	return lat[i] / 1000.0;
}

/* Appends the message keys to the Sample line and starts a new Interval. */
void blame_print_keys(void)
{
	__u64 cur[BLAME_NR_COUNTERS] = {0}, delta[BLAME_NR_COUNTERS];
	__u64 *percpu;
	__u32 k;
	int c, b;

	if (!skel)
		return;
	/*
	 * No blame_consume() here: this runs in the middle of the Sample line,
	 * so an event printed now would split it. main.c consumes just before.
	 */

	percpu = calloc(ncpus, sizeof(*percpu));
	for (k = 0; percpu && k < BLAME_NR_COUNTERS; k++) {
		if (bpf_map__lookup_elem(skel->maps.counters, &k, sizeof(k),
					 percpu, ncpus * sizeof(*percpu), 0))
			continue;
		for (c = 0; c < ncpus; c++)
			cur[k] += percpu[c];
	}
	free(percpu);
	for (k = 0; k < BLAME_NR_COUNTERS; k++) {
		delta[k] = cur[k] - prev_counters[k];
		prev_counters[k] = cur[k];
	}

	last_messages = delta[BLAME_MESSAGES];
	qsort(lat, lat_len, sizeof(*lat), cmp_u64);
	printf(",\"messages\":%llu,\"undecoded_reads\":%llu"
	       ",\"bad_packets\":%llu,\"ringbuf_drops\":%llu",
	       (unsigned long long)delta[BLAME_MESSAGES],
	       (unsigned long long)delta[BLAME_UNDECODED],
	       (unsigned long long)delta[BLAME_BAD_TIMESTAMPS],
	       (unsigned long long)delta[BLAME_RB_DROPS]);
	printf(",\"message_latency_us\":{\"p50\":%.3f,\"p99\":%.3f"
	       ",\"p999\":%.3f,\"max\":%.3f}",
	       pct_us(0.50), pct_us(0.99), pct_us(0.999),
	       lat_len ? lat[lat_len - 1] / 1000.0 : 0.0);
	if (cfg.breakdown && lat_len)
		printf(",\"breakdown_avg_us\":{\"queued\":%.3f,\"wait_cpu\":%."
		       "3f"
		       ",\"kernel\":%.3f},\"breakdown_truncated\":%llu",
		       sum_queued / 1000.0 / lat_len,
		       sum_wait_cpu / 1000.0 / lat_len,
		       sum_kernel / 1000.0 / lat_len,
		       (unsigned long long)n_truncated);
	else if (cfg.breakdown)
		printf(",\"breakdown_avg_us\":{\"queued\":0,\"wait_cpu\":0"
		       ",\"kernel\":0},\"breakdown_truncated\":0");
	printf(",\"message_latency_hist\":[");
	for (b = 0; b < LAT_BUCKETS; b++)
		printf("%s%llu", b ? "," : "", (unsigned long long)lat_hist[b]);
	printf("]");
	if (cfg.culprit)
		print_culprit_keys();

	lat_len = 0;
	memset(lat_hist, 0, sizeof(lat_hist));
	sum_queued = sum_wait_cpu = sum_kernel = n_truncated = 0;
}

void blame_close(void)
{
	ring_buffer__free(rb);
	rb = NULL;
	blame_bpf__destroy(skel);
	skel = NULL;
	free(lat);
	lat = NULL;
	lat_len = lat_cap = 0;
}

void blame_print_rank(void)
{
	if (!skel || !cfg.rank)
		return;
	blame_consume();
	rank_print(stdout, "run");
	fflush(stdout);
}

struct bpf_object *blame_object(void)
{
	return skel ? skel->obj : NULL;
}

unsigned long long blame_last_messages(void)
{
	return last_messages;
}
