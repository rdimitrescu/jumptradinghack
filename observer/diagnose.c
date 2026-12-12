/*
 * D (#12): structured findings. See diagnose.h and docs/features/diagnose.md.
 *
 * Rules (calibrated on results/scenarios/, F #14):
 *   1. Only a run where the consumer really waited for a CPU is diagnosed:
 *      at least DIAG_MIN_MESSAGES messages, avg wait_cpu >= DIAG_MIN_AVG_WAIT_US
 *      and wait_cpu >= DIAG_MIN_WAIT_SHARE of the total latency.
 *   2. Coverage = sum(culprits_ran_us) / sum(wait_cpu_us) (A3's
 *      culprit_attributed_pct over the run). >= DIAG_MIN_COVERAGE: the CPU was
 *      busy with other tasks -> one cpu_contention finding per culprit comm
 *      (all its pids, DI1 #49) that held >= DIAG_MIN_CULPRIT_SHARE of the
 *      wait (top DIAG_MAX_FINDINGS).
 *      Recorded: neighbour 1.00, quota 0.24.
 *   3. Under it, the CPU was mostly free while the consumer was runnable: if
 *      its cgroup (or an ancestor) has a cpu.max quota -> cpu_quota_throttling.
 *      With no quota either, nothing is reported (stderr note only).
 *   5. Quota and neighbour at once (DI9, #57). A message that waited at least
 *      half of (period - quota) was throttled: a neighbour on the same CPU
 *      runs then, so A3 credits it with the wait (coverage ~1.0 in the
 *      recorded run), but moving it would not shorten that wait. With a
 *      quota, throttled messages are left out of every culprit group and
 *      their whole wait counts for the quota. If they hold >=
 *      DIAG_MIN_CULPRIT_SHARE of the wait, or coverage is low, the run gets
 *      cpu_quota_throttling plus a cpu_contention for each group that still
 *      ran >= DIAG_MIN_CULPRIT_SHARE of the wait in the other messages.
 *      Each CPU finding carries evidence.wait_share_pct: the share of the
 *      run's wait_cpu its fix removes (the same cut as its "after").
 *   4. expected_p99_us.after (DI2, #50): diagnose_p99_without_group(), the
 *      culprit group's run time (contention) or the wait no culprit covers
 *      (quota) taken out of every message.
 *   5. impact (DI5, #53): gain_us = before - after, gain_pct = gain / before,
 *      graded high >= DIAG_GRADE_HIGH_PCT, medium >= DIAG_GRADE_MEDIUM_PCT,
 *      else low; no "after" -> "unknown". Findings print by gain_us, highest
 *      first, unknown last.
 */
#define _GNU_SOURCE /* open_memstream */
#include "diagnose.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DIAG_MIN_MESSAGES 5
#define DIAG_MIN_AVG_WAIT_US 20.0
#define DIAG_MIN_WAIT_SHARE 0.2
#define DIAG_MIN_COVERAGE 0.5
#define DIAG_MIN_CULPRIT_SHARE 0.2
#define DIAG_MAX_FINDINGS 3
#define DIAG_MAX_MSGS 4000000 /* ~200 MB; later messages are not kept */
#define DIAG_MAX_CULPRITS 256
#define DIAG_MAX_CPUS 4096
#define DIAG_MAX_PIDS 16 /* pids named per culprit comm; more are not moved */
/* DI7 (#55) slow_consumer: queued share and per-syscall run totals (#54). */
#define DIAG_SLOW_QUEUED_SHARE 0.5 /* sum(queued) / sum(latency) */
#define DIAG_SLOW_PER_MSG 0.5	   /* calls of the syscall per message */
#define DIAG_SLOW_BUCKET 2	   /* hist[2] = <1ms: calls of >= 100 us */
/* DI5 (#53) impact.grade, from gain_pct (recorded: see diagnose.md). */
#define DIAG_GRADE_HIGH_PCT 50.0
#define DIAG_GRADE_MEDIUM_PCT 10.0

static pid_t target;
static struct diag_msg *msgs;
static size_t n_msgs, cap_msgs;
static unsigned long long n_dropped;

static bool sys_read;	      /* cgroup and CPU list read */
static char cg_path[512];     /* the cgroup that holds the quota */
static char cg_cpu_max[64];   /* its cpu.max, "" = no quota found */
static char online[256] = ""; /* /sys/devices/system/cpu/online */
/* DI9 (#57): the quota cgroup's cpu.stat at the first message. */
static bool have_cpu_stat;
static double throttle_us = INFINITY; /* see set_throttle_us() */
static unsigned long long nr_throttled0, throttled_usec0;

