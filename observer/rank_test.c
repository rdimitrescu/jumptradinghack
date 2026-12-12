/* B (#10): counterfactual p99 ranking (rank.c), checked on hand-made messages. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rank.h"
#include "test_check.h"

static char *print_rank(void)
{
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);

	rank_print(f, "run");
	fclose(f);
	return buf;
}

/* 98 fast messages, 2 slow ones delayed by a busy loop, 1 tiny other culprit. */
static void test_neighbour_ranks_first(void)
{
	char *out;
	int i;

	for (i = 0; i < 97; i++)
		rank_add(10000, "", 0, 0, 0);
	rank_add(12000, "kworker/3:1", 99, 3, 2000);
	rank_add(1000000, "sh", 4242, 3, 900000);
	rank_add(1000000, "sh", 4242, 3, 900000);
	CHECK_EQ_U64(rank_messages(), 100);

	out = print_rank();
	CHECK(strstr(out, "\"event\":\"fix_ranking\"") != NULL);
	CHECK(strstr(out, "\"confidence\":\"estimate\"") != NULL);
	CHECK(strstr(out, "\"messages\":100,\"p99_us\":1000.000") != NULL);
	/* sh first: p99 falls from 1000 µs to 100 µs (90 %). */
	CHECK(strstr(out, "\"fixes\":[{\"fix\":\"isolate CPU 3 from sh (pid "
			  "4242)\"") != NULL);
	CHECK(strstr(out, "\"p99_after_us\":100.000,\"gain_us\":900.000,"
			  "\"gain_pct\":90.0}") != NULL);
	/* kworker second: removing it leaves p99 unchanged. */
	CHECK(strstr(out, "\"p99_after_us\":1000.000,\"gain_us\":0.000,"
			  "\"gain_pct\":0.0}]}\n") != NULL);
	CHECK(rank_best_p99_after_us() == 100.0);
	CHECK_EQ_U64(rank_messages(), 0); /* printed, then reset */
	free(out);
}

static void test_no_culprit_and_empty(void)
{
	char *out;

	out = print_rank();
	CHECK(out && !*out); /* nothing to rank: no line */
	free(out);

	rank_add(5000, "", 0, 0, 0);
	out = print_rank();
	CHECK(strstr(out, "\"p99_us\":5.000,\"fixes\":[]}") != NULL);
	CHECK(rank_best_p99_after_us() == 5.0);
	free(out);
}

/* A culprit's run time is clamped to the message latency; comms are escaped. */
static void test_clamp_and_escape(void)
{
	char *out;

	rank_add(1000, "a\"b", 1, 0, 5000);
	out = print_rank();
	CHECK(strstr(out, "from a\\\"b (pid 1)") != NULL);
	CHECK(strstr(out, "\"p99_after_us\":0.000") != NULL);
	free(out);
}

/*
 * DI1 (#49): two pids with one comm are one culprit, and its gain is removing
 * both. 96 fast messages, 2 slow behind pid 5121 and 2 behind pid 5122: p99 is
 * the 99th of 100 (index 98), so removing one pid alone would not move it.
 */
static void test_same_comm_is_one_group(void)
{
	char *out;
	int i;

	for (i = 0; i < 96; i++)
		rank_add(10000, "", 0, 0, 0);
	rank_add(1000000, "stress-ng-cpu", 5121, 3, 900000);
	rank_add(1000000, "stress-ng-cpu", 5121, 3, 900000);
	rank_add(1000000, "stress-ng-cpu", 5122, 3, 900000);
	rank_add(1000000, "stress-ng-cpu", 5122, 3, 900000);

	out = print_rank();
	CHECK(strstr(out, "\"fixes\":[{\"fix\":\"isolate CPU 3 from "
			  "stress-ng-cpu (pids 5121, 5122)\"") != NULL);
	CHECK(strstr(out, "\"culprit\":{\"comm\":\"stress-ng-cpu\",\"pid\":"
			  "5121,\"cpu\":3,\"ran_us\":3600.000,\"messages\":4,"
			  "\"pids\":[5121,5122]}") != NULL);
	/* Both gone: p99 falls from 1000 µs to 100 µs, one fix only. */
	CHECK(strstr(out, "\"p99_after_us\":100.000,\"gain_us\":900.000,"
			  "\"gain_pct\":90.0}]}\n") != NULL);
	CHECK(rank_best_p99_after_us() == 100.0);
	free(out);
}

/* Different comms are never merged, even on the same CPU. */
static void test_different_comms_stay_apart(void)
{
	char *out;
	int i;

	for (i = 0; i < 96; i++)
		rank_add(10000, "", 0, 0, 0);
	rank_add(1000000, "sh", 7, 3, 900000);
	rank_add(1000000, "sh", 7, 3, 900000);
	rank_add(1000000, "yes", 8, 3, 900000);
	rank_add(1000000, "yes", 8, 3, 900000);

	out = print_rank();
	CHECK(strstr(out, "from sh (pid 7)") != NULL);
	CHECK(strstr(out, "from yes (pid 8)") != NULL);
	CHECK(strstr(out, "\"pids\":[7]") != NULL);
	/* Either alone leaves two slow messages: p99 unchanged. */
	CHECK(strstr(out, "\"p99_after_us\":100.000") == NULL);
	CHECK(rank_best_p99_after_us() == 1000.0);
	free(out);
}

int main(void)
{
	test_neighbour_ranks_first();
	test_no_culprit_and_empty();
	test_clamp_and_escape();
	test_same_comm_is_one_group();
	test_different_comms_stay_apart();
	return TEST_RESULT("rank_test");
}
