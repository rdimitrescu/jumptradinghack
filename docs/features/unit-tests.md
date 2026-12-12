# T2: Unit tests for the observer's user-side helpers

## What it does

Two fast `cc_test` targets cover the observer's pure logic. They don't need BPF,
root, or a running workload:

| Test | Covers | Source under test |
| ---- | ------ | ----------------- |
| `//observer:stats_test` | interval delta (`stats_sub`), per-CPU aggregation (`stats_add`, `stats_sum`, the summing step of `read_totals`), the JSON sample line (`stats_print_json_keys`, the required keys) compared byte for byte | `observer/stats.c` |
| `//observer:bucket_test` | histogram bucket edges (`duration_bucket`): both sides of every edge (9999/10000 ns, 99999/100000, 999999/1000000, 9999999/10000000), plus 0 and `UINT64_MAX` | `observer/bucket.h` |

Run them with:

```console
bazel test //...
```

They also run in CI on every push to `main`, in `.github/workflows/tests.yml`
(workflow "Tests"). It uses the same runner setup as T1's `ci.yml`, because
`//...` also builds the BPF skeleton.

### Code changes (behaviour-identical)

- `observer/stats.{c,h}` (new): `stats_add` and `stats_sub` moved out of
  `main.c` unchanged. Also `stats_sum` (the memset and loop from
  `read_totals`) and `stats_print_json_keys(FILE *, timestamp, pid, stats)`,
  which holds the format strings that used to be in `print_sample`. It writes
  `{` and the required keys up to the histogram's `]`. Only the stream and the
  timestamp source became parameters.
- `observer/main.c`: `read_totals` still does the `bpf_map__lookup_elem`, then
  calls `stats_sum`. `print_sample` is now
  `stats_print_json_keys(stdout, time(NULL), pid, s); blame_print_keys();
  printf("}\n"); fflush(stdout);`. A1's optional keys still go after the
  required ones, on the same `stdout` stream.
- `observer/bucket.h` (new): `NSEC_PER_USEC`, `NSEC_PER_MSEC` and
  `duration_bucket()` moved out of `observer.bpf.c`. The BPF program and
  `bucket_test.c` both include this header, so the test checks the same edges
  the kernel side uses, not a user-side copy.
- `observer/test_check.h` (new): a small `CHECK` macro. It doesn't use
  `assert()`, because `-c opt` defines `NDEBUG` and that would turn the checks
  off.

## How it was checked

1. **`bazel test //...` passes locally** (fastbuild and `-c opt`):

   ```
   //observer:bucket_test    PASSED in 0.0s
   //observer:stats_test     PASSED in 0.0s
   Executed 2 out of 2 tests: 2 tests pass.
   ```

2. **The BPF output is the same.** I built `observer.bpf.o` before and after
   moving `duration_bucket` into `bucket.h`, then compared them:
   - `llvm-objdump -d -r`: the instructions and relocations are identical
     (116 lines).
   - `bpftool btf dump file`: the BTF types are identical.
   - Section sizes: identical, except the `.BTF` string table, which is
     0x970 bytes before and 0xa13 after. That table stores source lines and
     file names, and now includes the new header's path.

   The object file is not byte-identical, because `-g` records source
   positions. The generated BPF code is identical.
3. **The JSON output is the same.** The golden-string tests in `stats_test`
   pin the exact line when there are no optional keys, including the order of
   the keys, the absence of spaces, and full 64-bit unsigned values.
4. **Breaking a bucket edge makes the test fail.** I changed the 10 µs edge in
   `bucket.h` from `ns < 10 * NSEC_PER_USEC` to `ns <= 10 * NSEC_PER_USEC`:

   ```
   //observer:bucket_test    FAILED in 0.0s
   duration_bucket(10000) == 0, want 1
   bucket_test: 1 check(s) failed
   ```

   After I reverted the change, both tests passed again.

## Not checked here

I could not do a real root run of the refactored observer from this worktree.
The temporary `sudo -n` rule only covers another worktree's Bazel output path,
so `sudo -n` was refused, and I didn't work around it. The tests themselves
don't need root. Item 3 above guards the format of the JSON lines that a real
run would produce.

## Example output (test passing)

```
Executing tests from //observer:stats_test
stats_test: all checks passed
```