/*
 * The wait from which a message counts as throttled: half of
 * (period - quota) of cg_cpu_max; INFINITY without a quota.
 */
static void set_throttle_us(void)
{
	double quota, period;

	throttle_us = INFINITY;
	if (sscanf(cg_cpu_max, "%lf %lf", &quota, &period) == 2 &&
	    period > quota)
		throttle_us = (period - quota) / 2;
}

void diagnose_start(pid_t target_pid)
{
	target = target_pid;
	n_msgs = 0;
	n_dropped = 0;
	sys_read = false;
	cg_path[0] = cg_cpu_max[0] = online[0] = 0;
	have_cpu_stat = false;
	set_throttle_us();
	diagnose_set_sched_totals(NULL); /* DI6 (#54) */
	diagnose_set_syscall_totals(NULL, 0);
	diagnose_set_observer_cost(0, 0); /* DI10 (#58) */
}

static bool read_line(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(path, "r");
	bool ok;

	if (!f)
		return false;
	ok = fgets(buf, (int)len, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = 0;
	return ok;
}

/* nr_throttled and throttled_usec from cg_path's cpu.stat; false if gone. */
static bool read_cpu_stat(unsigned long long *nr, unsigned long long *usec)
{
	char path[640], line[128];
	int got = 0;
	FILE *f;

	snprintf(path, sizeof(path), "/sys/fs/cgroup%s/cpu.stat", cg_path);
	f = fopen(path, "r");
	if (!f)
		return false;
	while (fgets(line, sizeof(line), f)) {
		got += sscanf(line, "nr_throttled %llu", nr) == 1;
		got += sscanf(line, "throttled_usec %llu", usec) == 1;
	}
	fclose(f);
	return got == 2;
}

/*
 * The target's cgroup v2 path, then the nearest cgroup up the tree whose
 * cpu.max is not "max ..." (a CFS bandwidth quota). Read at the first
 * message, not at start: in launch mode a wrapper such as systemd-run
 * moves the target into its scope only after exec.
 */
static void read_system(void)
{
	char path[640], buf[sizeof(cg_path)], line[sizeof(cg_path) + 8];
	char *slash;
	FILE *f;

	sys_read = true;
	if (!online[0])
		read_line("/sys/devices/system/cpu/online", online,
			  sizeof(online));
	if (cg_path[0])
		return; /* set by diagnose_set_system() */

	snprintf(path, sizeof(path), "/proc/%d/cgroup", target);
	f = fopen(path, "r");
	if (!f)
		return;
	buf[0] = 0;
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, "0::", 3)) {
			line[strcspn(line, "\n")] = 0;
			snprintf(buf, sizeof(buf), "%s", line + 3);
			break;
		}
	fclose(f);
	if (!buf[0])
		return;

	for (;;) {
		char max[sizeof(cg_cpu_max)];

		snprintf(path, sizeof(path), "/sys/fs/cgroup%s/cpu.max",
			 strcmp(buf, "/") ? buf : "");
		if (read_line(path, max, sizeof(max)) &&
		    strncmp(max, "max", 3)) {
			snprintf(cg_path, sizeof(cg_path), "%s", buf);
			snprintf(cg_cpu_max, sizeof(cg_cpu_max), "%s", max);
			set_throttle_us();
			have_cpu_stat =
				read_cpu_stat(&nr_throttled0, &throttled_usec0);
			return;
		}
		slash = strrchr(buf, '/');
		if (!slash || slash == buf)
			return;
		*slash = 0;
	}
}

void diagnose_set_system(const char *cgroup, const char *cpu_max,
			 const char *online_cpus)
{
	if (cgroup)
		snprintf(cg_path, sizeof(cg_path), "%s", cgroup);
	if (cpu_max)
		snprintf(cg_cpu_max, sizeof(cg_cpu_max), "%s",
			 strncmp(cpu_max, "max", 3) ? cpu_max : "");
	set_throttle_us();
	if (online_cpus)
		snprintf(online, sizeof(online), "%s", online_cpus);
}

