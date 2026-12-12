---
name: Observer feature
about: One feature of the eBPF observer, built by one agent and pushed to main
title: "[F<id>] <feature name>"
labels: ["feature"]
assignees: []
---

<!--
Keep this block at the top. Progress is tracked ONLY by ticking these boxes (edit the issue body).
Claiming rules (docs/WORKFLOW.md, "Claiming an issue"):
  - Do not start if the issue has the `in-progress` label or an open claim comment.
  - To claim: add the `in-progress` label AND comment
      "🔒 Claimed by <person> / <model>"   e.g. "🔒 Claimed by Robert / Claude Opus 5.5"
    then fill the Agent field and tick step 2. If an earlier claim exists, the earliest wins: back off.
  - To give up: comment "🔓 Released by <person> / <model>", remove the label, untick step 2.
  - When done: comment "✅ Done by <person> / <model>", remove the label; the push closes the issue.
-->

## Pipeline

- [ ] **1. Backlog**: issue created from `docs/FEATURES.md`
- [ ] **2. Claimed**: `in-progress` label + claim comment, Agent field filled
- [ ] **3. In progress**: built from the latest `origin/main`
- [ ] **4. Verified**: acceptance check passed on a real run, on the agent's own machine (`sudo -n` observer)
- [ ] **5. Documented**: `docs/features/<slug>.md` written (feeds `REPORT.md`)
- [ ] **6. Pushed to `main`**: commit message ends with `Closes #<issue#>`; done comment posted

| Field | Value |
| ----- | ----- |
| Feature ID | F<id> (see `docs/FEATURES.md`) |
| Act | 1 Foundation / 2 Product / 3 Loop / 4 Scenarios / Report (see `docs/PLAN.md`) |
| Size | S (<1 h) / M (1-2 h) / L (>2 h) |
| Agent | <person> / <model>, e.g. Robert / Claude Opus 5.5 |
| Depends on | #<issue> or none |

## Goal

<!-- One or two sentences: what the observer can show after this, and why it matters for the workloads. -->

## Kernel hooks

<!-- Tracepoints, kprobes/fentry, uprobes or BPF helpers this feature uses. -->

## Output

<!--
Exact JSON keys appended to each Sample, after the required keys, which never change.
Example: "cpu_time_ms": 120, "cpu_percent": 12
Per-event lines (if any) carry an "event" key.
-->

## Files touched

<!-- Keep features separate: list the files this feature adds or changes. -->

## Acceptance check

<!-- A concrete run and the result that proves it works.
Example: ./run.sh io-intensive shm consumer -> "fsync" appears with most calls in the <10ms bucket. -->

## REPORT.md write-up

<!-- What the write-up must contain: what it does, how it was measured, an example of output, and what it shows. -->

## Out of scope

<!-- What this issue deliberately does not do. Tests are out of scope for now. -->
