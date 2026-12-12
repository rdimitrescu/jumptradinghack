# eBPF Market Data Observer

A tool that watches one running process from the kernel's point of view and reports its system call behaviour once per **Interval**, used to compare **Workloads** and **IPC Variants**.

## Language

### What is observed

**Target**:
The single process, identified by its PID (thread group ID), whose threads the **Observer** watches.
_Avoid_: Tracee, monitored app, victim

**Observer**:
The tool made of kernel-side eBPF programs and a user-side loader that reports on a **Target**.
_Avoid_: Tracer, monitor, agent

**Workload**:
One of the given producer/consumer applications (`market-data`, `cpu-intensive`, `io-intensive`) that defines what work is done per message.
_Avoid_: Benchmark, scenario, test

**IPC Variant**:
The mechanism a **Workload** uses to move messages from producer to consumer: `shm`, `unix`, or `net`.
_Avoid_: Transport, channel, backend

**Role**:
Which side of a **Workload** is the **Target**: `producer` or `consumer`.

**Run**:
One execution of a **Workload** under one **IPC Variant** with the **Observer** attached to one **Role**, producing one result file.
_Avoid_: Experiment, trial

### What is reported

**Interval**:
The fixed one-second window that every counter in a **Sample** covers.
_Avoid_: Tick, period, window

**Sample**:
One JSON line describing the **Target**'s activity during one **Interval**.
_Avoid_: Record, event, snapshot

**Final Sample**:
The last **Sample** of a **Run**, covering the partial **Interval** between the previous **Sample** and the **Target**'s exit.

**Duration Bucket**:
One of the five syscall-duration ranges (`<10us`, `<100us`, `<1ms`, `<10ms`, `>=10ms`), each with a strict upper bound.

**Syscall Error**:
A matched syscall exit that returned a negative value.

**Unmatched Exit**:
A syscall exit with no recorded entry, for example a syscall already in progress when the **Observer** attached; it counts toward nothing else.
_Avoid_: Orphan exit, lost syscall

**Start Failure**:
A syscall entry whose timestamp could not be stored, so its exit will later appear as an **Unmatched Exit**.
