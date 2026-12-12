#include "cli.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

const char *cli_prog_name(const char *argv0)
{
	const char *slash;

	if (!argv0 || !*argv0)
		return "ublame";
	slash = strrchr(argv0, '/');
	return slash ? slash + 1 : argv0;
}

void cli_usage(FILE *f, const char *prog)
{
	prog = cli_prog_name(prog);
	fprintf(f,
		"Usage: %s [FEATURES] [FILTERS] [OUTPUT] -- COMMAND [ARGS...]\n"
		"       %s [FEATURES] [FILTERS] [OUTPUT] -p PID\n"
		"       %s PID                 (assignment form)\n"
		"\n"
		"µblame: explains why each message was slow. JSON lines on "
		"stdout:\n"
		"one Sample per interval (the required syscall keys first), "
		"plus\n"
		"\"event\" lines for the features you turn on. A feature that "
		"is off\n"
		"loads no BPF program.\n"
		"\n"
		"TARGET\n"
		"  -- COMMAND [ARGS...]   start COMMAND and observe it from "
		"its first syscall\n"
		"  -p, --pid PID          attach to a running process\n"
		"\n"
		"FEATURES (syscall Samples are always on)\n"
		"      --latency          per-message latency events, read "
		"from the packet (A1)\n"
		"      --breakdown        split latency: queued / wait_cpu / "
		"kernel (A2)\n"
		"      --culprit          who held the consumer's CPU (A3)\n"
		"      --cost             the observer's own cost (C)\n"
		"      --diagnose         structured findings (D)\n"
		"      --rank             fix ranking, counterfactual p99 (B)\n"
		"      --sched            CPU time, cpu_percent, context "
		"switches,\n"
		"                         CPU migrations (I05/I06)\n"
		"      --per-syscall      count, errors, duration histogram "
		"per syscall\n"
		"                         (top 10 per interval) (I01)\n"
		"      --all              every feature above\n"
		"\n"
		"FILTERS (drop message event lines only)\n"
		"      --slower-than T    only messages with latency >= T "
		"(50us, 2ms, 1s;\n"
		"                         a bare number is microseconds)\n"
		"      --symbol SYM       only messages for SYM\n"
		"\n"
		"OUTPUT\n"
		"  -i, --interval T       Sample period (default 1s; bare "
		"number = seconds)\n"
		"  -d, --duration T       stop after T (bare number = "
		"seconds)\n"
		"  -o, --output FILE      write JSON lines to FILE instead of "
		"stdout\n"
		"      --tui              live terminal view (tools/tui.py) "
		"instead "
		"of JSON;\n"
		"                         alone it turns on --all\n"
		"  -q, --quiet            no informational messages on stderr\n"
		"  -v, --verbose          libbpf debug output on stderr\n"
		"  -h, --help             this help\n"
		"\n"
		"Examples:\n"
		"  %s --latency --breakdown --slower-than 40us -- "
		"./md-unix-consumer\n"
		"  %s --all -p 1234 | jq 'select(.event==\"message\")'\n",
		prog, prog, prog, prog, prog);
}

int cli_parse_duration_us(const char *s, double default_unit_us, double *us)
{
	char *end;
	double v, unit = default_unit_us;

	if (!s || !*s)
		return -1;
	errno = 0;
	v = strtod(s, &end);
	if (errno || end == s || v < 0)
		return -1;
	if (!strcmp(end, "us"))
		unit = 1;
	else if (!strcmp(end, "ms"))
		unit = 1e3;
	else if (!strcmp(end, "s"))
		unit = 1e6;
	else if (*end)
		return -1;
	*us = v * unit;
	return 0;
}

static int parse_pid_arg(const char *str, pid_t *pid)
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

enum {
	OPT_LATENCY = 256,
	OPT_BREAKDOWN,
	OPT_CULPRIT,
	OPT_COST,
	OPT_DIAGNOSE,
	OPT_RANK,
	OPT_SCHED,
	OPT_PER_SYSCALL,
	OPT_ALL,
	OPT_SLOWER,
	OPT_SYMBOL,
	OPT_TUI,
};

enum cli_result cli_parse(int argc, char **argv, struct cli_opts *o, FILE *err)
{
	static const struct option longopts[] = {
		{"pid", required_argument, NULL, 'p'},
		{"latency", no_argument, NULL, OPT_LATENCY},
		{"breakdown", no_argument, NULL, OPT_BREAKDOWN},
		{"culprit", no_argument, NULL, OPT_CULPRIT},
		{"cost", no_argument, NULL, OPT_COST},
		{"diagnose", no_argument, NULL, OPT_DIAGNOSE},
		{"rank", no_argument, NULL, OPT_RANK},
		{"sched", no_argument, NULL, OPT_SCHED},
		{"per-syscall", no_argument, NULL, OPT_PER_SYSCALL},
		{"all", no_argument, NULL, OPT_ALL},
		{"slower-than", required_argument, NULL, OPT_SLOWER},
		{"symbol", required_argument, NULL, OPT_SYMBOL},
		{"interval", required_argument, NULL, 'i'},
		{"duration", required_argument, NULL, 'd'},
		{"output", required_argument, NULL, 'o'},
		{"tui", no_argument, NULL, OPT_TUI},
		{"quiet", no_argument, NULL, 'q'},
		{"verbose", no_argument, NULL, 'v'},
		{"help", no_argument, NULL, 'h'},
		{0},
	};
	const char *prog = cli_prog_name(argc > 0 ? argv[0] : NULL);
	bool have_pid = false;
	double us;
	int c;

