/* B (#10): fix ranking by counterfactual p99 (see rank.h). No BPF, no I/O but f. */
#include <stdlib.h>
#include <string.h>

#include "rank.h"

#define MAX_CULPRITS 256 /* distinct comms (culprit groups) kept per run */
#define MAX_FIXES 5	 /* fixes printed */
#define MAX_RANKED 16	 /* culprits evaluated, by total run time */

struct msg {
	uint64_t latency_ns;
	uint64_t ran_ns; /* its culprit's run time inside its wait_cpu */
	int32_t culprit; /* index in culprits[], -1: none */
};

struct culprit {
	uint32_t pid, cpu; /* the first pid and CPU seen for this comm */
	char comm[RANK_COMM_LEN];
	uint32_t pids[RANK_MAX_PIDS]; /* every pid seen, in order, capped */
	size_t n_pids;
	uint64_t ran_ns;
	uint64_t messages;
	double p99_after_us; /* filled by rank_compute() */
	int old;	     /* index before sorting, in rank_compute() */
};

static struct msg *msgs;
static size_t n_msgs, cap_msgs;
static struct culprit culprits[MAX_CULPRITS];
static size_t n_culprits;
static uint64_t *tmp; /* scratch latencies, n_msgs long */
static size_t cap_tmp;

static void add_pid(struct culprit *c, uint32_t pid)
{
	size_t i;

	for (i = 0; i < c->n_pids; i++)
		if (c->pids[i] == pid)
			return;
	if (c->n_pids < RANK_MAX_PIDS)
		c->pids[c->n_pids++] = pid;
}

/* The group of `comm` (DI1: all its pids form one culprit). */
static int find_culprit(const char *comm, uint32_t pid, uint32_t cpu)
{
	size_t i;

	for (i = 0; i < n_culprits; i++)
		if (!strncmp(culprits[i].comm, comm, RANK_COMM_LEN - 1)) {
			add_pid(&culprits[i], pid);
			return (int)i;
		}
	if (n_culprits == MAX_CULPRITS)
		return -1;
	culprits[i].pid = pid;
	culprits[i].cpu = cpu;
	strncpy(culprits[i].comm, comm, RANK_COMM_LEN - 1);
	culprits[i].comm[RANK_COMM_LEN - 1] = 0;
	culprits[i].n_pids = 0;
	add_pid(&culprits[i], pid);
	culprits[i].ran_ns = culprits[i].messages = 0;
	return (int)n_culprits++;
}

void rank_add(uint64_t latency_ns, const char *comm, uint32_t pid, uint32_t cpu,
	      uint64_t culprit_ran_ns)
{
	struct msg *m;

	if (n_msgs == cap_msgs) {
		size_t cap = cap_msgs ? cap_msgs * 2 : 4096;
		struct msg *n = realloc(msgs, cap * sizeof(*msgs));

		if (!n)
			return;
		msgs = n;
		cap_msgs = cap;
	}
	m = &msgs[n_msgs++];
	m->latency_ns = latency_ns;
	m->ran_ns = 0;
	m->culprit = -1;
	if (!culprit_ran_ns)
		return;
	if (culprit_ran_ns > latency_ns) /* never below zero */
		culprit_ran_ns = latency_ns;
	m->culprit = find_culprit(comm, pid, cpu);
	if (m->culprit < 0)
		return;
	m->ran_ns = culprit_ran_ns;
	culprits[m->culprit].ran_ns += culprit_ran_ns;
	culprits[m->culprit].messages++;
}

size_t rank_messages(void)
{
	return n_msgs;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return x < y ? -1 : x > y;
}

/* p99 in µs of the run's latencies, minus culprit `without`'s share (-1: none). */
static double p99_without(int without)
{
	size_t i;

	if (!n_msgs)
		return 0;
	if (cap_tmp < n_msgs) {
		uint64_t *n = realloc(tmp, n_msgs * sizeof(*tmp));

		if (!n)
			return 0;
		tmp = n;
		cap_tmp = n_msgs;
	}
	for (i = 0; i < n_msgs; i++)
		tmp[i] = msgs[i].latency_ns -
			 (without >= 0 && msgs[i].culprit == without
				  ? msgs[i].ran_ns
				  : 0);
	qsort(tmp, n_msgs, sizeof(*tmp), cmp_u64);
	/* Same index as the Sample's message_latency_us.p99 (blame.c). */
	return tmp[(size_t)(0.99 * (n_msgs - 1) + 0.5)] / 1000.0;
}

