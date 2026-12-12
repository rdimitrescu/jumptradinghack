/* D (#12): the finding classifier, without BPF or root. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diagnose.h"
#include "test_check.h"

static char out[8192];
static char before_sched[sizeof(out)];

/* Runs diagnose_finish() into `out`; returns the number of findings. */
static int finish(void)
{
	FILE *f = tmpfile();
	size_t n;
	int found;

	found = diagnose_finish(f);
	rewind(f);
	n = fread(out, 1, sizeof(out) - 1, f);
	out[n] = 0;
	fclose(f);
	return found;
}

/* Removes `,"key":{...}` (no nested braces) from `s`. */
static void strip_key(char *s, const char *key)
{
	char pat[64], *a, *b;

	snprintf(pat, sizeof(pat), ",\"%s\":{", key);
	a = strstr(s, pat);
	if (!a || !(b = strchr(a, '}')))
		return;
	memmove(a, b + 1, strlen(b + 1) + 1);
}

static void add(int n, double latency, double wait, double culprits, double top,
		pid_t pid, const char *comm)
{
	struct diag_msg m = {
		.latency_us = latency,
		.wait_cpu_us = wait,
		.culprits_ran_us = culprits,
		.culprit_ran_us = top,
		.culprit_pid = pid,
		.culprit_cpu = 3,
	};
	int i;

	strncpy(m.culprit_comm, comm, DIAG_COMM_LEN - 1);
	for (i = 0; i < n; i++)
		diagnose_add(&m);
}

