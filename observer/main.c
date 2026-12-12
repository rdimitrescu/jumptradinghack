#define _GNU_SOURCE /* pipe2 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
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
#include "cli.h"
#include "cost.h"
#include "diagnose.h"
#include "observer.h"
#include "observer.skel.h"
#include "persys_api.h"
#include "sched_api.h"
#include "stats.h"

static volatile sig_atomic_t stopping;
static struct cli_opts opts;
static bool blame_on; /* message features loaded (A1/A2) */

static int libbpf_print(enum libbpf_print_level level, const char *fmt,
			va_list args)
{
	if (level == LIBBPF_DEBUG && opts.verbosity < 1)
		return 0;
	if (level == LIBBPF_INFO && opts.verbosity < 0)
		return 0;
	return vfprintf(stderr, fmt, args);
}

#define info(...)                                     \
	do {                                          \
		if (opts.verbosity >= 0)              \
			fprintf(stderr, __VA_ARGS__); \
	} while (0)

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

/*
 * --tui: tools/tui.py, found via $UBLAME_TUI or by walking up from the
 * current directory (run.sh and the scenarios run from a workload directory).
 */
static int find_tui(char *path, size_t len)
{
	const char *env = getenv("UBLAME_TUI");
	char dir[PATH_MAX];
	char *slash;

	if (env && !access(env, R_OK)) {
		snprintf(path, len, "%s", env);
		return 0;
	}
	if (!getcwd(dir, sizeof(dir)))
		return -1;
	for (;;) {
		snprintf(path, len, "%s/tools/tui.py", dir);
		if (!access(path, R_OK))
			return 0;
		slash = strrchr(dir, '/');
		if (!slash || slash == dir)
			return -1;
		*slash = '\0';
	}
}

/*
 * Starts the TUI as the invoking user, reading our stdout through a pipe.
 * Returns its PID, or -1.
 */
static pid_t start_tui(void)
{
	char path[PATH_MAX];
	int fds[2];
	pid_t pid;

	if (find_tui(path, sizeof(path))) {
		fprintf(stderr, "--tui: tools/tui.py not found (run from the "
				"repository or set UBLAME_TUI)\n");
		return -1;
	}
	if (pipe2(fds, O_CLOEXEC)) {
		perror("pipe");
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		perror("fork");
		return -1;
	}
	if (pid == 0) {
		if (dup2(fds[0], STDIN_FILENO) < 0 || drop_privileges())
			_exit(127);
		execlp("python3", "python3", path, (char *)NULL);
		perror("python3");
		_exit(127);
	}
	close(fds[0]);
	if (dup2(fds[1], STDOUT_FILENO) < 0) {
		perror("dup2");
		return -1;
	}
	close(fds[1]);
	return pid;
}

