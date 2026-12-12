/*
 * Syscall duration histogram bucket edges, shared by observer.bpf.c and the
 * unit tests (bucket_test.c) so both use exactly the same thresholds.
 * Include after the __u32/__u64 types are defined (vmlinux.h in BPF code,
 * <linux/types.h> in user space).
 */
#ifndef OBSERVER_BUCKET_H
#define OBSERVER_BUCKET_H

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

#ifndef __always_inline
#define __always_inline inline __attribute__((always_inline))
#endif

/* Map ns to a bucket: <10us, <100us, <1ms, <10ms, >=10ms. */
static __always_inline __u32 duration_bucket(__u64 ns)
{
	if (ns < 10 * NSEC_PER_USEC)
		return 0;
	if (ns < 100 * NSEC_PER_USEC)
		return 1;
	if (ns < NSEC_PER_MSEC)
		return 2;
	if (ns < 10 * NSEC_PER_MSEC)
		return 3;
	return 4;
}

#endif /* OBSERVER_BUCKET_H */
