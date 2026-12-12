# A1: Per-message latency from the packet

## What it does

For every market update the consumer receives, the observer measures the
producer-to-consumer latency **in the kernel, with no change to the workload**,
and emits one event line per message:

```json
{"event":"message","ts_ns":11309197749255,"tid":1107884,"cpu":10,"symbol":"IBM","price":222,"latency_us":71.871}
```

Each **Sample** gets new keys, appended after the required ones:

```json
"messages":100,"undecoded_reads":0,"bad_packets":0,"ringbuf_drops":0,
"message_latency_us":{"p50":316.119,"p99":558.692,"p999":563.301,"max":563.301},
"message_latency_hist":[0,0,0,0,0,0,0,5,24,62,9,0,0,0,0,0,0,0]
```

`message_latency_hist` uses log2 buckets in µs: `<1, <2, <4, … <65536, >=65536`.
Percentiles are exact (computed from every message in the Interval).

## How it works

- Every `PacketData` carries the producer's `CLOCK_MONOTONIC` timestamp, taken just
  before sending. `bpf_ktime_get_ns()` reads the same clock, so
  `latency = now - packet.timestamp` needs no clock synchronization (same host).
- `observer/blame.bpf.c`, separate skeleton, does not touch `observer.bpf.c`:
  - `raw_syscalls:sys_enter`: for `read`/`recvfrom` with a packet-sized length
    (32 or 27 bytes), and for every `readv`, remember the user buffer (or iovec array)
    per thread.
  - `raw_syscalls:sys_exit`: if the call returned whole packets, read them with
    `bpf_probe_read_user`, decode the timestamp and send a `msg_event` through a
    `BPF_MAP_TYPE_RINGBUF`.
- Two packet layouts exist in the workloads and both are decoded:
  - unix-sock / shm: `{timespec ts; uint price; char symbol[7];}` = 32 bytes (padded);
  - net-sock(-iovec): `#pragma pack(1) {char symbol[7]; uint price; timespec ts;}` = 27 bytes.
- `observer/blame.c` drains the ring buffer while the main loop waits for the
  Interval (`poll` on the ring buffer fd and the Target's pidfd), prints the events
  and appends the per-Interval keys to the Sample.

## Edge cases

- **TCP is a byte stream.** `recv_all()` asks for one packet; if the kernel returns
  fewer bytes (the packet is split across two reads), that read is counted in
  `undecoded_reads` and the message is not decoded. The second read asks for the
  remaining bytes only, which is not packet-sized, so it is ignored.
- **`readv`** (net-sock-iovec): up to 64 iovecs are walked; each whole packet is
  decoded; a partially filled iovec is counted in `undecoded_reads`.
- **Plausibility:** a timestamp of 0, from the future, or older than 60 s is counted in
  `bad_packets`, not reported as a latency.
- **shm is not covered:** data moves through shared memory with no syscall to hook.
  It would need a uprobe in the consumer (next step).
- **cpu-intensive** sends plain `uint32` values (no timestamp), so it produces no
  message events.
- Syscall numbers are x86_64.

## How it was measured

Bare metal, Ryzen 7 7735HS (16 CPUs), kernel 7.0.0-44-generic, launch mode, `sudo -n`.

| Run | Messages decoded | Latency p50 → max |
| --- | ---------------- | ----------------- |
| market-data/unix consumer (32 B, `recv`) | 100 / 100 | 316 µs → 563 µs |
| io-intensive/net consumer (27 B packed, `recv`) | 9,998 / 10,000 | grows to ~5.1 s |
| io-intensive/net-iovec consumer (`readv`, 64 iovecs) | 9,951 / 10,000 | grows to ~4.9 s |

## What it shows

- **The latency of a message is mostly queueing, not transport.** In io-intensive the
  producer pushes all 10,000 messages into the socket buffer almost at once; the
  consumer, paced by one `fsync` per message, drains them in about 10 s. Message
  latency therefore grows linearly from ~0.1 ms to ~5 s across the run, even though
  each `recv` returns in microseconds. A syscall histogram cannot show this: every
  `recv` is fast.
- In market-data/unix (100 messages) latency still grows from 72 µs to 563 µs: the
  producer gets ahead of the consumer, which also prints a line per message.
- This is the input for A2 (breakdown: queued / waiting for CPU / kernel delivery)
  and A3 (culprit).
