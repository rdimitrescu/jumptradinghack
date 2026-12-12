#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "blame_api.h"
#include "observer.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_MS 1000

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static int parse_pid(const char *str, pid_t *pid)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*pid = (pid_t)val;
	return 0;
}

/*
 * Under sudo, run the workload as the invoking user rather than as root.
 * Returns 0 if there is nothing to drop or the drop succeeded.
 */
static int drop_privileges(void)
{
	const char *uid_str = getenv("SUDO_UID");
	const char *gid_str = getenv("SUDO_GID");
	pid_t uid, gid;

	if (getuid() != 0 || !uid_str || !gid_str)
		return 0;
	if (parse_pid(uid_str, &uid) || parse_pid(gid_str, &gid))
		return -1;
	if (setgroups(0, NULL) || setgid(gid) || setuid(uid))
		return -1;
	return 0;
}

/*
 * Fork the workload and leave it stopped before execvp(), so the BPF
 * programs can be attached before it makes its first syscall. The child
 * stops itself with SIGSTOP; the stop happens after the kill() syscall
 * returns, so no syscall is left half-observed. Its stdout goes to
 * /dev/null because the observer's stdout carries the JSON samples.
 */
static pid_t spawn_stopped(char **argv)
{
	int status, devnull;
	pid_t child;

	child = fork();
	if (child < 0) {
		perror("fork");
		return -1;
	}
	if (child == 0) {
		devnull = open("/dev/null", O_WRONLY);
		if (devnull < 0 || dup2(devnull, STDOUT_FILENO) < 0) {
			perror("redirect stdout");
			_exit(127);
		}
		close(devnull);
		if (drop_privileges()) {
			perror("drop privileges");
			_exit(127);
		}
		/* Set after setuid(), which clears it. */
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		raise(SIGSTOP);
		execvp(argv[0], argv);
		fprintf(stderr, "execvp %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}

	if (waitpid(child, &status, WUNTRACED) < 0 || !WIFSTOPPED(status)) {
		fprintf(stderr, "Workload did not stop before exec\n");
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		return -1;
	}
	return child;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s PID\n"
		"       %s -- COMMAND [ARGS...]\n"
		"The second form starts COMMAND and observes it from its first "
		"syscall.\n",
		prog, prog);
}

static void stats_add(struct syscall_stats *dst,
		      const struct syscall_stats *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->errors += src->errors;
	dst->unmatched_exits += src->unmatched_exits;
	dst->start_failures += src->start_failures;
}

static void stats_sub(struct syscall_stats *dst,
		      const struct syscall_stats *src)
{
	/* TODO 5: dst -= src, field by field (see stats_add()). */
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->errors -= src->errors;
	dst->unmatched_exits -= src->unmatched_exits;
	dst->start_failures -= src->start_failures;
}

static int read_totals(const struct bpf_map *map, struct syscall_stats *percpu,
		       int ncpus, struct syscall_stats *total)
{
	__u32 zero = 0;
	int cpu;
	int err;

	/*
	 * TODO 6: stats is a PERCPU_ARRAY. Read key 0 into percpu (one entry
	 * per CPU) with bpf_map__lookup_elem() and sum all entries into total.
	 */
	err = bpf_map__lookup_elem(map, &zero, sizeof(zero), percpu,
				   ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	memset(total, 0, sizeof(*total));
	for (cpu = 0; cpu < ncpus; cpu++)
		stats_add(total, &percpu[cpu]);
	return 0;
}

static void print_sample(pid_t pid, const struct syscall_stats *s)
{
	unsigned long long calls = 0;
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		calls += s->duration_hist[b];

	printf("{\"timestamp\":%lld,\"pid\":%d", (long long)time(NULL), pid);
	printf(",\"syscall_count\":%llu", calls);
	printf(",\"syscall_errors\":%llu", (unsigned long long)s->errors);
	printf(",\"unmatched_exits\":%llu",
	       (unsigned long long)s->unmatched_exits);
	printf(",\"start_failures\":%llu",
	       (unsigned long long)s->start_failures);
	printf(",\"syscall_duration_histogram\":[");
	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		printf("%s%llu", b ? "," : "",
		       (unsigned long long)s->duration_hist[b]);
	printf("]");
	blame_print_keys(); /* A1 keys, appended after the required ones */
	printf("}\n");
	fflush(stdout);
}

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/*
 * Waits one Interval, printing message events as they arrive.
 * Returns 1 if the Target exited, 0 at the end of the Interval, -errno on error.
 */
static int wait_target_exit(int pidfd)
{
	long long deadline = now_ms() + SAMPLE_INTERVAL_MS;
	struct pollfd pfd[2] = {
		{.fd = pidfd, .events = POLLIN},
		{.fd = blame_fd(), .events = POLLIN},
	};
	int nfds = pfd[1].fd >= 0 ? 2 : 1;
	long long left;
	int n;

	while ((left = deadline - now_ms()) > 0) {
		n = poll(pfd, nfds, (int)left);
		if (n < 0)
			return errno == EINTR ? 0 : -errno;
		if (nfds == 2 && (pfd[1].revents & POLLIN))
			blame_consume();
		if (pfd[0].revents & POLLIN) {
			blame_consume();
			return 1;
		}
	}
	return 0;
}

static int emit_sample(const struct bpf_map *map, struct syscall_stats *percpu,
		       int ncpus, struct syscall_stats *prev, pid_t pid)
{
	struct syscall_stats cur, delta;
	int err;

	err = read_totals(map, percpu, ncpus, &cur);
	if (err) {
		fprintf(stderr, "Failed to read stats: %s\n", strerror(-err));
		return err;
	}
	delta = cur;
	stats_sub(&delta, prev);
	*prev = cur;
	print_sample(pid, &delta);
	return 0;
}

int main(int argc, char **argv)
{
	struct syscall_stats prev = {0};
	struct syscall_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	pid_t child = -1;
	int pidfd = -1;
	int ret = 1;
	int ncpus;
	pid_t pid;
	int err;

	if (argc >= 3 && !strcmp(argv[1], "--")) {
		child = spawn_stopped(&argv[2]);
		if (child < 0)
			return 1;
		pid = child;
	} else if (argc != 2 || parse_pid(argv[1], &pid)) {
		usage(argv[0]);
		return 1;
	}

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0) {
		fprintf(stderr, "Cannot determine CPU count: %s\n",
			strerror(-ncpus));
		goto out;
	}

	pidfd = syscall(SYS_pidfd_open, pid, 0);
	if (pidfd < 0) {
		fprintf(stderr, "Cannot watch PID %d: %s\n", pid,
			strerror(errno));
		goto out;
	}

	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu) {
		perror("calloc");
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		goto out;
	}
	skel->rodata->target_tgid = pid;

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to load/attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	if (blame_open(pid))
		fprintf(stderr, "Per-message latency (A1) unavailable; "
				"continuing with syscall stats only\n");
	fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);
	if (child > 0 && kill(child, SIGCONT)) {
		perror("resume workload");
		goto out;
	}

	while (!stopping) {
		err = wait_target_exit(pidfd);
		if (err < 0) {
			fprintf(stderr, "Failed to wait for PID %d: %s\n", pid,
				strerror(-err));
			goto out;
		}
		if (stopping)
			break; /* don't emit a partial interval */

		if (emit_sample(skel->maps.stats, percpu, ncpus, &prev, pid))
			goto out;
		if (err) {
			fprintf(stderr, "PID %d exited.\n", pid);
			break;
		}
	}
	ret = 0;

out:
	if (child > 0) {
		/* Never leave a stopped or orphaned workload behind. */
		if (ret)
			kill(child, SIGKILL);
		else if (stopping)
			kill(child, SIGTERM);
		waitpid(child, NULL, 0);
	}
	blame_close();
	observer_bpf__destroy(skel);
	free(percpu);
	if (pidfd >= 0)
		close(pidfd);
	return ret;
}
