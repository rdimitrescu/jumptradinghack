/*
 * Minimal test helpers for the observer unit tests. Not assert(): it is
 * compiled out under NDEBUG (bazel -c opt), and these checks must always run.
 */
#ifndef OBSERVER_TEST_CHECK_H
#define OBSERVER_TEST_CHECK_H

#include <stdio.h>

static int test_failures;

#define CHECK(cond)                                                            \
	do {                                                                   \
		if (!(cond)) {                                                 \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
				__LINE__, #cond);                              \
			test_failures++;                                       \
		}                                                              \
	} while (0)

#define CHECK_EQ_U64(got, want)                                           \
	do {                                                              \
		unsigned long long g_ = (got), w_ = (want);               \
		if (g_ != w_) {                                           \
			fprintf(stderr, "%s:%d: %s == %llu, want %llu\n", \
				__FILE__, __LINE__, #got, g_, w_);        \
			test_failures++;                                  \
		}                                                         \
	} while (0)

#define TEST_RESULT(name)                                             \
	(test_failures                                                \
		 ? (fprintf(stderr, "%s: %d check(s) failed\n", name, \
			    test_failures),                           \
		    1)                                                \
		 : (fprintf(stderr, "%s: all checks passed\n", name), 0))

#endif /* OBSERVER_TEST_CHECK_H */
