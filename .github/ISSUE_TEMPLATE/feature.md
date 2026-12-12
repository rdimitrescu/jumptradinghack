---
name: Observer feature
about: One feature of the eBPF observer, built by one agent and merged into main
title: "[F<id>] <feature name>"
labels: ["feature"]
assignees: []
---

<!-- Keep this block at the top. Tick a stage when it is reached; fill the table as you go. -->

## Pipeline

- [ ] **1. Backlog**: issue created from `docs/FEATURES.md`
- [ ] **2. Picked up**: agent assigned on request
- [ ] **3. In progress**: branch `feature/<issue#>-<slug>` created from `main`
- [ ] **4. Verified**: acceptance check passed on a real run (`sudo -n` observer)
- [ ] **5. Documented**: `docs/features/<slug>.md` written (feeds `REPORT.md`)
- [ ] **6. PR open**: PR says `Closes #<issue#>`
- [ ] **7. Merged into `main`**

| Field | Value |
| ----- | ----- |
| Feature ID | F<id> (see `docs/FEATURES.md`) |
| Category | Syscalls / Scheduler / Memory & I/O / Observer / App metrics / Tooling / Code quality |
| Priority | P1 / P2 / P3 |
| Size | S (<1 h) / M (1-2 h) / L (>2 h) |
| Agent | |
| Branch | `feature/<issue#>-<slug>` |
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