int main(void)
{
	/* Clean run: no wait for a CPU -> no finding. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 30, 0.01, 0, 0, 0, "");
	CHECK(finish() == 0);
	CHECK(out[0] == 0);

	/* Noisy neighbour: one culprit covers the wait -> one finding. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 940, 855, 855, 855, 5121, "sh");
	CHECK(finish() == 1);
	CHECK(strstr(out,
		     "\"event\":\"finding\",\"finding\":\"cpu_contention\""));
	CHECK(strstr(out, "\"target_pid\":4242,\"cpu\":3"));
	CHECK(strstr(
		out,
		"\"culprit\":{\"comm\":\"sh\",\"pid\":5121,\"pids\":[5121]}"));
	CHECK(strstr(out, "\"messages_affected\":100"));
	CHECK(strstr(out, "\"fix\":\"taskset -a -cp 0-2,4-7 5121\""));
	/* DI9 (#57): sh's run time is all of the wait. */
	CHECK(strstr(out, "\"culprit_attributed_pct\":100.0,"
			  "\"wait_share_pct\":100.0,\"culprit_ran_us\""));
	/* DI2 (#50): after = p99 without sh's 855 us in each wait. */
	CHECK(strstr(out, "\"before\":940.000,\"after\":85.000"));
	CHECK(strstr(out, ",\"explained_pct\":91.0},\"fix\":"));
	CHECK(strstr(out, "\"confidence\":\"estimate\"}\n"));
	/* DI5 (#53): 940 -> 85 us is a 91 % gain: high. */
	CHECK(strstr(out, "\"after\":85.000},\"impact\":{\"gain_us\":855.0,"
			  "\"gain_pct\":91.0,\"grade\":\"high\"},"
			  "\"confidence\""));
	strcpy(before_sched, out);

	/* DI3: the A2 breakdown is carried, but changes no finding (yet). */
	{
		static char before[sizeof(out)];
		struct diag_msg m = {
			.latency_us = 940,
			.wait_cpu_us = 855,
			.queued_us = 50,
			.kernel_us = 35,
			.truncated = 1,
			.culprits_ran_us = 855,
			.culprit_ran_us = 855,
			.culprit_pid = 5121,
			.culprit_cpu = 3,
			.culprit_comm = "sh",
		};
		int i;

		strcpy(before, out);
		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		for (i = 0; i < 100; i++)
			diagnose_add(&m);
		CHECK(finish() == 1);
		/* Only DI4's breakdown_p99_us (#52) differs. */
		CHECK(strstr(out, ",\"breakdown_p99_us\":{\"queued\":50.0,"
				  "\"wait_cpu\":855.0,\"kernel\":35.0}"));
		strip_key(out, "breakdown_p99_us");
		strip_key(before, "breakdown_p99_us");
		CHECK(strcmp(out, before) == 0);
	}

	/*
	 * DI4 (#52): the breakdown averages only the messages at or above p99:
	 * 98 fast ones and 2 slow ones of two kinds: p99 is the rank 98 of 100.
	 */
	{
		struct diag_msg fast = {.latency_us = 100,
					.wait_cpu_us = 80,
					.queued_us = 10,
					.kernel_us = 10},
				slow1 = {.latency_us = 4000,
					 .wait_cpu_us = 3900,
					 .queued_us = 40,
					 .kernel_us = 60},
				slow2 = {.latency_us = 4000,
					 .wait_cpu_us = 3800,
					 .queued_us = 120,
					 .kernel_us = 80};
		int i;

		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		for (i = 0; i < 100; i++) {
			struct diag_msg m = i == 98   ? slow1
					    : i == 99 ? slow2
						      : fast;

			m.culprits_ran_us = m.culprit_ran_us = m.wait_cpu_us;
			m.culprit_pid = 5121;
			m.culprit_cpu = 3;
			strcpy(m.culprit_comm, "sh");
			diagnose_add(&m);
		}
		CHECK(finish() == 1);
		CHECK(strstr(out, "\"breakdown_p99_us\":{\"queued\":80.0,"
				  "\"wait_cpu\":3850.0,\"kernel\":70.0}"));
	}

	/*
	 * DI1 (#49): stress-ng --cpu 2, two pids with one comm -> one finding
	 * naming both, and a fix that moves both.
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(50, 940, 855, 855, 855, 5121, "stress-ng-cpu");
	add(50, 940, 855, 855, 855, 5122, "stress-ng-cpu");
	CHECK(finish() == 1);
	CHECK(strstr(out, "\"culprit\":{\"comm\":\"stress-ng-cpu\",\"pid\":"
			  "5121,\"pids\":[5121,5122]}"));
	CHECK(strstr(out, "\"messages_affected\":100"));
	CHECK(strstr(out, "\"culprit_ran_us\":85500.000"));
	CHECK(strstr(out, "\"fix\":\"taskset -a -cp 0-2,4-7 5121; "
			  "taskset -a -cp 0-2,4-7 5122\""));

	/* Different comms are never merged: two findings. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(50, 940, 855, 855, 855, 5121, "sh");
	add(50, 940, 855, 855, 855, 5122, "yes");
	CHECK(finish() == 2);
	CHECK(strstr(out, "\"pids\":[5121]}"));
	CHECK(strstr(out, "\"pids\":[5122]}"));

	/* No --sched totals: no evidence.sched (the noisy-neighbour run above). */
	CHECK(!strstr(before_sched, "\"sched\""));

	/* DI8: --sched totals back the contention finding. */
	{
		struct diag_sched_totals s = {
			.cpu_time_ms = 490,
			.wall_ms = 10000,
			.voluntary = 198,
			.involuntary = 2,
			.migrations = 0,
		};

		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		diagnose_set_sched_totals(&s);
		add(100, 940, 855, 855, 855, 5121, "sh");
		CHECK(finish() == 1);
		CHECK(strstr(out, "\"culprit_ran_us\":85500.000,\"sched\":{"
				  "\"cpu_percent\":4.9,\"voluntary\":198,"
				  "\"involuntary\":2,\"migrations\":0},"
				  "\"breakdown_p99_us\":{"));
		CHECK(!strstr(out, "quota_pct"));

		/* No Sample yet (wall 0): cpu_percent unknown. */
		s.wall_ms = 0;
		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		diagnose_set_sched_totals(&s);
		add(100, 940, 855, 855, 855, 5121, "sh");
		CHECK(finish() == 1);
		CHECK(strstr(out, "\"sched\":{\"cpu_percent\":null,"));
	}

	/*
	 * DI2 (#50): two culprit groups, each with its own after. Without sh
	 * the slowest are yes's 800 us; without yes, sh's 1000 us stay.
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(60, 1000, 900, 900, 900, 5121, "sh");
	add(40, 800, 700, 700, 700, 5122, "yes");
	CHECK(finish() == 2);
	CHECK(strstr(out, "\"pids\":[5121]}"));
	CHECK(strstr(out, "\"before\":1000.000,\"after\":800.000"));
	CHECK(strstr(out, "\"before\":1000.000,\"after\":1000.000"));
	/* DI4 (#52): each finding's own share of the p99. */
	CHECK(strstr(out, "\"explained_pct\":20.0}"));
	CHECK(strstr(out, "\"explained_pct\":0.0}"));
	CHECK(strstr(out, "5121") < strstr(out, "\"after\":800.000"));
	CHECK(strstr(out, "5122") > strstr(out, "\"after\":800.000"));
	CHECK(diagnose_p99_without_group("sh") == 800);
	CHECK(diagnose_p99_without_group("yes") == 1000);
	CHECK(diagnose_p99_without_group("nobody") == 1000);

	/* Waits mostly unattributed and a cpu.max quota -> throttling. */
	{
		struct diag_sched_totals s = {
			.cpu_time_ms = 100,
			.wall_ms = 10000,
			.voluntary = 40,
			.involuntary = 0,
			.migrations = 0,
		};

		diagnose_start(4242);
		diagnose_set_system("/user.slice/run-1.scope", "1000 100000",
				    "0-7");
		diagnose_set_sched_totals(&s);
	}
	add(100, 120000, 119000, 20000, 10000, 777, "claude");
	CHECK(finish() == 1);
	CHECK(strstr(out, "\"sched\":{\"cpu_percent\":1.0,\"voluntary\":40,"
			  "\"involuntary\":0,\"migrations\":0,"
			  "\"quota_pct\":1.0}"));
	CHECK(strstr(out, "\"finding\":\"cpu_quota_throttling\""));
	CHECK(strstr(out, "\"culprit\":null"));
	CHECK(strstr(out, "\"cpu_max\":\"1000 100000\""));
	CHECK(strstr(out, "\"fix\":\"echo 'max 100000' > "
			  "/sys/fs/cgroup/user.slice/run-1.scope/cpu.max\""));
	/*
	 * DI2 (#50), DI9 (#57): each wait is >= (100000 - 1000) / 2, so the
	 * message was throttled: the whole 119000 us is the quota's, even
	 * the 20000 us culprits ran meanwhile (no contention finding).
	 */
	CHECK(strstr(out, "\"before\":120000.000,\"after\":1000.000"));
	CHECK(strstr(out, "\"explained_pct\":99.2}"));
	CHECK(strstr(out, "\"wait_share_pct\":100.0,\"sched\""));
	CHECK(!strstr(out, "cpu_contention"));

	/*
	 * DI9 (#57): quota and neighbour at once. Coverage 40 %, under
	 * DIAG_MIN_COVERAGE, but sh alone held 35 % of the wait: both causes,
	 * each with its share of the wait and its own after.
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice/run-1.scope", "1000 100000", "0-7");
	add(100, 1100, 1000, 400, 350, 5121, "sh");
	CHECK(finish() == 2);
	CHECK(strstr(out, "\"finding\":\"cpu_contention\""));
	CHECK(strstr(out, "\"finding\":\"cpu_quota_throttling\""));
	CHECK(strstr(out, "\"culprit_attributed_pct\":40.0,"
			  "\"wait_share_pct\":35.0,\"culprit_ran_us\""));
	CHECK(strstr(out, "\"culprit_attributed_pct\":40.0,"
			  "\"wait_share_pct\":60.0,\"breakdown_p99_us\""));
	CHECK(strstr(out, "\"before\":1100.000,\"after\":750.000"));
	CHECK(strstr(out, "\"before\":1100.000,\"after\":500.000"));
	CHECK(strstr(out, "\"fix\":\"taskset -a -cp 0-2,4-7 5121\""));
	CHECK(strstr(out, "\"fix\":\"echo 'max 100000' > "
			  "/sys/fs/cgroup/user.slice/run-1.scope/cpu.max\""));

	/* Same run without a quota: still no guess, no finding. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 1100, 1000, 400, 350, 5121, "sh");
	CHECK(finish() == 0);

	/*
	 * DI9 (#57), the recorded quota+neighbour run: the busy loop ran
	 * during every throttled period, so coverage is ~1.0, yet only the
	 * quota explains those waits. sh still made 30 short messages wait.
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice/run-1.scope", "1000 100000", "0-7");
	add(70, 99300, 99000, 99000, 98000, 5121, "sh");
	add(30, 900, 800, 800, 800, 5121, "sh");
	CHECK(finish() == 1);
	/* The quota: 6930000 us of 6954000 us. */
	CHECK(strstr(out, "\"finding\":\"cpu_quota_throttling\""));
	CHECK(strstr(out, "\"wait_share_pct\":99.7,\"breakdown_p99_us\""));
	CHECK(strstr(out, "\"before\":99300.000,\"after\":900.000"));
	/* sh's 30 x 800 us outside them is 0.3 %: no contention finding. */
	CHECK(!strstr(out, "cpu_contention"));

	/*
	 * A 50 % quota (throttled from 25000 us) and sh holding 40 % of the
	 * wait outside the throttled messages: two findings, at coverage 1.0.
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice/run-1.scope", "50000 100000", "0-7");
	add(50, 30100, 30000, 30000, 30000, 5121, "sh");
	add(50, 20100, 20000, 20000, 20000, 5121, "sh");
	CHECK(finish() == 2);
	CHECK(strstr(out, "\"finding\":\"cpu_contention\""));
	CHECK(strstr(out, "\"messages_affected\":50,"));
	CHECK(strstr(out, "\"wait_share_pct\":40.0,\"culprit_ran_us\":"
			  "1000000.000"));
	/* Moving sh leaves the throttled 30100 us messages: no gain. */
	CHECK(strstr(out, "\"before\":30100.000,\"after\":30100.000"));
	CHECK(strstr(out, "\"finding\":\"cpu_quota_throttling\""));
	CHECK(strstr(out, "\"wait_share_pct\":60.0,\"breakdown_p99_us\""));
	CHECK(strstr(out, "\"before\":30100.000,\"after\":20100.000"));
	CHECK(diagnose_p99_without_group("sh") == 30100);
	/* DI5 (#53): the quota buys 10000 us, sh nothing: quota first. */
	CHECK(strstr(out, "cpu_quota_throttling") <
	      strstr(out, "cpu_contention"));

	/* Same waits without any quota: nothing explains them -> no finding. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 120000, 119000, 20000, 10000, 777, "claude");
	CHECK(finish() == 0);

	/* DI11 (#59): one case per threshold of rules 1 and 2. */
	/* Fewer than 5 messages: too few to judge, however long the wait. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(4, 940, 855, 855, 855, 5121, "sh");
	CHECK(finish() == 0);

	/* Average wait under 20 us, even at 100 % of a short latency. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 15, 15, 15, 15, 5121, "sh");
	CHECK(finish() == 0);

	/* A group under 20 % of the wait is not named: only sh (85 %). */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(85, 940, 855, 855, 855, 5121, "sh");
	add(15, 940, 855, 855, 855, 5122, "yes");
	CHECK(finish() == 1);
	CHECK(strstr(out, "\"comm\":\"sh\""));
	CHECK(!strstr(out, "\"comm\":\"yes\""));

	/* Four groups of 25 % each: at most 3 findings. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(25, 940, 855, 855, 855, 701, "a");
	add(25, 940, 855, 855, 855, 702, "b");
	add(25, 940, 855, 855, 855, 703, "c");
	add(25, 940, 855, 855, 855, 704, "d");
	CHECK(finish() == 3);

	/* Waiting is a tiny part of a long latency (io-intensive baseline). */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 94000, 470, 470, 470, 99, "kworker");
	CHECK(finish() == 0);

	/* DI7: queued behind fsync, 1 per message (io-intensive, live). */
	{
		const struct diag_syscall_totals io[] = {
			{"write", 1, 10066, 0, {7808, 2258, 0, 0, 0}},
			{"recvfrom", 45, 10001, 0, {6396, 3605, 0, 0, 0}},
			{"fsync", 74, 10001, 0, {0, 0, 700, 9196, 105}},
			{"poll", 7, 10000, 0, {0, 0, 0, 0, 10000}},
		};
		const struct diag_sched_totals io_sched = {402.1, 15206.5,
							   20168, 15, 1};
		const struct diag_syscall_totals md[] = {
			{"recvfrom", 45, 101, 0, {100, 1, 0, 0, 0}},
			{"mmap", 9, 17, 0, {16, 1, 0, 0, 0}},
		};
		struct diag_msg m = {
			.latency_us = 186900,
			.queued_us = 186780,
			.wait_cpu_us = 0.1,
			.kernel_us = 5,
		};
		int i;

		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		CHECK(diagnose_set_syscall_totals(io, 4) == 0);
		diagnose_set_sched_totals(&io_sched);
		for (i = 0; i < 10000; i++)
			diagnose_add(&m);
		CHECK(finish() == 1);
		CHECK(strstr(
			out,
			"\"voluntary\":20168,\"involuntary\":15,"
			"\"migrations\":1,\"voluntary_per_message\":2.02}"));
		CHECK(strstr(out,
			     "\"finding\":\"slow_consumer\",\"target_pid\":"
			     "4242,\"cpu\":null,\"culprit\":null"));
		CHECK(strstr(out,
			     "\"syscall\":{\"name\":\"fsync\","
			     "\"per_message\":1.00,\"slow_calls\":10001}"));
		CHECK(strstr(out, "\"queued_share_pct\":99.9"));
		/* DI4 (#52): every finding has the keys; no "after" yet. */
		CHECK(strstr(out, ",\"breakdown_p99_us\":{"));
		CHECK(strstr(out, ",\"explained_pct\":null},\"fix\":"));
		CHECK(strstr(out, "\"slow_us_per_message_min\":1031.600"));
		CHECK(strstr(out,
			     "\"fix\":\"consumer spends ~1.0 ms per message "
			     "in fsync; batch or move it off the message "
			     "path\""));
		CHECK(!strstr(out, "taskset"));
		/* DI5 (#53): no "after" -> impact unknown, no invented gain. */
		CHECK(strstr(out,
			     "\"after\":null},\"impact\":{\"gain_us\":null,"
			     "\"gain_pct\":null,\"grade\":\"unknown\"},"
			     "\"confidence\":\"estimate\"}\n"));

		/* Same messages, no --per-syscall totals: no finding. */
		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		for (i = 0; i < 10000; i++)
			diagnose_add(&m);
		CHECK(finish() == 0);

		/* market-data: 97 % queued, but recvfrom is fast. */
		m.latency_us = 41.1;
		m.queued_us = 40.0;
		m.kernel_us = 1.1;
		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		CHECK(diagnose_set_syscall_totals(md, 2) == 0);
		for (i = 0; i < 100; i++)
			diagnose_add(&m);
		CHECK(finish() == 0);
		CHECK(out[0] == 0);

		/* fsync is slow but little is queued: not a slow consumer. */
		m.latency_us = 100;
		m.queued_us = 10;
		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		CHECK(diagnose_set_syscall_totals(io, 4) == 0);
		for (i = 0; i < 10000; i++)
			diagnose_add(&m);
		CHECK(finish() == 0);
	}

	/* DI10 (#58): the observer's cost in each finding, only when set. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 940, 855, 855, 855, 5121, "sh");
	CHECK(finish() == 1);
	CHECK(!strstr(out, "\"observer\""));
	diagnose_set_observer_cost(85000000, 100000); /* 850 ns per message */
	CHECK(finish() == 1);
	CHECK(strstr(out, ",\"observer\":{\"ns_per_message\":850.0,"
			  "\"share_of_latency_pct\":0.090}},\"fix\":"));
	diagnose_start(4242); /* clears it */
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 940, 855, 855, 855, 5121, "sh");
	CHECK(finish() == 1);
	CHECK(!strstr(out, "\"observer\""));

	/* ... and in a slow_consumer finding (DI7). */
	{
		const struct diag_syscall_totals fs[] = {
			{"fsync", 74, 100, 0, {0, 0, 0, 100, 0}},
		};
		struct diag_msg m = {.latency_us = 1000, .queued_us = 990};
		int i;

		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		CHECK(diagnose_set_syscall_totals(fs, 1) == 0);
		for (i = 0; i < 100; i++)
			diagnose_add(&m);
		diagnose_set_observer_cost(85000000, 100000);
		CHECK(finish() == 1);
		CHECK(strstr(out, "\"finding\":\"slow_consumer\""));
		CHECK(strstr(out, ",\"observer\":{\"ns_per_message\":850.0,"
				  "\"share_of_latency_pct\":0.085}},\"fix\":"));
	}

	/*
	 * DI5 (#53): three culprit groups, found in run-time order a (3520 us),
	 * c (2900), b (1700), print by gain at p99 (rank 98 of 100, 2000 us):
	 * without c 110 us (gain 1890, high), without b 1200 (800, medium),
	 * without a 2000 (0, low).
	 */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(88, 70, 40, 40, 40, 601, "a");
	add(10, 110, 90, 90, 90, 602, "b");
	add(1, 3000, 2900, 2900, 2900, 603, "c");
	add(1, 2000, 800, 800, 800, 602, "b");
	CHECK(finish() == 3);
	{
		const char *a = strstr(out, "\"comm\":\"a\"");
		const char *b = strstr(out, "\"comm\":\"b\"");
		const char *c = strstr(out, "\"comm\":\"c\"");

		CHECK(a && b && c && c < b && b < a);
		CHECK(out[0] == '{' && c == strstr(out, "\"comm\":"));
	}
	CHECK(strstr(out, "\"before\":2000.000,\"after\":110.000},\"impact\":"
			  "{\"gain_us\":1890.0,\"gain_pct\":94.5,"
			  "\"grade\":\"high\"}"));
	CHECK(strstr(out, "\"before\":2000.000,\"after\":1200.000},\"impact\":"
			  "{\"gain_us\":800.0,\"gain_pct\":40.0,"
			  "\"grade\":\"medium\"}"));
	CHECK(strstr(out, "\"before\":2000.000,\"after\":2000.000},\"impact\":"
			  "{\"gain_us\":0.0,\"gain_pct\":0.0,"
			  "\"grade\":\"low\"}"));

	/* A CPU finding and a slow_consumer: the unknown one comes last. */
	{
		const struct diag_syscall_totals fs[] = {
			{"fsync", 74, 100, 0, {0, 0, 0, 100, 0}},
		};
		struct diag_msg m = {
			.latency_us = 1000,
			.queued_us = 600,
			.wait_cpu_us = 300,
			.culprits_ran_us = 300,
			.culprit_ran_us = 300,
			.culprit_pid = 5121,
			.culprit_cpu = 3,
			.culprit_comm = "sh",
		};
		const char *cpu, *slow;
		int i;

		diagnose_start(4242);
		diagnose_set_system("/user.slice", "max 100000", "0-7");
		CHECK(diagnose_set_syscall_totals(fs, 1) == 0);
		for (i = 0; i < 100; i++)
			diagnose_add(&m);
		CHECK(finish() == 2);
		cpu = strstr(out, "\"finding\":\"cpu_contention\"");
		slow = strstr(out, "\"finding\":\"slow_consumer\"");
		CHECK(cpu && slow && cpu < slow);
		CHECK(strstr(out, "{\"gain_us\":300.0,\"gain_pct\":30.0,"
				  "\"grade\":\"medium\"}"));
		CHECK(strstr(out, "\"grade\":\"unknown\"},\"confidence\":"
				  "\"estimate\"}\n") > slow);
	}

	return TEST_RESULT("diagnose_test");
}
