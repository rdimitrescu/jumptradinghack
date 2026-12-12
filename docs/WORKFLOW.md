# Feature workflow

How a feature goes from idea to `main`. The same stages sit at the top of
every feature issue as a checklist, so each issue shows where it is.

```text
 docs/FEATURES.md ─► issue ─► agent ─► verify ─► document ─► push to main
      (row)        (by hand) (on request)
```

## Stages

1. **Backlog.** Pick a row from `docs/FEATURES.md` and create one issue for it
   with the **Observer feature** template. One feature per issue, created one
   at a time.
2. **Claimed.** On request, one agent takes one issue, following
   [Claiming an issue](#claiming-an-issue).
3. **In progress.** Start from the latest `origin/main`. Touch only the files
   the issue lists.
4. **Verified.** Build with `bazel build //...`, run `bazel test //...` and
   `docs/scripts/smoke-test.sh` (the same checks CI runs on every push to
   `main`), and run the acceptance check on a real workload, on the machine
   where the agent runs. The observer runs as
   root through `sudo -n` (see [Running the observer](#running-the-observer)).
5. **Documented.** Write `docs/features/<slug>.md`: what the feature does, how it
   was measured, an example of output, and what it shows. The final
   `REPORT.md` is assembled from these.
6. **Pushed to `main`.** Agents commit and push on their own; nobody waits
   for a review. One feature per commit (or small series), no PRs.
   The commit message ends with `Closes #<issue#>`, so the issue closes on push.
   Run `git pull --rebase origin main` before pushing. If `main` is checked out
   in another worktree, work on a local branch and push it with
   `git push origin HEAD:main`. Each feature lives in its own files
   (e.g. `observer/blame.bpf.c` with its own skeleton), so conflicts stay small.

## Claiming an issue

Agents track each other on the issue itself, with **both** a status change and
a comment. Progress is tracked only by ticking the pipeline checkboxes in the
issue body.

An agent is named **`<person> / <model>`**: who runs it and which model, for
example `Robert / Claude Opus 5.5`.

| When | Status change | Comment | Checkboxes |
| ---- | ------------- | ------- | ---------- |
| Claim | add label `in-progress` | `🔒 Claimed by <person> / <model>` | fill Agent field, tick 2 |
| Each stage reached | none | none | tick 3, 4, 5 |
| Give up | remove `in-progress` | `🔓 Released by <person> / <model>` | untick 2, clear Agent |
| Done | remove `in-progress` | `✅ Done by <person> / <model>` | tick 6 (the push closes the issue) |

Before claiming, check the issue: if it has the `in-progress` label or a claim
comment without a later release, someone else owns it, so pick another issue.
After claiming, re-read the comments: if an earlier claim exists, the earliest
wins, so post a release and back off.

```bash
gh issue view <n> --comments                   # check for an existing claim
gh issue edit <n> --add-label in-progress
gh issue comment <n> --body "🔒 Claimed by Robert / Claude Opus 5.5"
gh issue edit <n> --body-file <edited body>    # tick checkboxes
```

## Running the observer

Every agent builds and runs the observer locally, where it runs. Loading BPF
needs root, so each machine (or worktree) needs its own passwordless rule for
its own Bazel output path, created once by the person running the agent:

1. `readlink -f bazel-bin/observer/observer` gives the real binary path.
2. `sudo visudo -f /etc/sudoers.d/ebpf-hackathon` with one line:
   `<user> ALL=(root) NOPASSWD: <repo>/bazel-bin/observer/observer, <real path>, /usr/bin/strace`
3. Check: `sudo -n -l <real path>` prints the path, and `sudo -n true` is still refused.
4. Remove after the hackathon: `sudo rm /etc/sudoers.d/ebpf-hackathon`.

The rule lets anyone who can rebuild the observer run code as root without a
password, which is why it is temporary.

Every script (`run.sh`, `scenarios/run.sh`, `demo/demo.sh`, `docs/scripts/*.sh`)
calls the observer (and strace) through `sudo -n`, or directly when run as root.
`sudo -n` never prompts: without the rule a script stops at once with
`error: 'sudo -n .../observer' is refused` and points here (#41).

## Rules every feature follows

- The required Sample keys never change, and their order stays the same.
  New keys are appended after them.
- Event lines (one per occurrence, not per Interval) carry an `"event"` key.
- Metrics come from eBPF, not from `/proc`.
- Workloads are never modified; new scenarios are added next to them.
- Tests for a feature are out of scope; the testing pipeline is its own
  features (T1-T3).
- Only the features in `docs/FEATURES.md` (from `docs/PLAN.md`) are built.
  Other ideas are kept only as issues.
- Feature freeze at 15:30: after that, fixes only.
