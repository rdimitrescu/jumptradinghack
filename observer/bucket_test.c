/*
 * Histogram bucket edges: duration_bucket() from bucket.h, the same code
 * observer.bpf.c compiles. Each edge is checked on both sides.
 */
#include <stdint.h>
#include <linux/types.h>

#include "bucket.h"
#include "observer.h"
#include "test_check.h"

int main(void)
{
	static const struct {
		__u64 ns;
		__u32 bucket;
	} cases[] = {
		{0, 0},	       {1, 0},		{9999, 0}, /* < 10us */
		{10000, 1},    {99999, 1},		   /* < 100us */
		{100000, 2},   {999999, 2},		   /* < 1ms */
		{1000000, 3},  {9999999, 3},		   /* < 10ms */
		{10000000, 4}, {1000000000, 4}, {UINT64_MAX, 4},
	};
	unsigned i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		__u32 got = duration_bucket(cases[i].ns);

		if (got != cases[i].bucket) {
			fprintf(stderr,
				"duration_bucket(%llu) == %u, want %u\n",
				(unsigned long long)cases[i].ns, got,
				cases[i].bucket);
			test_failures++;
		}
		/* Every bucket index must fit the histogram array. */
		CHECK(got < SYSCALL_HIST_BUCKETS);
	}
	return TEST_RESULT("bucket_test");
}
