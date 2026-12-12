/*
 * User-side helpers from stats.c: interval delta (stats_sub), per-CPU
 * aggregation (stats_add, stats_sum) and the JSON sample line
 * (stats_print_json_keys), checked byte for byte.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stats.h"
#include "test_check.h"

static struct syscall_stats make(__u64 h0, __u64 h1, __u64 h2, __u64 h3,
				 __u64 h4, __u64 errors, __u64 unmatched,
				 __u64 start_failures)
{
	struct syscall_stats s = {
		.duration_hist = {h0, h1, h2, h3, h4},
		.errors = errors,
		.unmatched_exits = unmatched,
		.start_failures = start_failures,
	};
	return s;
}

static void check_equal(const struct syscall_stats *got,
			const struct syscall_stats *want)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		CHECK_EQ_U64(got->duration_hist[b], want->duration_hist[b]);
	CHECK_EQ_U64(got->errors, want->errors);
	CHECK_EQ_U64(got->unmatched_exits, want->unmatched_exits);
	CHECK_EQ_U64(got->start_failures, want->start_failures);
}

static void test_add(void)
{
	struct syscall_stats dst = make(1, 2, 3, 4, 5, 6, 7, 8);
	struct syscall_stats src = make(10, 20, 30, 40, 50, 60, 70, 80);
	struct syscall_stats want = make(11, 22, 33, 44, 55, 66, 77, 88);

	stats_add(&dst, &src);
	check_equal(&dst, &want);
}

static void test_sub_interval_delta(void)
{
	/* cumulative totals at t1 and t0: the delta is cur - prev per field */
	struct syscall_stats cur = make(100, 50, 20, 7, 3, 9, 2, 1);
	struct syscall_stats prev = make(60, 45, 20, 5, 0, 4, 2, 0);
	struct syscall_stats want = make(40, 5, 0, 2, 3, 5, 0, 1);
	struct syscall_stats delta = cur;

	stats_sub(&delta, &prev);
	check_equal(&delta, &want);
	/* prev must be untouched */
	struct syscall_stats prev_copy = make(60, 45, 20, 5, 0, 4, 2, 0);
	check_equal(&prev, &prev_copy);
}

static void test_sub_from_zero_prev(void)
{
	/* first sample: prev is all zeros, delta == cur */
	struct syscall_stats cur = make(1, 2, 3, 4, 5, 6, 7, 8);
	struct syscall_stats zero = {0};
	struct syscall_stats delta = cur;

	stats_sub(&delta, &zero);
	check_equal(&delta, &cur);
}

static void test_add_sub_roundtrip(void)
{
	struct syscall_stats a = make(5, 4, 3, 2, 1, 9, 8, 7);
	struct syscall_stats b = make(1u << 31, 3, 0, 11, 1, 2, 3, 4);
	struct syscall_stats x = a;

	stats_add(&x, &b);
	stats_sub(&x, &b);
	check_equal(&x, &a);
}

static void test_sum_percpu(void)
{
	struct syscall_stats percpu[3] = {
		make(1, 2, 3, 4, 5, 6, 7, 8),
		make(10, 20, 30, 40, 50, 60, 70, 80),
		make(100, 200, 300, 400, 500, 600, 700, 800),
	};
	struct syscall_stats want =
		make(111, 222, 333, 444, 555, 666, 777, 888);
	struct syscall_stats total;

	/* total starts dirty: stats_sum must reset it */
	memset(&total, 0xab, sizeof(total));
	stats_sum(&total, percpu, 3);
	check_equal(&total, &want);
}

static void test_sum_one_cpu_and_none(void)
{
	struct syscall_stats one = make(1, 2, 3, 4, 5, 6, 7, 8);
	struct syscall_stats zero = {0};
	struct syscall_stats total;

	memset(&total, 0xff, sizeof(total));
	stats_sum(&total, &one, 1);
	check_equal(&total, &one);

	memset(&total, 0xff, sizeof(total));
	stats_sum(&total, &one, 0);
	check_equal(&total, &zero);
}

static char *format(long long ts, pid_t pid, const struct syscall_stats *s)
{
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);

	if (!f) {
		perror("open_memstream");
		exit(2);
	}
	stats_print_json_keys(f, ts, pid, s);
	fputs("}\n", f); /* what main.c does when there are no optional keys */
	fclose(f);
	return buf;
}

static void check_json(long long ts, pid_t pid, const struct syscall_stats *s,
		       const char *want)
{
	char *got = format(ts, pid, s);

	if (strcmp(got, want)) {
		fprintf(stderr, "JSON mismatch\n got: %s\nwant: %s\n", got,
			want);
		test_failures++;
	}
	free(got);
}

static void test_json_line(void)
{
	struct syscall_stats s = make(40, 5, 0, 2, 3, 5, 1, 7);

	/* syscall_count is the sum of the histogram buckets */
	check_json(1765530000, 4242, &s,
		   "{\"timestamp\":1765530000,\"pid\":4242,"
		   "\"syscall_count\":50,\"syscall_errors\":5,"
		   "\"unmatched_exits\":1,\"start_failures\":7,"
		   "\"syscall_duration_histogram\":[40,5,0,2,3]}\n");
}

static void test_json_zero(void)
{
	struct syscall_stats s = {0};

	check_json(0, 1, &s,
		   "{\"timestamp\":0,\"pid\":1,\"syscall_count\":0,"
		   "\"syscall_errors\":0,\"unmatched_exits\":0,"
		   "\"start_failures\":0,"
		   "\"syscall_duration_histogram\":[0,0,0,0,0]}\n");
}

static void test_json_large_values(void)
{
	/* full 64-bit counters print unsigned, without truncation */
	struct syscall_stats s =
		make(18446744073709551615ULL, 0, 0, 0, 0,
		     18446744073709551615ULL, 4294967296ULL, 0);

	check_json(1765530000, 2147483647, &s,
		   "{\"timestamp\":1765530000,\"pid\":2147483647,"
		   "\"syscall_count\":18446744073709551615,"
		   "\"syscall_errors\":18446744073709551615,"
		   "\"unmatched_exits\":4294967296,\"start_failures\":0,"
		   "\"syscall_duration_histogram\":"
		   "[18446744073709551615,0,0,0,0]}\n");
}

int main(void)
{
	test_add();
	test_sub_interval_delta();
	test_sub_from_zero_prev();
	test_add_sub_roundtrip();
	test_sum_percpu();
	test_sum_one_cpu_and_none();
	test_json_line();
	test_json_zero();
	test_json_large_values();
	return TEST_RESULT("stats_test");
}
