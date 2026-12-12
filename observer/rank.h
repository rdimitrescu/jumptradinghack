/*
 * B (#10): fix ranking by counterfactual p99. User space only, no BPF.
 *
 * Fed one record per message (its latency and its A3 culprit), it answers
 * "what would p99 be if this culprit were gone?": for each culprit, every
 * message it delayed loses that culprit's run time inside the message's
 * wait_cpu, and p99 is recomputed. It is an estimate: it assumes nothing else
 * would take the freed CPU time and that the message's other delays stay.
 *
 * Culprits are grouped by comm (DI1, #49): "stress-ng --cpu 2" is two
 * processes with one name, and the fix moves both, so the estimate removes
 * both. Different comms are never merged.
 */
#ifndef OBSERVER_RANK_H
#define OBSERVER_RANK_H

#include <stdint.h>
#include <stdio.h>

#define RANK_COMM_LEN 16
#define RANK_MAX_PIDS 16 /* pids listed per culprit group; more are not named */

/* Adds one message. culprit_ran_ns == 0: no culprit (comm/pid/cpu ignored). */
void rank_add(uint64_t latency_ns, const char *comm, uint32_t pid, uint32_t cpu,
	      uint64_t culprit_ran_ns);

/* Messages added since the last rank_reset(). */
size_t rank_messages(void);

/*
 * Prints one line:
 * {"event":"fix_ranking","scope":"<scope>","confidence":"estimate",
 *  "messages":N,"p99_us":X,"fixes":[{"fix":"isolate CPU 3 from sh (pid N)",
 *  "culprit":{...,"pids":[N]},"p99_after_us":Y,"gain_us":Z,"gain_pct":P},...]}
 * A group of several pids reads "isolate CPU 3 from sh (pids N, M)".
 * Fixes are sorted by p99_after_us, best first. Prints nothing with no messages.
 * Then forgets the messages (rank_reset()).
 */
void rank_print(FILE *f, const char *scope);

/*
 * For D (#12): the best fix's p99_after_us from the last rank_print() (the p99
 * itself when there was no culprit), or -1 before any rank_print().
 */
double rank_best_p99_after_us(void);

/* Forgets all messages (e.g. to rank one Interval). */
void rank_reset(void);

#endif /* OBSERVER_RANK_H */
