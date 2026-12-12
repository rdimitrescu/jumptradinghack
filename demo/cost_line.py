#!/usr/bin/env python3
"""Demo step 5: one line per Sample with the observer's own BPF cost (C)."""
import json
import sys

for line in sys.stdin:
    d = json.loads(line)
    if "bpf_run_time_ns" not in d:
        continue
    p50 = d.get("message_latency_us", {}).get("p50", 0)
    per = d.get("bpf_ns_per_message", 0) / 1e3
    share = per / p50 * 100 if p50 else 0
    print(f"  BPF run time {d['bpf_run_time_ns'] / 1e3:.0f} µs for {d.get('messages', 0)} messages: "
          f"{per:.2f} µs per message ({share:.2f} % of the p50 latency)")