static int cmp_ran(const void *a, const void *b)
{
	uint64_t x = ((const struct culprit *)a)->ran_ns;
	uint64_t y = ((const struct culprit *)b)->ran_ns;

	return x > y ? -1 : x < y;
}

static int cmp_after(const void *a, const void *b)
{
	double x = ((const struct culprit *)a)->p99_after_us;
	double y = ((const struct culprit *)b)->p99_after_us;

	return x < y ? -1 : x > y;
}

/*
 * Computes p99_after_us for the MAX_RANKED culprits with the most run time and
 * sorts them best fix first. Returns how many were ranked. Reorders culprits[],
 * so message indices are remapped first.
 */
static size_t rank_compute(double *p99)
{
	int map[MAX_CULPRITS];
	size_t i, n;

	*p99 = p99_without(-1);
	/* Sort by run time, keeping messages pointing at the right culprit. */
	for (i = 0; i < n_culprits; i++)
		culprits[i].old = (int)i;
	qsort(culprits, n_culprits, sizeof(*culprits), cmp_ran);
	for (i = 0; i < n_culprits; i++)
		map[culprits[i].old] = (int)i;
	for (i = 0; i < n_msgs; i++)
		if (msgs[i].culprit >= 0)
			msgs[i].culprit = map[msgs[i].culprit];

	n = n_culprits < MAX_RANKED ? n_culprits : MAX_RANKED;
	for (i = 0; i < n; i++)
		culprits[i].p99_after_us = p99_without((int)i);
	/* Best first; the messages' indices are not used after this. */
	qsort(culprits, n, sizeof(*culprits), cmp_after);
	for (i = 0; i < n_msgs; i++)
		msgs[i].culprit = -1;
	return n;
}

/* A comm as a JSON string body (comms are user-controlled). */
static void print_comm(FILE *f, const char *comm)
{
	size_t i;

	for (i = 0; i < RANK_COMM_LEN && comm[i]; i++) {
		unsigned char ch = comm[i];

		if (ch == '"' || ch == '\\')
			fprintf(f, "\\%c", ch);
		else if (ch < 0x20 || ch >= 0x7f)
			fprintf(f, "\\u%04x", ch);
		else
			fputc(ch, f);
	}
}

static double best_after = -1;

void rank_print(FILE *f, const char *scope)
{
	double p99;
	size_t i, n;

	if (!n_msgs)
		return;
	n = rank_compute(&p99);
	best_after = n ? culprits[0].p99_after_us : p99;
	fprintf(f,
		"{\"event\":\"fix_ranking\",\"scope\":\"%s\","
		"\"confidence\":\"estimate\",\"messages\":%zu,\"p99_us\":%.3f,"
		"\"fixes\":[",
		scope, n_msgs, p99);
	for (i = 0; i < n && i < MAX_FIXES; i++) {
		const struct culprit *c = &culprits[i];
		double gain = p99 - c->p99_after_us;
		size_t j;

		fprintf(f, "%s{\"fix\":\"isolate CPU %u from ", i ? "," : "",
			c->cpu);
		print_comm(f, c->comm);
		fputs(c->n_pids > 1 ? " (pids " : " (pid ", f);
		for (j = 0; j < c->n_pids; j++)
			fprintf(f, "%s%u", j ? ", " : "", c->pids[j]);
		fputs(")\",\"culprit\":{\"comm\":\"", f);
		print_comm(f, c->comm);
		fprintf(f,
			"\",\"pid\":%u,\"cpu\":%u,\"ran_us\":%.3f,"
			"\"messages\":%llu,\"pids\":[",
			c->pid, c->cpu, c->ran_ns / 1000.0,
			(unsigned long long)c->messages);
		for (j = 0; j < c->n_pids; j++)
			fprintf(f, "%s%u", j ? "," : "", c->pids[j]);
		fprintf(f,
			"]},\"p99_after_us\":%.3f,\"gain_us\":%.3f,"
			"\"gain_pct\":%.1f}",
			c->p99_after_us, gain,
			p99 > 0 ? 100.0 * gain / p99 : 0.0);
	}
	fprintf(f, "]}\n");
	rank_reset(); /* message indices were cleared by rank_compute() */
}

double rank_best_p99_after_us(void)
{
	return best_after;
}

void rank_reset(void)
{
	n_msgs = 0;
	n_culprits = 0;
}
