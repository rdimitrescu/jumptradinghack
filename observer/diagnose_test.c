/* D (#12): the finding classifier, without BPF or root. */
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
	CHECK(strstr(out, "\"before\":940.000,\"after\":null"));
	CHECK(strstr(out, "\"confidence\":\"estimate\"}\n"));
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
		CHECK(strcmp(out, before) == 0);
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
				  "\"involuntary\":2,\"migrations\":0}},"
				  "\"fix\":"));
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

	/* Same waits without any quota: nothing explains them -> no finding. */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 120000, 119000, 20000, 10000, 777, "claude");
	CHECK(finish() == 0);

	/* Waiting is a tiny part of a long latency (io-intensive baseline). */
	diagnose_start(4242);
	diagnose_set_system("/user.slice", "max 100000", "0-7");
	add(100, 94000, 470, 470, 470, 99, "kworker");
	CHECK(finish() == 0);

	return TEST_RESULT("diagnose_test");
}
