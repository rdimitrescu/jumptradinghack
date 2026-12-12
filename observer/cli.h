/* µblame command line (#47): one grep-like command, every feature behind a flag. */
#ifndef OBSERVER_CLI_H
#define OBSERVER_CLI_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

struct cli_opts {
	/* TARGET: exactly one of pid / cmd */
	pid_t pid;
	char **cmd; /* argv of the command to launch, NULL-terminated */

	/* FEATURES (syscall Samples are always printed) */
	bool latency;	  /* A1: per-message latency events */
	bool breakdown;	  /* A2: queued / wait_cpu / kernel (implies latency) */
	bool culprit;	  /* A3: who held the CPU (implies breakdown) */
	bool cost;	  /* C: the observer's own cost */
	bool diagnose;	  /* D: structured findings */
	bool rank;	  /* B: fix ranking */
	bool sched;	  /* I05/I06: CPU time, context switches, migrations */
	bool per_syscall; /* I01: count/errors/histogram per syscall */

	/* FILTERS: only drop message event lines; Samples always print */
	double slower_than_us; /* 0 = no filter */
	char symbol[8];	       /* "" = no filter */

	/* OUTPUT */
	long interval_ms;    /* Sample period, default 1000 */
	long duration_ms;    /* 0 = until the Target exits or Ctrl-C */
	const char *outfile; /* NULL = stdout */
	bool tui;      /* render with tools/tui.py instead of JSON on stdout */
	int verbosity; /* -1 quiet, 0 normal, 1 verbose */
};

enum cli_result {
	CLI_OK = 0,
	CLI_HELP = 1,	/* --help: print usage to stdout, exit 0 */
	CLI_ERROR = -1, /* bad usage: message already printed to `err` */
};

/*
 * Parses argv. Accepts the old forms too: `observer PID` and
 * `observer -- COMMAND ...`, so run.sh and grading keep working.
 * Error messages go to `err`.
 */
enum cli_result cli_parse(int argc, char **argv, struct cli_opts *o, FILE *err);

/* Parses "50us", "2ms", "1.5s"; a bare number uses `default_unit_us`. */
int cli_parse_duration_us(const char *s, double default_unit_us, double *us);

/* "ublame" or the basename of argv[0]. */
const char *cli_prog_name(const char *argv0);

void cli_usage(FILE *f, const char *prog);

#endif /* OBSERVER_CLI_H */
