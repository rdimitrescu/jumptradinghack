# µblame — `git blame` for microseconds

<!-- scrie aici: O propoziție. Ce face µblame. Ex: "µblame tells you why each message was late, who caused it and what to fix — and then proves the fix worked, without touching the application." -->

![µblame TUI: a noisy neighbour takes the consumer's core](docs/img/report/tui-neighbour.png)

**Team 12** · Tudor-Alexandru Lăcătuș · Robert Dimitrescu · [full report with every number →](docs/REPORT-full.md)

---

## 1 · The problem

![syscalls per run by workload and IPC](docs/img/report/q1-syscalls-per-ipc.png)

<!-- scrie aici (2-3 rânduri): Observer-ul cerut numără syscalls. Dar cpu-intensive/shm face doar 40 de syscalls (toate la pornire) la 100% CPU: e orb. Și o histogramă îți spune CÂT, nu DE CE. -->

---

## 2 · The idea

![how µblame measures the latency of each message](docs/img/report/idea.png)

<!-- scrie aici (2-3 rânduri): Producătorul pune deja ora în fiecare pachet. Noi o citim din kernel (eBPF) când consumatorul face recv: latența = acum − ora din pachet. Același ceas, zero modificări în aplicație. -->

---

## 3 · Why was it slow?

![latency of every message and why, in three scenarios](docs/img/report/scenarios-latency-and-why.png)

<!-- scrie aici (2-3 rânduri): Fiecare mesaj e împărțit în coadă / așteptare CPU / kernel. Curat: coadă. Vecin zgomotos (stress-ng pe nucleu): 86% așteptare CPU. Cotă de CPU 1%: 99% așteptare CPU. Kernelul rămâne ~5 µs. -->

---

## 4 · Who, and what to fix

![TUI: CPU quota — no task to blame, the cgroup is the cause](docs/img/report/tui-quota.png)

<!-- scrie aici (2-3 rânduri): Vinovatul (cine a ocupat nucleul) + o constatare cu comanda exactă de reparat. "Un nume nu e o cauză": la cotă, cine a rulat între timp explică 1% din așteptare → µblame spune "throttling", nu dă vina pe un proces nevinovat. -->

---

## 5 · Fix it, then prove it

![agent loop: before, estimate, after](docs/img/report/agent-loop.png)

<!-- scrie aici (2-3 rânduri): Agentul primește doar constatarea JSON și poate rula doar comenzi dintr-o listă sigură. µblame rulează din nou și judecă: p99 3.53 ms → 0.43 ms, FIXED. µblame judecă, agentul acționează. -->

---

## 6 · The assignment, answered

![share of syscalls per duration bucket](docs/img/report/q3-duration-share.png)

![io-intensive: latency is the queue behind one fsync per message](docs/img/report/io-intensive-queue.png)

<!-- scrie aici (o propoziție pe întrebare):
**Q1 — most syscalls:** ...
**Q2 — why shm is different:** ...
**Q3 — cpu- vs io-intensive:** ...
Tabelele și dovezile: docs/REPORT-full.md §4. -->

---

## 7 · Try it in one minute

```bash
./demo.sh              # agent loop live (find → fix → verify), then the TUI
./demo.sh --tui-only   # just the TUI on the recorded run, no root needed
./build_and_run.sh     # compile + run everything (18 combinations, scenarios, tests)
```

Everything µblame can do is one command with flags (`--tui`, `--culprit`, `--diagnose`, `--all`, …): see [README.md](README.md).
The artefacts behind this report are in [`results-final/`](results-final/) ([environment](results-final/ENVIRONMENT.md)).

---

## 8 · How we built it

<!-- scrie aici (4-6 rânduri, OBLIGATORIU la predare: procesul de gândire + cum ați folosit LLM-ul):
- ideea voastră (vârfurile din coadă + cine le cauzează), scrisă înainte de enunț
- întâi cele 50 de puncte (TODO 1–6, verificat cu strace), apoi µblame
- deciziile voastre (CLI ca produs, launch mode, "un nume nu e o cauză", bucla cu listă sigură)
- LLM: Claude Code ca asistent — a generat implementarea după specificațiile voastre, voi ați decis și ați verificat totul pe workload-uri reale
Varianta lungă: docs/REPORT-full.md §8–9 -->

---

## 9 · Cost and honest limits

<!-- scrie aici (3-4 bullet-uri):
- costul: ~1.7 µs de BPF per mesaj, +2.8 % timp pe io-intensive (măsurat, nu estimat)
- shm nu e acoperit (nu există syscall prin care să citim mesajul)
- estimările de reparație sunt estimări → de asta există bucla care verifică
Lista completă: docs/REPORT-full.md §6 -->