void diagnose_add(const struct diag_msg *m)
{
	if (!sys_read)
		read_system();
	if (n_msgs == cap_msgs) {
		size_t cap = cap_msgs ? cap_msgs * 2 : 4096;
		struct diag_msg *n;

		if (cap > DIAG_MAX_MSGS ||
		    !(n = realloc(msgs, cap * sizeof(*msgs)))) {
			n_dropped++;
			return;
		}
		msgs = n;
		cap_msgs = cap;
	}
	msgs[n_msgs++] = *m;
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

/*
 * The share of message m that a fix would remove (DI2, #50). comm: m's run
 * time of that culprit group, with the same filter find_contention() groups
 * by. NULL: the wait no culprit covers (the throttled part, for a quota).
 */
static double cut_us(const struct diag_msg *m, const char *comm)
{
	double cut;

	if (!comm)
		cut = m->wait_cpu_us >= throttle_us /* DI9 (#57) */
			      ? m->wait_cpu_us
			      : m->wait_cpu_us - m->culprits_ran_us;
	else if (m->wait_cpu_us >= throttle_us)
		return 0; /* throttled: moving the culprit does not help */
	else if (!m->culprit_ran_us || m->culprit_pid == target ||
		 m->culprit_pid == getpid() ||
		 strncmp(m->culprit_comm, comm, DIAG_COMM_LEN - 1))
		return 0;
	else
		cut = m->culprit_ran_us;
	if (cut < 0)
		cut = 0;
	return cut > m->latency_us ? m->latency_us : cut; /* as B (rank.c) */
}

/* p99 latency with each message's cut_us() removed; see diagnose.h. */
static double p99_cut(const char *comm, bool cut)
{
	double *v, p;
	size_t i;

	if (!n_msgs || !(v = malloc(n_msgs * sizeof(*v))))
		return NAN;
	for (i = 0; i < n_msgs; i++)
		v[i] = msgs[i].latency_us - (cut ? cut_us(&msgs[i], comm) : 0);
	qsort(v, n_msgs, sizeof(*v), cmp_double);
	/* Same rank as the Sample's message_latency_us.p99 (blame.c). */
	p = v[(size_t)(0.99 * (n_msgs - 1) + 0.5)];
	free(v);
	return p;
}

static double p99_us(void)
{
	double p = p99_cut(NULL, false);

	return isnan(p) ? 0 : p;
}

double diagnose_p99_without_group(const char *comm)
{
	return p99_cut(comm, true);
}

/*
 * DI4 (#52): A2's breakdown averaged over the messages at or above `p99`
 * (p99_us() is one of the latencies, so at least one message; the parts add
 * up to their average latency), then explained_pct = (p99 - after) / p99.
 */
static void print_breakdown_p99(FILE *out, double p99, double after)
{
	double q = 0, w = 0, k = 0;
	size_t i, n = 0;

	for (i = 0; i < n_msgs; i++) {
		if (msgs[i].latency_us < p99)
			continue;
		q += msgs[i].queued_us;
		w += msgs[i].wait_cpu_us;
		k += msgs[i].kernel_us;
		n++;
	}
	if (n)
		q /= n, w /= n, k /= n;
	fprintf(out,
		",\"breakdown_p99_us\":{\"queued\":%.1f,\"wait_cpu\":%.1f,"
		"\"kernel\":%.1f}",
		q, w, k);
	/* The share of the p99 the fix removes; null without an "after". */
	fputs(",\"explained_pct\":", out);
	if (isnan(after) || p99 <= 0)
		fputs("null", out);
	else
		fprintf(out, "%.1f", 100.0 * (p99 - after) / p99);
}

/* Online CPUs minus `cpu`, as a taskset list ("0-2,4-19"); false if none. */
static bool other_cpus(int cpu, char *out, size_t len)
{
	static unsigned char on[DIAG_MAX_CPUS];
	const char *s = online;
	size_t used = 0;
	bool any = false;
	int a, b, i;

	memset(on, 0, sizeof(on));
	while (*s) {
		char *end;

		a = (int)strtol(s, &end, 10);
		if (end == s)
			break;
		b = a;
		if (*end == '-')
			b = (int)strtol(end + 1, &end, 10);
		for (i = a; i <= b && i >= 0 && i < DIAG_MAX_CPUS; i++)
			on[i] = 1;
		s = *end == ',' ? end + 1 : end;
		if (*end != ',')
			break;
	}
	if (cpu >= 0 && cpu < DIAG_MAX_CPUS)
		on[cpu] = 0;

	out[0] = 0;
	for (i = 0; i < DIAG_MAX_CPUS; i++) {
		if (!on[i])
			continue;
		a = i;
		while (i + 1 < DIAG_MAX_CPUS && on[i + 1])
			i++;
		used += snprintf(out + used, used < len ? len - used : 0,
				 a == i ? "%s%d" : "%s%d-%d", any ? "," : "", a,
				 i);
		any = true;
	}
	return any && used < len;
}

static void print_json_str(FILE *out, const char *s, size_t max)
{
	size_t i;

	fputc('"', out);
	for (i = 0; i < max && s[i]; i++) {
		unsigned char ch = s[i];

		if (ch == '"' || ch == '\\')
			fprintf(out, "\\%c", ch);
		else if (ch < 0x20 || ch >= 0x7f)
			fprintf(out, "\\u%04x", ch);
		else
			fputc(ch, out);
	}
	fputc('"', out);
}

struct run_totals {
	double wait_us, latency_us, culprits_us;
	double throttled_us; /* DI9 (#57): wait in throttled messages */
};

/* DI5 (#53): each printed finding's gain_us, in print order; NAN = unknown. */
static double *gains;
static size_t n_gains, cap_gains;

/*
 * ,"impact":{...}: what the fix buys at p99 (the same before/after as
 * expected_p99_us, so gain_pct equals explained_pct). Without an "after"
 * nothing is invented: null numbers, grade "unknown". Records the gain for
 * diagnose_finish()'s sort; every finding line prints this exactly once.
 */
static void print_impact(FILE *out, double before, double after)
{
	double gain = NAN, pct;
	double *n;

	fputs(",\"impact\":", out);
	if (isnan(after) || !(before > 0)) {
		fputs("{\"gain_us\":null,\"gain_pct\":null,"
		      "\"grade\":\"unknown\"}",
		      out);
	} else {
		gain = before - after;
		pct = 100.0 * gain / before;
		fprintf(out,
			"{\"gain_us\":%.1f,\"gain_pct\":%.1f,\"grade\":\"%s\"}",
			gain, pct,
			pct >= DIAG_GRADE_HIGH_PCT     ? "high"
			: pct >= DIAG_GRADE_MEDIUM_PCT ? "medium"
						       : "low");
	}
	if (n_gains == cap_gains) {
		size_t cap = cap_gains ? cap_gains * 2 : 8;

		if (!(n = realloc(gains, cap * sizeof(*gains))))
			return; /* the count check then prints unsorted */
		gains = n;
		cap_gains = cap;
	}
	gains[n_gains++] = gain;
}

/* DI10 (#58): C's run totals, from main.c. */
static unsigned long long obs_run_time_ns, obs_messages;

void diagnose_set_observer_cost(unsigned long long bpf_run_time_ns,
				unsigned long long messages)
{
	obs_run_time_ns = messages ? bpf_run_time_ns : 0;
	obs_messages = messages;
}

/*
 * ,"observer":{...}: BPF ns per message (as the Samples' bpf_ns_per_message,
 * over the run) and its share of the mean message latency.
 */
static void print_observer(FILE *out, double latency_us)
{
	double ns, mean_ns;

	if (!obs_messages || !n_msgs)
		return;
	ns = (double)obs_run_time_ns / obs_messages;
	mean_ns = 1000.0 * latency_us / n_msgs;
	fprintf(out,
		",\"observer\":{\"ns_per_message\":%.1f,"
		"\"share_of_latency_pct\":%.3f}",
		ns, mean_ns > 0 ? 100.0 * ns / mean_ns : 0.0);
}

/*
 * DI8 (#56): ,"sched":{...} inside evidence, the --sched run totals (DI6) as
 * raw counters. Nothing when no totals were set (no --sched). Every kind gets
 * cpu_percent (CPU time / wall time since attach) and the three switch
 * counters; cpu_quota_throttling adds quota_pct (cpu.max quota / period).
 * slow_consumer (DI7, #55) adds voluntary_per_message (voluntary / messages):
 * about 1 when the consumer blocks once per message (e.g. in fsync).
 */
static void print_sched_evidence(FILE *out, enum diag_kind kind)
{
	const struct diag_sched_totals *s = diagnose_sched_totals();
	double quota, period;

	if (!s)
		return;
	fputs(",\"sched\":{\"cpu_percent\":", out);
	if (s->wall_ms > 0)
		fprintf(out, "%.1f", 100.0 * s->cpu_time_ms / s->wall_ms);
	else
		fputs("null", out);
	fprintf(out,
		",\"voluntary\":%llu,\"involuntary\":%llu,\"migrations\":%llu",
		s->voluntary, s->involuntary, s->migrations);
	if (kind == DIAG_CPU_QUOTA_THROTTLING &&
	    sscanf(cg_cpu_max, "%lf %lf", &quota, &period) == 2 && period > 0)
		fprintf(out, ",\"quota_pct\":%.1f", 100.0 * quota / period);
	if (kind == DIAG_SLOW_CONSUMER && n_msgs)
		fprintf(out, ",\"voluntary_per_message\":%.2f",
			(double)s->voluntary / n_msgs);
	fputc('}', out);
}

/* One culprit group: every pid seen with one comm (DI1, #49). */
struct culprit_acc {
	pid_t pid; /* the first pid seen */
	pid_t pids[DIAG_MAX_PIDS];
	size_t n_pids;
	char comm[DIAG_COMM_LEN];
	double ran_us, wait_us;
	unsigned long long messages;
};

/*
 * g: the contention finding's group (all its pids), NULL for a quota.
 * culprit_ran_us: the group's run time, or the wait no culprit covers.
 */
static void print_finding(FILE *out, const struct diag_finding *f,
			  const struct run_totals *t, double culprit_ran_us,
			  double after, const struct culprit_acc *g)
{
	char cpus[1024];
	size_t j;

	fprintf(out,
		"{\"event\":\"finding\",\"finding\":\"%s\","
		"\"target_pid\":%d,\"cpu\":",
		f->kind == DIAG_CPU_CONTENTION ? "cpu_contention"
					       : "cpu_quota_throttling",
		f->target_pid);
	if (f->cpu >= 0)
		fprintf(out, "%d", f->cpu);
	else
		fputs("null", out);

	if (f->kind == DIAG_CPU_CONTENTION) {
		fputs(",\"culprit\":{\"comm\":", out);
		print_json_str(out, f->culprit_comm, DIAG_COMM_LEN);
		fprintf(out, ",\"pid\":%d,\"pids\":[", f->culprit_pid);
		for (j = 0; j < g->n_pids; j++)
			fprintf(out, "%s%d", j ? "," : "", g->pids[j]);
		fputs("]}", out);
	} else {
		fputs(",\"culprit\":null,\"cgroup\":{\"path\":", out);
		print_json_str(out, cg_path, sizeof(cg_path));
		fputs(",\"cpu_max\":", out);
		print_json_str(out, cg_cpu_max, sizeof(cg_cpu_max));
		fputc('}', out);
	}

	fprintf(out,
		",\"evidence\":{\"messages\":%zu,\"messages_affected\":%llu,"
		"\"avg_wait_cpu_us\":%.3f,\"wait_cpu_share_pct\":%.1f,"
		"\"culprit_attributed_pct\":%.1f",
		n_msgs, f->messages_affected, f->avg_wait_cpu_us,
		t->latency_us ? 100.0 * t->wait_us / t->latency_us : 0.0,
		t->wait_us ? 100.0 * t->culprits_us / t->wait_us : 0.0);
	fprintf(out, ",\"wait_share_pct\":%.1f", /* DI9 (#57) */
		t->wait_us ? 100.0 * culprit_ran_us / t->wait_us : 0.0);
	if (f->kind == DIAG_CPU_CONTENTION)
		fprintf(out, ",\"culprit_ran_us\":%.3f", culprit_ran_us);
	if (f->kind == DIAG_CPU_QUOTA_THROTTLING && have_cpu_stat) {
		unsigned long long nr, usec; /* DI9 (#57), kernel's own count */

		if (read_cpu_stat(&nr, &usec))
			fprintf(out,
				",\"cpu_stat\":{\"nr_throttled\":%llu,"
				"\"throttled_usec\":%llu}",
				nr - nr_throttled0, usec - throttled_usec0);
	}
	print_sched_evidence(out, f->kind);
	print_breakdown_p99(out, f->p99_before_us, after);
	print_observer(out, t->latency_us); /* DI10 (#58) */
	fputs("},\"fix\":", out);

	if (f->kind == DIAG_CPU_CONTENTION &&
	    other_cpus(f->cpu, cpus, sizeof(cpus))) {
		/* One taskset per pid of the group, joined with "; ". */
		fputc('"', out);
		for (j = 0; j < g->n_pids; j++)
			fprintf(out, "%staskset -a -cp %s %d", j ? "; " : "",
				cpus, g->pids[j]);
		fputc('"', out);
	} else if (f->kind == DIAG_CPU_QUOTA_THROTTLING) {
		/* Lift the quota, keep the period: "max <period>". */
		const char *period = strchr(cg_cpu_max, ' ');

		fprintf(out, "\"echo 'max %s' > /sys/fs/cgroup%s/cpu.max\"",
			period ? period + 1 : "100000", cg_path);
	} else {
		fputs("null", out);
	}

	fprintf(out, ",\"expected_p99_us\":{\"before\":%.3f,\"after\":",
		f->p99_before_us);
	if (isnan(after))
		fputs("null", out);
	else
		fprintf(out, "%.3f", after);
	fputc('}', out);
	print_impact(out, f->p99_before_us, after); /* DI5 (#53) */
	fputs(",\"confidence\":\"estimate\"}\n", out);
}

static int cmp_acc(const void *a, const void *b)
{
	double x = ((const struct culprit_acc *)a)->ran_us;
	double y = ((const struct culprit_acc *)b)->ran_us;

	return x > y ? -1 : x < y;
}

/*
 * The CPU most of `comm`'s messages waited on (NULL: all with a wait). The
 * target and the observer are never part of a culprit group.
 */
static int mode_cpu(const char *comm)
{
	static unsigned int count[DIAG_MAX_CPUS];
	unsigned int best = 0;
	int cpu = -1;
	size_t i;

	memset(count, 0, sizeof(count));
	for (i = 0; i < n_msgs; i++) {
		const struct diag_msg *m = &msgs[i];

		if (m->culprit_cpu >= DIAG_MAX_CPUS ||
		    (comm ? !m->culprit_ran_us || m->culprit_pid == target ||
				     m->culprit_pid == getpid() ||
				     strncmp(m->culprit_comm, comm,
					     DIAG_COMM_LEN - 1)
			  : m->wait_cpu_us < DIAG_MIN_AVG_WAIT_US))
			continue;
		if (++count[m->culprit_cpu] > best) {
			best = count[m->culprit_cpu];
			cpu = (int)m->culprit_cpu;
		}
	}
	return cpu;
}

static int find_contention(FILE *out, const struct run_totals *t)
{
	static struct culprit_acc acc[DIAG_MAX_CULPRITS];
	size_t n_acc = 0, i, j, k;
	pid_t self = getpid();
	int found = 0;

	for (i = 0; i < n_msgs; i++) {
		const struct diag_msg *m = &msgs[i];

		if (!m->culprit_ran_us || m->culprit_pid == target ||
		    m->culprit_pid == self || !cut_us(m, m->culprit_comm))
			continue; /* cut_us(): not when throttled (DI9) */
		for (j = 0; j < n_acc && strncmp(acc[j].comm, m->culprit_comm,
						 DIAG_COMM_LEN - 1);
		     j++)
			;
		if (j == n_acc) {
			if (n_acc == DIAG_MAX_CULPRITS)
				continue;
			memset(&acc[j], 0, sizeof(acc[j]));
			acc[j].pid = m->culprit_pid;
			memcpy(acc[j].comm, m->culprit_comm, DIAG_COMM_LEN);
			acc[j].comm[DIAG_COMM_LEN - 1] = 0;
			n_acc++;
		}
		for (k = 0;
		     k < acc[j].n_pids && acc[j].pids[k] != m->culprit_pid; k++)
			;
		if (k == acc[j].n_pids && k < DIAG_MAX_PIDS)
			acc[j].pids[acc[j].n_pids++] = m->culprit_pid;
		acc[j].ran_us += m->culprit_ran_us;
		acc[j].wait_us += m->wait_cpu_us;
		acc[j].messages++;
	}
	qsort(acc, n_acc, sizeof(*acc), cmp_acc);

	for (i = 0; i < n_acc && found < DIAG_MAX_FINDINGS; i++) {
		struct diag_finding f = {
			.kind = DIAG_CPU_CONTENTION,
			.target_pid = target,
			.culprit_pid = acc[i].pid,
			.messages_affected = acc[i].messages,
			.avg_wait_cpu_us = acc[i].wait_us / acc[i].messages,
			.p99_before_us = p99_us(),
		};

		if (acc[i].ran_us < DIAG_MIN_CULPRIT_SHARE * t->wait_us)
			break; /* sorted: the rest are smaller */
		f.cpu = mode_cpu(acc[i].comm);
		memcpy(f.culprit_comm, acc[i].comm, DIAG_COMM_LEN);
		print_finding(out, &f, t, acc[i].ran_us,
			      diagnose_p99_without_group(acc[i].comm), &acc[i]);
		found++;
	}
	return found;
}

static int find_quota(FILE *out, const struct run_totals *t)
{
	struct diag_finding f = {
		.kind = DIAG_CPU_QUOTA_THROTTLING,
		.target_pid = target,
		.p99_before_us = p99_us(),
	};
	double wait = 0, uncovered = 0;
	size_t i;

	if (!cg_cpu_max[0]) {
		fprintf(stderr,
			"diagnose: the consumer waited for a CPU, but neither "
			"another task (%.0f%% attributed) nor a CPU quota "
			"explains it; no finding\n",
			t->wait_us ? 100.0 * t->culprits_us / t->wait_us : 0.0);
		return 0;
	}
	for (i = 0; i < n_msgs; i++) {
		if (msgs[i].wait_cpu_us >= DIAG_MIN_AVG_WAIT_US) {
			f.messages_affected++;
			wait += msgs[i].wait_cpu_us;
		}
		uncovered += cut_us(&msgs[i], NULL);
	}
	f.avg_wait_cpu_us =
		f.messages_affected ? wait / f.messages_affected : 0;
	f.cpu = mode_cpu(NULL);
	print_finding(out, &f, t, uncovered, diagnose_p99_without_group(NULL),
		      NULL);
	return 1;
}

/*
 * DI7 (#55): slow_consumer. Most of the latency is `queued` (the message sat
 * in the socket while the consumer was busy with earlier ones) and a syscall
 * the consumer makes at least DIAG_SLOW_PER_MSG times per message mostly
 * takes >= 100 us (hist[2..4]). Needs the --per-syscall run totals (DI6), so
 * a run without them never gets this finding. Waiting syscalls (poll, sleep)
 * mean the consumer was idle, not slow, and are never named.
 */
static const double slow_edge_us[DIAG_HIST_BUCKETS] = {0, 0, 100, 1000, 10000};

static bool is_wait_syscall(const char *name)
{
	static const char *const waits[] = {
		"poll",		"ppoll",	 "select",
		"pselect6",	"epoll_wait",	 "epoll_pwait",
		"epoll_pwait2", "nanosleep",	 "clock_nanosleep",
		"pause",	"rt_sigsuspend", "rt_sigtimedwait",
	};
	size_t i;

	for (i = 0; i < sizeof(waits) / sizeof(waits[0]); i++)
		if (!strcmp(name, waits[i]))
			return true;
	return false;
}

static int find_slow_consumer(FILE *out)
{
	const struct diag_syscall_totals *best = NULL;
	double queued = 0, latency = 0, best_us = 0;
	unsigned long long best_slow = 0;
	size_t n_sys, i;
	const struct diag_syscall_totals *sys = diagnose_syscall_totals(&n_sys);
	int b;

	if (n_msgs < DIAG_MIN_MESSAGES || !n_sys)
		return 0;
	for (i = 0; i < n_msgs; i++) {
		queued += msgs[i].queued_us;
		latency += msgs[i].latency_us;
	}
	if (!latency || queued < DIAG_SLOW_QUEUED_SHARE * latency)
		return 0;

	for (i = 0; i < n_sys; i++) {
		unsigned long long slow = 0;
		double us = 0;

		if (!sys[i].name || is_wait_syscall(sys[i].name) ||
		    sys[i].count < DIAG_SLOW_PER_MSG * n_msgs)
			continue;
		for (b = DIAG_SLOW_BUCKET; b < DIAG_HIST_BUCKETS; b++) {
			slow += sys[i].hist[b];
			us += sys[i].hist[b] * slow_edge_us[b];
		}
		us /= n_msgs; /* lower bound: each call at its bucket's edge */
		if (2 * slow <= sys[i].count || us <= best_us)
			continue;
		best = &sys[i];
		best_us = us;
		best_slow = slow;
	}
	if (!best)
		return 0;

	fprintf(out,
		"{\"event\":\"finding\",\"finding\":\"slow_consumer\","
		"\"target_pid\":%d,\"cpu\":null,\"culprit\":null,"
		"\"syscall\":{\"name\":",
		target);
	print_json_str(out, best->name, 64);
	fprintf(out,
		",\"per_message\":%.2f,\"slow_calls\":%llu},"
		"\"evidence\":{\"messages\":%zu,\"queued_share_pct\":%.1f,"
		"\"avg_queued_us\":%.3f,\"syscall_calls\":%llu,"
		"\"slow_us_per_message_min\":%.3f",
		(double)best->count / n_msgs, best_slow, n_msgs,
		100.0 * queued / latency, queued / n_msgs, best->count,
		best_us);
	print_sched_evidence(out, DIAG_SLOW_CONSUMER); /* DI8 (#56) */
	print_breakdown_p99(out, p99_us(), NAN);       /* DI4 (#52) */
	print_observer(out, latency);		       /* DI10 (#58) */
	fputs("},\"fix\":", out);
	/* Advice for a code change, not a command (G refuses to run it). */
	if (best_us >= 1000)
		fprintf(out, "\"consumer spends ~%.1f ms", best_us / 1000);
	else
		fprintf(out, "\"consumer spends ~%.0f us", best_us);
	fprintf(out,
		" per message in %s; batch or move it off the message path\","
		"\"expected_p99_us\":{\"before\":%.3f,\"after\":null}",
		best->name, p99_us());
	print_impact(out, p99_us(), NAN); /* DI5 (#53): unknown */
	fputs(",\"confidence\":\"estimate\"}\n", out);
	return 1;
}

/* One finding line of diagnose_finish()'s buffer, for the DI5 sort. */
struct finding_line {
	const char *s;
	size_t len, idx;
	double gain_us; /* NAN = unknown */
};

static int cmp_line(const void *a, const void *b)
{
	const struct finding_line *x = a, *y = b;
	bool ux = isnan(x->gain_us), uy = isnan(y->gain_us);

	if (ux != uy)
		return ux - uy; /* unknown last */
	if (!ux && x->gain_us != y->gain_us)
		return x->gain_us > y->gain_us ? -1 : 1;
	return (x->idx > y->idx) - (x->idx < y->idx); /* stable */
}

/*
 * Print buf's finding lines by gain_us, highest first (DI5, #53). Line i
 * goes with gains[i]; if the counts differ, print them as they came.
 */
static void print_sorted(FILE *out, const char *buf, size_t len)
{
	struct finding_line *l = NULL;
	const char *s = buf, *e;
	size_t n = 0, i;

	if (n_gains && (l = calloc(n_gains, sizeof(*l))))
		for (; s < buf + len && (e = memchr(s, '\n', buf + len - s));
		     s = e + 1, n++) {
			if (n == n_gains)
				break;
			l[n] = (struct finding_line){s, e + 1 - s, n, gains[n]};
		}
	if (!l || n != n_gains || s != buf + len) {
		fwrite(buf, 1, len, out);
		free(l);
		return;
	}
	qsort(l, n, sizeof(*l), cmp_line);
	for (i = 0; i < n; i++)
		fwrite(l[i].s, 1, l[i].len, out);
	free(l);
}

int diagnose_finish(FILE *out)
{
	struct run_totals t = {0};
	char *buf = NULL;
	size_t len = 0;
	FILE *mem = open_memstream(&buf, &len);
	FILE *w = mem ? mem : out; /* no memory: print unsorted */
	int found;
	size_t i;

	if (!sys_read)
		read_system();
	for (i = 0; i < n_msgs; i++) {
		t.wait_us += msgs[i].wait_cpu_us;
		t.latency_us += msgs[i].latency_us;
		t.culprits_us += msgs[i].culprits_ran_us;
		if (msgs[i].wait_cpu_us >= throttle_us)
			t.throttled_us += msgs[i].wait_cpu_us;
	}
	if (n_dropped)
		fprintf(stderr,
			"diagnose: kept the first %zu messages "
			"(%llu more not diagnosed)\n",
			n_msgs, n_dropped);

	n_gains = 0;
	if (n_msgs < DIAG_MIN_MESSAGES ||
	    t.wait_us / n_msgs < DIAG_MIN_AVG_WAIT_US ||
	    t.wait_us < DIAG_MIN_WAIT_SHARE * t.latency_us)
		found = 0; /* the consumer did not wait for a CPU */
	else if (t.culprits_us >= DIAG_MIN_COVERAGE * t.wait_us &&
		 t.throttled_us < DIAG_MIN_CULPRIT_SHARE * t.wait_us)
		found = find_contention(w, &t);
	else if (cg_cpu_max[0]) /* DI9 (#57): a neighbour may add to a quota */
		found = find_contention(w, &t) + find_quota(w, &t);
	else
		found = find_quota(w, &t); /* stderr note, no finding */
	found += find_slow_consumer(w);	   /* DI7 (#55), independent of CPU */
	if (mem) {
		fclose(mem); /* sets buf and len */
		print_sorted(out, buf, len);
		free(buf);
	}
	fflush(out);
	return found;
}

/* DI6 (#54): run totals from --sched and --per-syscall, stored for D. */
static struct diag_sched_totals sched_tot;
static bool have_sched_tot;
static struct diag_syscall_totals *sys_tot;
static size_t n_sys_tot;

void diagnose_set_sched_totals(const struct diag_sched_totals *t)
{
	have_sched_tot = t != NULL;
	if (t)
		sched_tot = *t;
}

int diagnose_set_syscall_totals(const struct diag_syscall_totals *t, size_t n)
{
	struct diag_syscall_totals *copy = NULL;

	if (n) {
		copy = malloc(n * sizeof(*copy));
		if (!copy)
			return -1;
		memcpy(copy, t, n * sizeof(*copy));
	}
	free(sys_tot);
	sys_tot = copy;
	n_sys_tot = n;
	return 0;
}

const struct diag_sched_totals *diagnose_sched_totals(void)
{
	return have_sched_tot ? &sched_tot : NULL;
}

const struct diag_syscall_totals *diagnose_syscall_totals(size_t *n)
{
	*n = n_sys_tot;
	return sys_tot;
}