	memset(o, 0, sizeof(*o));
	o->interval_ms = 1000;

	optind =
		0; /* reset getopt state (also lets tests call us repeatedly) */
	opterr = 0;
	/* '+': stop at the first non-option, so COMMAND keeps its own flags. */
	while ((c = getopt_long(argc, argv, "+p:i:d:o:qvh", longopts, NULL)) !=
	       -1) {
		switch (c) {
		case 'p':
			if (parse_pid_arg(optarg, &o->pid)) {
				fprintf(err, "%s: invalid PID '%s'\n", prog,
					optarg);
				return CLI_ERROR;
			}
			have_pid = true;
			break;
		case OPT_ALL:
			o->latency = o->breakdown = o->culprit = true;
			o->cost = o->diagnose = o->rank = true;
			o->sched = o->per_syscall = true;
			break;
		case OPT_CULPRIT:
			o->culprit = true;
			__attribute__((
				fallthrough)); /* culprit implies breakdown */
		case OPT_BREAKDOWN:
			o->breakdown = true;
			__attribute__((
				fallthrough)); /* breakdown implies latency */
		case OPT_LATENCY:
			o->latency = true;
			break;
		case OPT_COST:
			o->cost = true;
			break;
		case OPT_SCHED:
			o->sched = true;
			break;
		case OPT_PER_SYSCALL:
			o->per_syscall = true;
			break;
		case OPT_DIAGNOSE:
			/* D classifies A3's culprits; B fills "after" */
			o->diagnose = o->rank = o->culprit = true;
			o->latency = o->breakdown = true;
			/* DI6 (#54): run totals as D's evidence */
			o->sched = o->per_syscall = true;
			o->cost = true; /* DI10 (#58): evidence.observer */
			break;
		case OPT_RANK:
			/* B ranks A3's culprits */
			o->rank = o->culprit = o->latency = o->breakdown = true;
			break;
		case OPT_SLOWER:
			if (cli_parse_duration_us(optarg, 1,
						  &o->slower_than_us)) {
				fprintf(err, "%s: invalid --slower-than '%s'\n",
					prog, optarg);
				return CLI_ERROR;
			}
			break;
		case OPT_SYMBOL:
			if (!*optarg || strlen(optarg) >= sizeof(o->symbol)) {
				fprintf(err, "%s: invalid --symbol '%s'\n",
					prog, optarg);
				return CLI_ERROR;
			}
			strcpy(o->symbol, optarg);
			break;
		case 'i':
			if (cli_parse_duration_us(optarg, 1e6, &us) ||
			    us < 1e3) {
				fprintf(err,
					"%s: invalid --interval '%s' "
					"(minimum 1ms)\n",
					prog, optarg);
				return CLI_ERROR;
			}
			o->interval_ms = (long)(us / 1e3);
			break;
		case 'd':
			if (cli_parse_duration_us(optarg, 1e6, &us) ||
			    us < 1e3) {
				fprintf(err, "%s: invalid --duration '%s'\n",
					prog, optarg);
				return CLI_ERROR;
			}
			o->duration_ms = (long)(us / 1e3);
			break;
		case 'o':
			o->outfile = optarg;
			break;
		case OPT_TUI:
			o->tui = true;
			break;
		case 'q':
			o->verbosity = -1;
			break;
		case 'v':
			o->verbosity = 1;
			break;
		case 'h':
			return CLI_HELP;
		default:
			if (optopt && optopt < 256)
				fprintf(err,
					"%s: bad or incomplete option -%c\n",
					prog, optopt);
			else
				fprintf(err, "%s: unknown option '%s'\n", prog,
					argv[optind - 1]);
			fprintf(err, "Try '%s --help'.\n", prog);
			return CLI_ERROR;
		}
	}

	if (o->symbol[0] || o->slower_than_us > 0)
		o->latency = true; /* filters apply to message events */
	if (o->tui) {
		if (o->outfile) {
			fprintf(err, "%s: --tui and -o are exclusive\n", prog);
			return CLI_ERROR;
		}
		/* Without a feature flag, the TUI shows everything (= --all). */
		if (!o->latency && !o->cost && !o->diagnose && !o->rank &&
		    !o->sched && !o->per_syscall) {
			o->latency = o->breakdown = o->culprit = true;
			o->cost = o->diagnose = o->rank = true;
			o->sched = o->per_syscall = true;
		}
	}

	if (optind < argc) {
		bool after_dashdash =
			optind > 0 && !strcmp(argv[optind - 1], "--");

		if (!after_dashdash && !have_pid && optind == argc - 1 &&
		    !parse_pid_arg(argv[optind], &o->pid)) {
			have_pid = true; /* `observer PID` */
		} else if (after_dashdash && !have_pid) {
			o->cmd = &argv[optind];
		} else {
			fprintf(err,
				"%s: unexpected argument '%s' "
				"(put the command after --)\n",
				prog, argv[optind]);
			return CLI_ERROR;
		}
	}

	if (!have_pid && !o->cmd) {
		fprintf(err, "%s: no target: give -p PID or -- COMMAND\n",
			prog);
		fprintf(err, "Try '%s --help'.\n", prog);
		return CLI_ERROR;
	}
	return CLI_OK;
}
