/* µblame argument parsing (#47). */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "test_check.h"

#define ARGV(...) ((char *[]){"ublame", __VA_ARGS__, NULL})
#define ARGC(a) ((int)(sizeof(a) / sizeof((a)[0])) - 1)

static FILE *devnull;

static enum cli_result parse(int argc, char **argv, struct cli_opts *o)
{
	return cli_parse(argc, argv, o, devnull);
}

static void test_assignment_forms(void)
{
	struct cli_opts o;
	char **a = ARGV("1234");
	char **b = ARGV("--", "./consumer", "-x");

	CHECK(parse(ARGC(ARGV("1234")), a, &o) == CLI_OK);
	CHECK_EQ_U64(o.pid, 1234);
	CHECK(!o.cmd && !o.latency && !o.breakdown);
	CHECK_EQ_U64(o.interval_ms, 1000);

	CHECK(parse(ARGC(ARGV("--", "./consumer", "-x")), b, &o) == CLI_OK);
	CHECK(o.cmd && !strcmp(o.cmd[0], "./consumer") &&
	      !strcmp(o.cmd[1], "-x") && !o.cmd[2]);
	CHECK(!o.latency); /* no flags: required Sample only */
}

static void test_features_imply(void)
{
	struct cli_opts o;
	char **a = ARGV("--culprit", "-p", "7");
	char **b = ARGV("--all", "-p", "7");
	char **c = ARGV("--cost", "-p", "7");
	char **d = ARGV("--diagnose", "-p", "7");

	CHECK(parse(ARGC(ARGV("--culprit", "-p", "7")), a, &o) == CLI_OK);
	CHECK(o.culprit && o.breakdown && o.latency && !o.cost);

	CHECK(parse(ARGC(ARGV("--all", "-p", "7")), b, &o) == CLI_OK);
	CHECK(o.latency && o.breakdown && o.culprit && o.cost && o.diagnose &&
	      o.rank && o.sched && o.per_syscall);

	CHECK(parse(ARGC(ARGV("--cost", "-p", "7")), c, &o) == CLI_OK);
	CHECK(o.cost && !o.latency && !o.sched);

	/* DI6 (#54): D reads the --sched and --per-syscall run totals */
	CHECK(parse(ARGC(ARGV("--diagnose", "-p", "7")), d, &o) == CLI_OK);
	CHECK(o.diagnose && o.rank && o.culprit && o.sched && o.per_syscall &&
	      o.cost); /* DI10 (#58): evidence.observer */
}

static void test_sched(void)
{
	struct cli_opts o;
	char **a = ARGV("--sched", "-p", "7");
	char **b = ARGV("-p", "7");

	CHECK(parse(ARGC(ARGV("--sched", "-p", "7")), a, &o) == CLI_OK);
	CHECK(o.sched && !o.latency && !o.cost);

	CHECK(parse(ARGC(ARGV("-p", "7")), b, &o) == CLI_OK);
	CHECK(!o.sched); /* off by default: required Sample only */
}

static void test_per_syscall(void)
{
	struct cli_opts o;
	char **a = ARGV("--per-syscall", "--", "./c");
	char **b = ARGV("--", "./c");

	CHECK(parse(ARGC(ARGV("--per-syscall", "--", "./c")), a, &o) == CLI_OK);
	CHECK(o.per_syscall && !o.sched && !o.latency);

	CHECK(parse(ARGC(ARGV("--", "./c")), b, &o) == CLI_OK);
	CHECK(!o.per_syscall); /* off by default: required Sample only */
}

static void test_filters_and_output(void)
{
	struct cli_opts o;
	char **a =
		ARGV("--slower-than", "40us", "--symbol", "AMZN", "-i", "500ms",
		     "-d", "2", "-o", "out.json", "-q", "--", "./c");

	CHECK(parse(ARGC(ARGV("--slower-than", "40us", "--symbol", "AMZN", "-i",
			      "500ms", "-d", "2", "-o", "out.json", "-q", "--",
			      "./c")),
		    a, &o) == CLI_OK);
	CHECK(o.slower_than_us == 40.0);
	CHECK(!strcmp(o.symbol, "AMZN"));
	CHECK(o.latency); /* filters turn message events on */
	CHECK_EQ_U64(o.interval_ms, 500);
	CHECK_EQ_U64(o.duration_ms, 2000);
	CHECK(!strcmp(o.outfile, "out.json"));
	CHECK(o.verbosity == -1);
}

static void test_tui(void)
{
	struct cli_opts o;
	char **a = ARGV("--tui", "-p", "7");
	char **b = ARGV("--tui", "--latency", "-p", "7");
	char **c = ARGV("--tui", "-o", "f.json", "-p", "7");

	CHECK(parse(ARGC(ARGV("--tui", "-p", "7")), a, &o) == CLI_OK);
	CHECK(o.tui && o.culprit && o.breakdown && o.latency && o.diagnose &&
	      o.rank && o.cost); /* --tui alone = --all */

	CHECK(parse(ARGC(ARGV("--tui", "--latency", "-p", "7")), b, &o) ==
	      CLI_OK);
	CHECK(o.tui && o.latency && !o.culprit); /* explicit features kept */

	CHECK(parse(ARGC(ARGV("--tui", "-o", "f.json", "-p", "7")), c, &o) ==
	      CLI_ERROR);
}

static void test_durations(void)
{
	double us;

	CHECK(cli_parse_duration_us("50us", 1, &us) == 0 && us == 50);
	CHECK(cli_parse_duration_us("2ms", 1, &us) == 0 && us == 2000);
	CHECK(cli_parse_duration_us("1.5s", 1, &us) == 0 && us == 1.5e6);
	CHECK(cli_parse_duration_us("75", 1, &us) == 0 && us == 75);
	CHECK(cli_parse_duration_us("3", 1e6, &us) == 0 && us == 3e6);
	CHECK(cli_parse_duration_us("5min", 1, &us) != 0);
	CHECK(cli_parse_duration_us("", 1, &us) != 0);
	CHECK(cli_parse_duration_us("-1", 1, &us) != 0);
}

static void test_errors(void)
{
	struct cli_opts o;
	char **unknown = ARGV("--bogus", "-p", "1");
	char **none = ARGV("--latency");
	char **badpid = ARGV("-p", "abc");
	char **stray = ARGV("-p", "1", "extra");
	char **badsym = ARGV("--symbol", "TOOLONGSYM", "-p", "1");
	char **help = ARGV("--help");

	CHECK(parse(ARGC(ARGV("--bogus", "-p", "1")), unknown, &o) ==
	      CLI_ERROR);
	CHECK(parse(ARGC(ARGV("--latency")), none, &o) == CLI_ERROR);
	CHECK(parse(ARGC(ARGV("-p", "abc")), badpid, &o) == CLI_ERROR);
	CHECK(parse(ARGC(ARGV("-p", "1", "extra")), stray, &o) == CLI_ERROR);
	CHECK(parse(ARGC(ARGV("--symbol", "TOOLONGSYM", "-p", "1")), badsym,
		    &o) == CLI_ERROR);
	CHECK(parse(ARGC(ARGV("--help")), help, &o) == CLI_HELP);
}

int main(void)
{
	devnull = fopen("/dev/null", "w");
	test_assignment_forms();
	test_features_imply();
	test_sched();
	test_per_syscall();
	test_filters_and_output();
	test_tui();
	test_durations();
	test_errors();
	return TEST_RESULT("cli_test");
}
