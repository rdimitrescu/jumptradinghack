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
2. **Picked up.** On request, one agent takes one issue. Fill in the Agent field.
3. **In progress.** Work directly on `main`, after `git pull --rebase`.
   Touch only the files the issue lists.
4. **Verified.** Build with `bazel build //...` and run the acceptance check on a
   real workload. The observer runs as root through `sudo -n` (see the
   hackathon sudoers rule).
5. **Documented.** Write `docs/features/<slug>.md`: what the feature does, how it
   was measured, an example of output, and what it shows. The final
   `REPORT.md` is assembled from these.
6. **Pushed to `main`.** One feature per commit (or small series), no PRs.
   The commit message ends with `Closes #<issue#>`, so the issue closes on push.
   Pull with `--rebase` before pushing; if two agents worked at once, the
   module layout (F00) keeps their files apart, so conflicts stay small.

## Rules every feature follows

- The required Sample keys never change, and their order stays the same.
  New keys are appended after them.
- Event lines (one per occurrence, not per Interval) carry an `"event"` key.
- Metrics come from eBPF, not from `/proc`.
- Workloads are never modified; new scenarios are added next to them.
- Tests are out of scope for now (tracked separately as F29).
