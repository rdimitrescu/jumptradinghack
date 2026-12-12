# µblame: planul echipei

> **`git blame`, dar pentru microsecunde.**
> Histogramele vă spun *că* a existat un vârf. µblame vă spune *cine* l-a cauzat,
> *ce* să reparați primul și *cât* câștigați. Și vă spune cât costă el însuși.

Document de lucru pentru echipă (12 dec 2026). Predarea e la **17:00**.

---

## 0. Decizii (12:40)

- **Propoziția de vânzare, repetată la prezentare:** „µblame vă spune de ce a fost lent fiecare
  mesaj, ce să reparați primul și verifică dacă reparația chiar a mers, fără nicio linie schimbată
  în aplicație și cu un cost pe care îl măsoară singur.” Restul funcțiilor sunt dovezi pentru ea.
- **Produsul e CLI-ul** (`observer`, linii JSON). De el depind diagnosticul (D), CI-ul (E) și
  agentul (G), iar așa îl folosesc inginerii pe servere.
- **TUI-ul e doar pentru demo** (#37): subțire, read-only, citește stream-ul JSON și nu are logică
  proprie. Construit ultimul și tăiat primul.
- **Ce NU facem:** ideile I01–I25 rămân pe dinafară, cu excepțiile ieftine care ajută povestea:
  I25 (`sudo -n`), I03 (percentile p99), I01 (detaliere pe syscall). Ideile acoperite de A
  (I07, I08, I09, I18) se închid ca acoperite.
- **Ownership pe ce lipsea:** raportul final (#42) și scriptul de demo, cu rularea finală (#43): Alex.
- **Rularea finală:** o singură dată, după freeze, pe mașina lui Alex (bare metal, cifre mai curate
  decât pe VMware).
- **Plan B pentru A1:** dacă la 14:30 citirea pachetului nu merge, vinovatul se calculează doar din
  scheduler (vezi secțiunea 4).

---

## 1. Problema: ce spune cercetarea

Nu e doar părerea noastră. Literatura pe latență și eBPF repetă trei probleme:

- **Agregarea ascunde outlier-ele.** NSight (NSDI '22): uneltele bazate pe contoare
  „nu prind evenimentele outlier din cauza agregării”, iar uneltele bazate pe probe
  (eBPF) îți cer să știi dinainte unde să te uiți.
- **Uneltele de tracing strică coada pe care o măsoară.** PeeR (OSDI '26): handler-ele
  eBPF pot crește p99 la Redis de 7,4 ori. eBPF '24: încetinesc chiar și procesele
  neurmărite. netstacklat (Red Hat și Cloudflare, 2026) își laudă rezultatul: doar
  ~6% în plus pe coadă, față de >100% la alte unelte.
- **Zgomotul de pe nucleele izolate are multe surse:** IRQ, softirq, kworker, page
  faults, SMT, frecvență, stări de somn ale CPU. `osnoise` și `timerlat` măsoară cu
  propriul thread, nu aplicația ta.

Deja există unelte cu „module de metrici” (de exemplu LatencyScope, făcut de cineva
de la Akuna). Un TUI cu mai multe metrici **nu ne diferențiază**.

**Dovada din tema însăși:** observer-ul cerut arată **0 syscalls în 68 s** pentru
`cpu-intensive/shm`, un proces care ține CPU-ul la 100%. Histograma de syscalls e oarbă.

---

## 2. Povestea în patru acte

### Actul 1: Fundația (ce cere tema, făcut bine)

- TODO 1–6: observer de syscalls, **verificat față de strace** (30.052 vs 29.773 pe
  io-intensive/unix; diferența vine din faptul că observer-ul se atașează înainte de strace).
- **Modul launch:** observer-ul pornește procesul oprit, se atașează și abia apoi îl
  lasă să ruleze. Prinde din primul syscall, deci vedem și market-data (rulări de ~5 ms),
  producătorul io-intensive/net și `readv`-ul lung de la cpu-intensive/unix.
- Descoperiri pentru raport:
  - cpu-intensive: **unix 15 syscalls vs net 9.990** pentru aceleași 10.000 de valori
    (`writev`/`readv` în loturi vs câte un `send` per valoare);
  - io-intensive: 3 syscalls/mesaj în toate variantele; bucket-ul `<10ms` = `fsync`.
    Discul domină, alegerea IPC aproape nu contează;
  - **bug** în cpu-intensive/shm: mutex folosit de două procese, fără `PTHREAD_PROCESS_SHARED`.

### Actul 2: Produsul

**A. Radiografie pe fiecare mesaj.**
Fiecare `PacketData` are timestamp-ul producătorului, luat cu `CLOCK_MONOTONIC`, adică
**același ceas** ca `bpf_ktime_get_ns()`. La ieșirea din `recvfrom`/`read`/`readv`,
programul BPF citește pachetul din buffer-ul procesului (`bpf_probe_read_user`) și
calculează latența **în kernel, fără nicio linie schimbată în aplicație**. Apoi o descompune:

| Componentă | Ce înseamnă | De unde vine |
|---|---|---|
| **în coadă** | consumatorul era ocupat; pachetul a așteptat în buffer | consumatorul nu era blocat în `recv` când a sosit pachetul |
| **așteptare CPU** | datele au ajuns și consumatorul a fost trezit, dar a stat la coadă | `sched_wakeup` → `sched_switch` (runnable delay) |
| **livrare kernel** | de la trimitere până la trezirea consumatorului | timestamp → `sched_wakeup` |

Plus **vinovatul**: cine a ocupat CPU-ul consumatorului între wakeup și switch-in
(comm, pid, durată), din `sched_switch`, plus IRQ/softirq pe acel nucleu dacă ajungem.

```
msg AMZN 191   total 84µs  =  queued 3µs + waiting for CPU 71µs + kernel 10µs
               culprit: stress-ng-cpu (pid 5121) ran on CPU 3 for 68µs
```

**B. Clasamentul reparațiilor (latență contrafactuală).**
Știm cât a contribuit fiecare vinovat la fiecare mesaj. Scădem contribuția lui și
recalculăm p99, deci aflăm „cât câștigi dacă repari X”:

```
p99 actual: 84µs
  izolezi CPU 3 de stress-ng            → p99 ≈ 12µs   (−86%)
  muți IRQ 128 (eth0) de pe CPU 3       → p99 ≈ 31µs   (−63%)
  oprești kworker/3:1                   → p99 ≈ 70µs   (−17%)
```

E o **estimare**: efectele de coadă se schimbă când scoți un vinovat. Bucla din
actul 4 o verifică cu o rulare reală. Doar userspace, fără cod BPF nou.

**C. Costul propriu.**
`BPF_ENABLE_STATS` (sau `bpf_enable_stats()` din libbpf) dă `run_time_ns` și
`run_cnt` pentru fiecare program BPF. Le afișăm în fiecare eșantion:
„observer-ul a costat X ns/mesaj, adică Y% din latența măsurată.” Plus un benchmark
cu și fără observer (5 rulări, media și abaterea).

**Diagnostic structurat**, același format pentru oameni, CI și agenți:

```json
{"finding": "cpu_contention",
 "target_pid": 4242, "cpu": 3,
 "culprit": {"comm": "stress-ng-cpu", "pid": 5121},
 "evidence": {"messages_affected": 412, "avg_wait_cpu_us": 52},
 "fix": "taskset -cp 0-2 5121",
 "expected_p99_us": {"before": 84, "after": 12},
 "confidence": "estimate"}
```

### Actul 3: Bucla

- **Agent în afara tool-ului:** citește constatările, aplică reparația, iar µblame rulează
  din nou și **verifică** dacă p99 a scăzut cât s-a estimat. µblame e judecătorul, nu
  executantul. Nicio modificare automată pe mașini de producție.
- **Test de regresie în CI pe numărători:** syscalls/mesaj, context switches/mesaj,
  page faults/mesaj. Sunt **aproape deterministe** chiar și pe mașini zgomotoase, spre
  deosebire de timpi. Când pică, spune **de ce**:

```
REGRESSION  net-consumer  vs baseline
  syscalls/msg     0.02 → 1.00   (×50)    ← un recv per mesaj în loc de un readv per 64
  p99 latency      (zgomotos, informativ)
  verdict: FAIL
```

Demo gata făcut: `io-intensive/net-sock-iovec` (baseline) vs `io-intensive/net-sock`
(„versiunea nouă”), aceeași aplicație în două versiuni.

### Actul 4: Scenarii (cgroups, fără VM-uri)

eBPF de pe host nu vede în VM-uri, deci folosim cgroups pe același kernel:

```sh
# consumator limitat la jumătate de CPU și 64 MB, pe nucleele 2-3
sudo systemd-run --scope -p CPUQuota=50% -p MemoryMax=64M -p AllowedCPUs=2-3 <consumer>
# vecin zgomotos pe același nucleu
taskset -c 2 stress-ng --cpu 1
```

Fiecare scenariu lasă o urmă diferită pe care µblame o atribuie: limitare de cotă CPU,
page faults și memory pressure, preemptare de un vecin numit. Bifează și bonusul
„new scenarios: extra CPU load (stress-ng), slow consumer”.

---

## 3. Demo-ul de la prezentare (~3 minute)

1. Rulare curată: latențe mici, nimic de raportat.
2. `stress-ng` pe nucleul consumatorului (și/sau cotă CPU): latențele sar, µblame numește
   vinovatul și cauza.
3. Clasamentul reparațiilor arată ce s-ar câștiga.
4. Se aplică reparația (de mână sau de agent) și se rulează din nou: p99 a scăzut, µblame confirmă.
5. Regresia în CI: iovec vs net-sock, cu verdict și cauză.
6. Slide-ul final: overhead-ul măsurat al tool-ului.

**Plan B pentru demo:** output salvat sau înregistrare, dacă pică ceva live.

---

## 4. Riscuri

- **A e cea mai grea și restul depinde de ea.**
  - TCP e un flux: `recv_all` poate primi un pachet în două bucăți. Citim pachetul
    doar când `ret` acoperă un pachet întreg aliniat; restul le numărăm ca „nedecodate”.
  - `readv` (iovec): de citit iovec-urile, nu un singur buffer.
  - **shm nu trece prin syscall**, deci A merge doar pe socket-uri. Spunem deschis că pentru
    shm ar trebui un uprobe (următorul pas).
  - Layout-ul `PacketData`: `timespec` (16 B) + `unsigned int` + `char[7]`, cu padding,
    în total 32 B. De verificat cu `sizeof`, nu presupus.
- **B e o estimare**, dar bucla de verificare o transformă din slăbiciune în argument.
- **Timpul.** Ordinea în care tăiem, dacă nu ajunge: demo cu agent → test de regresie → B.
- **Nucleul minim care tot câștigă:** fundația + A + C + raport.
- **Plan B dacă A nu merge până la 15:00:** alerte cu vinovați bazate doar pe scheduler
  (runnable delay pe syscalls lente, fără citirea pachetului). Povestea rămâne aceeași.

---

## 5. Planul pe ore

| Când | Colegul (kernel) | Alex (userspace, rezultate, raport) |
|---|---|---|
| **până la 12:30** | începe A: `recvfrom`/`read` exit → citește `PacketData`, latență în kernel, ringbuf | commit pentru modul launch, merge pe `main`, `.gitignore` pentru `updates.log` |
| **12:30–13:30** | 🍕 | 🍕 |
| **13:30–15:30** | A: descompunere (wakeup/switch), vinovat; apoi C (`bpf_enable_stats`) | consumă ringbuf-ul, B (contrafactual), formatul de diagnostic, scenariile cgroups/stress-ng, scriptul de regresie |
| **15:30** | 🔒 **feature freeze**, doar reparații | |
| **15:30–16:30** | rulările finale pe **o singură mașină** → `results/` | `REPORT.md` la rădăcină (fără „DRAFT”), grafice, secțiune pentru fiecare bonus |
| **16:30–16:50** | repetiție pentru prezentare + demo | |
| **16:50** | **predarea** (10 minute rezervă) | |

**Reguli:**
- Merge pe `main` la fiecare funcție care merge, nu la final.
- Rezultatele finale se generează o singură dată, după freeze, cu versiunea predată.
- Fiecare bonus apare în `REPORT.md`: ce face, cum a fost măsurat, un exemplu de output
  și ce arată (cerință din enunț).
- Nu scriem în `observer.bpf.c` pentru A, ci într-un fișier separat (de ex.
  `observer/blame.bpf.c` cu skeleton propriu), ca să nu ne călcăm pe picioare.

---

## 6. Ce bonusuri din enunț bifăm

| Bonus din enunț | Unde |
|---|---|
| runnable delay | A (descompunerea) |
| ring buffer pentru evenimente | A |
| latency alerts cu dovezi | A + diagnostic structurat |
| application-level metrics corelate cu kernel | A (latența mesajului din pachet) |
| measure the overhead of the observer | C |
| new scenarios (stress-ng, slow consumer) | actul 4 |
| observer features (launch, opțiuni CLI) | actul 1 |
| comparison with existing tools (strace) | verificarea |
| script care plotează rezultatele | raport |

---

## Surse

- NSight: How to diagnose nanosecond network latencies (NSDI '22): https://abelay.github.io/6828seminar/papers/haecki:nsight.pdf
- netstacklat, Waiting at the front door (arXiv 2606.02057): https://arxiv.org/html/2606.02057v1
- Red Hat, Boosting speed with eBPF and netstacklat: https://developers.redhat.com/articles/2026/04/29/boosting-speed-use-ebpf-and-netstacklat-troubleshoot-latency
- PeeR (OSDI '26): https://www.usenix.org/system/files/osdi26-carin.pdf
- Characterizing In-Kernel Observability of Latency-Sensitive Request-level Metrics with eBPF: https://par.nsf.gov/servlets/purl/10545129
- eBPF performance interference metrics (arXiv 2505.13160): https://arxiv.org/html/2505.13160v1
- Interference diagnosis with eBPF scheduler metrics (arXiv 2601.12106): https://arxiv.org/pdf/2601.12106
- Linux kernel, CPU Isolation: https://docs.kernel.org/admin-guide/cpu-isolation.html
- osnoise tracer: https://kernel.org/doc/Documentation/trace/osnoise-tracer.rst
- LatencyScope: https://pypi.org/project/latencyscope/