static int read_totals(const struct bpf_map *map, struct syscall_stats *percpu,
		       int ncpus, struct syscall_stats *total)
{
	__u32 zero = 0;
	int err;

	/*
	 * TODO 6: stats is a PERCPU_ARRAY. Read key 0 into percpu (one entry
	 * per CPU) with bpf_map__lookup_elem() and sum all entries into total.
	 */
	err = bpf_map__lookup_elem(map, &zero, sizeof(zero), percpu,
				   ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	stats_sum(total, percpu, ncpus);
	return 0;
}

static void print_sample(pid_t pid, const struct syscall_stats *s)
{
	unsigned long long syscalls = 0;
	int b;

	/* Print pending message events first: never inside the Sample line. */
	if (blame_on)
		blame_consume();
	stats_print_json_keys(stdout, (long long)time(NULL), pid, s);
	if (blame_on)
		blame_print_keys(); /* A1/A2 keys, after the required ones */
	if (opts.cost) {
		for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			syscalls += s->duration_hist[b];
		cost_print_keys(syscalls, blame_last_messages()); /* C keys */
	}
	if (opts.sched)
		sched_print_keys(); /* I05/I06 keys */
	if (opts.per_syscall)
		persys_print_keys(); /* I01 keys */
	printf("}\n");
	/*
	 * The reader went away (e.g. q in the TUI, or `| head`): stop like
	 * on Ctrl-C, so the launched workload is terminated and reaped.
	 */
	if (fflush(stdout) || ferror(stdout))
		stopping = 1;
}

/*
 * DI6 (#54): hand D the run totals of --sched and --per-syscall (since
 * attach up to the last Sample) before diagnose_finish(). Storage only.
 */
_Static_assert(DIAG_HIST_BUCKETS == PERSYS_HIST_BUCKETS,
	       "D and I01 share the histogram edges");

static void give_d_run_totals(void)
{
	static struct persys_total pt[PERSYS_MAX_NR];
	static struct diag_syscall_totals dt[PERSYS_MAX_NR];
	struct diag_sched_totals ds;
	struct sched_totals st;
	int i, n;

	if (opts.sched && !sched_run_totals(&st)) {
		ds.cpu_time_ms = st.cpu_ns / 1e6;
		ds.wall_ms = st.wall_ns / 1e6;
		ds.voluntary = st.voluntary;
		ds.involuntary = st.involuntary;
		ds.migrations = st.migrations;
		diagnose_set_sched_totals(&ds);
	}
	n = opts.per_syscall ? persys_run_totals(pt, PERSYS_MAX_NR) : -1;
	for (i = 0; i < n; i++) {
		dt[i].name = pt[i].name;
		dt[i].nr = pt[i].nr;
		dt[i].count = pt[i].stats.count;
		dt[i].errors = pt[i].stats.errors;
		memcpy(dt[i].hist, pt[i].stats.hist, sizeof(dt[i].hist));
	}
	if (n > 0 && diagnose_set_syscall_totals(dt, (size_t)n))
		fprintf(stderr, "--diagnose: no memory for syscall totals\n");
}

/* DI10 (#58): C's run totals, for evidence.observer. */
static void give_d_cost(void)
{
	unsigned long long ns, messages;

	if (opts.cost && !cost_run_totals(&ns, &messages))
		diagnose_set_observer_cost(ns, messages);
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
	long long deadline = now_ms() + opts.interval_ms;
	struct pollfd pfd[2] = {
		{.fd = pidfd, .events = POLLIN},
		{.fd = blame_fd(), .events = POLLIN},
	};
	int nfds = blame_on && pfd[1].fd >= 0 ? 2 : 1;
	long long left;
	int n;

	while ((left = deadline - now_ms()) > 0) {
		n = poll(pfd, nfds, (int)left);
		if (n < 0)
			return errno == EINTR ? 0 : -errno;
		if (nfds == 2 && (pfd[1].revents & POLLIN))
			blame_consume();
		if (pfd[0].revents & POLLIN) {
			if (blame_on)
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

	long long stop_at = 0;
	pid_t tui = -1;

	switch (cli_parse(argc, argv, &opts, stderr)) {
	case CLI_HELP:
		cli_usage(stdout, argv[0]);
		return 0;
	case CLI_ERROR:
		return 2;
	case CLI_OK:
		break;
	}
	libbpf_set_print(libbpf_print);
	if (opts.tui) {
		opts.verbosity = -1; /* the TUI owns the terminal */
		tui = start_tui();
		if (tui < 0)
			return 1;
	}
	if (opts.outfile && !freopen(opts.outfile, "w", stdout)) {
		fprintf(stderr, "Cannot open %s: %s\n", opts.outfile,
			strerror(errno));
		return 1;
	}

	if (opts.cmd) {
		child = spawn_stopped(opts.cmd);
		if (child < 0)
			return 1;
		pid = child;
	} else {
		pid = opts.pid;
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
	/* A closed stdout is handled in print_sample(), not by dying. */
	signal(SIGPIPE, SIG_IGN);
	if (opts.latency) {
		struct blame_cfg bc = {
			.breakdown = opts.breakdown,
			.culprit = opts.culprit,
			.rank = opts.rank,
			.diagnose = opts.diagnose,
			.slower_than_us = opts.slower_than_us,
		};

		memcpy(bc.symbol, opts.symbol, sizeof(bc.symbol));
		if (opts.diagnose)
			diagnose_start(pid); /* D (#12) */
		blame_configure(&bc);
		blame_on = !blame_open(pid);
		if (!blame_on)
			fprintf(stderr, "Per-message latency unavailable; "
					"continuing with syscall stats only\n");
	}
	/* I05/I06 (#21, #22): CPU time, switches, migrations, behind --sched. */
	if (opts.sched && sched_open(pid)) {
		fprintf(stderr, "Scheduler stats unavailable; continuing "
				"without --sched\n");
		opts.sched = false;
	}
	/* I01 (#17): per-syscall breakdown, behind --per-syscall. */
	if (opts.per_syscall && persys_open(pid)) {
		fprintf(stderr, "Per-syscall stats unavailable; continuing "
				"without --per-syscall\n");
		opts.per_syscall = false;
	}
	/* C (#11): the observer's own cost, behind --cost. */
	if (opts.cost) {
		if (cost_open())
			fprintf(stderr, "BPF run-time stats unavailable; "
					"continuing without --cost\n");
		cost_add_object(skel->obj);
		cost_add_object(blame_object());
		cost_add_object(sched_object());
		cost_add_object(persys_object());
	}
	/* run.sh waits for this line, so it is printed even with -q. */
	if (!opts.tui)
		fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);
	if (opts.duration_ms)
		stop_at = now_ms() + opts.duration_ms;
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
		if (stop_at && now_ms() >= stop_at)
			stopping = 1; /* emit this Sample, then stop */

		if (emit_sample(skel->maps.stats, percpu, ncpus, &prev, pid))
			goto out;
		if (err) {
			info("PID %d exited.\n", pid);
			break;
		}
		if (stopping)
			break;
	}
	if (blame_on)
		blame_print_rank(); /* B (#10): end of run, after the last Sample */
	if (blame_on && opts.diagnose) {
		give_d_run_totals();	 /* DI6 (#54) */
		give_d_cost();		 /* DI10 (#58) */
		diagnose_finish(stdout); /* D (#12): after B's ranking */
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
	cost_close();
	blame_close();
	sched_close();
	persys_close();
	if (tui > 0) {
		/* EOF tells the TUI the run is over; it stays up until Ctrl-C. */
		fclose(stdout);
		while (waitpid(tui, NULL, 0) < 0 && errno == EINTR)
			;
	}
	observer_bpf__destroy(skel);
	free(percpu);
	if (pidfd >= 0)
		close(pidfd);
	return ret;
}
