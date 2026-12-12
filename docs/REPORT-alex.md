# REPORT (Alex) — a doua rulare completă, comparată cu rularea lui Robert

Rulare completă cu `run.sh` pe toate cele 18 combinații (3 workload-uri × shm/unix/net × consumer/producer),
12 dec 2026. Fișierele brute sunt în `results-alex/` (în repo, lângă `results/`). Pentru Robert sunt luate din commit-ul
`1364f87` („First results”), `results/*.json`. Totalurile sunt sume pe toate sample-urile unei rulări,
calculate la fel pentru amândoi.

## Mediu

| | Robert | Alex |
| --- | --- | --- |
| Kernel | 7.0.0-1007-vmware | 7.0.0-44-generic |
| Mașină | VMware guest, 20 CPU | bare metal, AMD Ryzen 7 7735HS, 16 CPU |
| Disc | disc virtual VMware | NVMe SK hynix |
| Clocksource | (TSC, probabil) | **hpet**: kernelul a marcat TSC instabil la boot (`check_tsc_sync_source failed`) |
| libbpf / Bazel | 1.6.3 / 9.3.3 | 1.6.3 / 9.3.3 |

Codul e identic (commit-ul `a9ed346`). Diferențele de mai jos vin din mediu.

## Rezultate — Consumer

Format: `sample-uri / syscall-uri / erori / unmatched | <10us <100us <1ms <10ms >=10ms`

| Workload | IPC | Robert | Alex |
| --- | --- | --- | --- |
| market-data | shm/unix/net | 0 sample-uri (fișierele lipsesc) | 0 sample-uri (`No such process`) |
| cpu-intensive | shm | 68 / 8 / 1 / 0 \| 6 1 1 0 0 | 103 / 8 / 1 / 0 \| 5 2 1 0 0 |
| cpu-intensive | unix | 17 / 15 / 1 / 1 \| 6 9 0 0 0 | 25 / 15 / 1 / 1 \| 4 11 0 0 0 |
| cpu-intensive | net | 9 / 9990 / 1 / 0 \| 9986 4 0 0 0 | 15 / 9991 / 1 / 0 \| 9896 95 0 0 0 |
| io-intensive | shm | 12 / 30013 / 0 / 1 \| 13895 6116 1005 **8997** 0 | 6 / **39799** / 0 / 0 \| 19725 10115 **9952** 7 0 |
| io-intensive | unix | 11 / 30043 / 0 / 1 \| 13924 6125 1356 **8638** 0 | 6 / **39846** / 0 / 1 \| 19511 10380 **9939** 16 0 |
| io-intensive | net | 11 / 30046 / 0 / 0 \| 14121 5930 1116 **8879** 0 | 6 / **39784** / 0 / 1 \| 18988 10859 **9919** 18 0 |

## Rezultate — Producer

| Workload | IPC | Robert | Alex |
| --- | --- | --- | --- |
| market-data | shm/unix/net | 0 sample-uri | 0 sample-uri |
| cpu-intensive | shm | 68 / 7 / 1 / 0 \| 5 2 0 0 0 | 90 / 7 / 1 / 0 \| 4 3 0 0 0 |
| cpu-intensive | unix | 8 / 15 / 0 / 0 \| 4 11 0 0 0 | 14 / 15 / 0 / 0 \| 4 11 0 0 0 |
| cpu-intensive | net | 8 / 9986 / 0 / 0 \| 9985 1 0 0 0 | 14 / 9987 / 0 / 0 \| 9897 90 0 0 0 |
| io-intensive | shm | 11 / 19883 / 6 / 0 \| 9941 49 744 **9149** 0 | 5 / **29584** / 2 / 1 \| 19645 115 **9799** 25 0 |
| io-intensive | unix | 11 / 9814 / 0 / 1 \| 9747 21 0 0 46 | 5 / **19534** / 0 / 1 \| 19408 81 0 0 45 |
| io-intensive | net | 1 / 0 / 0 / 0 \| 0 0 0 0 0 | 1 / **6927** / 0 / 0 \| 6876 51 0 0 0 |

## Ce se potrivește

- **cpu-intensive: numărul de syscall-uri e practic identic** (8/15/9990 la consumer, 7/15/9986 la producer).
  Concluziile lui Robert la Q1/Q2 se confirmă: `net` face un `send`/`recv` per valoare, `unix` trimite
  în loturi cu `writev`/`readv` (15 apeluri), iar `shm` face busy-polling (8 apeluri în tot runul,
  doar setup și teardown).
- **market-data nu se poate observa cu `run.sh` așa cum e**, la amândoi: 100 de update-uri, ~5 ms,
  iar procesul moare înainte ca observer-ul (sudo + încărcarea BPF) să ajungă la `pidfd_open`.
- Erorile izolate (1 per run la cpu-intensive) și `unmatched_exits` de 0–1 apar la fel.
- io-intensive/unix producer: ~45 de apeluri `>=10ms` la amândoi (producer-ul se blochează pe
  buffer-ul plin al socket-ului).

## Ce diferă și de ce

### 1. io-intensive: +1 syscall per mesaj la Alex (din `clock_gettime`, nu din IPC)

Consumer-ii fac ~39 800 de syscall-uri la mine față de ~30 000 la Robert, adică 4 per update în loc de 3.
Producer-ii unix fac 19 534 față de 9 814 (2 per mesaj în loc de 1), iar producer-ul shm 29 584 față de 19 883.

Workload-urile io-intensive apelează `clock_gettime(CLOCK_MONOTONIC)` la fiecare mesaj (timestamp
la trimitere și la primire). În mod normal apelul trece prin **vDSO** și nu intră în kernel. Pe mașina mea,
kernelul a dezactivat TSC la boot și folosește **clocksource hpet**. HPET nu poate fi citit din vDSO,
așa că fiecare `clock_gettime` devine un syscall real. Pe VM-ul lui Robert vDSO funcționează și
apelurile nu apar deloc.

Verificare: un program de test care apelează `clock_gettime(CLOCK_MONOTONIC)` de 1 000 de ori, rulat
cu `strace -c` pe mașina mea, arată **1 000 de syscall-uri `clock_gettime`** (~10 us fiecare).
Cu vDSO funcțional ar fi arătat 0.

Concluzie pentru raport: **numărul de syscall-uri nu depinde doar de cod și de mecanismul IPC, ci și de
configurația kernelului/hardware-ului.** Pentru același binar, `CLOCK_MONOTONIC` costă 0 sau 1 syscall,
în funcție de clocksource. Apelurile astea sunt rapide (intră în `<10us`), deci umflă numărul total de
apeluri, dar nu și coada histogramei.

### 2. io-intensive: `fsync` cade în `<1ms` la Alex, în `<10ms` la Robert

La Robert, ~8 600–9 000 de apeluri per consumer sunt în bucket-ul `<10ms`. La mine, același număr
(~9 900–9 950, adică câte unul per update) e în `<1ms`, iar `<10ms` are doar 7–18 apeluri.
E `fsync`-ul, singurul apel comun tuturor variantelor și făcut o dată per update. Pe NVMe-ul fizic durează
sub 1 ms, pe discul virtual VMware câteva ms. Asta confirmă ipoteza lui Robert de la Q3:
bucket-ul lent din io-intensive măsoară discul, nu IPC-ul.

Același efect apare la producer-ul io-intensive/shm: la Robert, ~9 150 de `futex`-uri așteaptă în `<10ms`
(producer-ul așteaptă după consumer, care e limitat de `fsync`). La mine sunt ~9 800 în `<1ms`, pentru
că și consumer-ul e mai rapid.

Durata: la Robert io-intensive durează ~11 s (11–12 sample-uri), la mine ~5–6 s. Discul e
mai rapid, deci tot pipeline-ul e mai rapid.

### 3. io-intensive/net producer: Robert 0, Alex 6 927 de syscall-uri

La amândoi, producer-ul `net` e prins doar într-un singur sample (procesul trimite totul în buffer-ele
TCP de loopback și iese). La Robert observer-ul s-a atașat după ce producer-ul își terminase treaba.
La mine s-a atașat în timpul trimiterii și a prins ~6 900 de apeluri din cele ~20 000 așteptate
(2 per mesaj). E o cursă de timing din `run.sh`, nu o diferență reală. Ipoteza lui Robert
(„buffer-ele TCP absorb toate mesajele, producer-ul termină înainte de atașare”) se confirmă parțial:
producer-ul chiar termină repede, dar nu instantaneu.

### 4. cpu-intensive: mai lent la mine, mai multe apeluri în `<100us`

Am mai multe sample-uri decât Robert (shm 103 față de 68, unix 25 față de 17, net 15 față de 9), deci
runuri cu ~50 % mai lungi. Pentru Collatz single-thread, un Ryzen de laptop e mai lent decât host-ul
lui Robert. La `net`, ~90–95 de apeluri trec în `<100us` (față de 1–4 la el), plauzibil din cauza
preemptării sau a schimbărilor de frecvență pe laptop. Numărul total de apeluri rămâne același.

## Limitări comune ale metodologiei

- `run.sh` atașează observer-ul **după** pornirea țintei: se pierde începutul fiecărui run
  (de aici `unmatched_exits` și primele sample-uri cu 0), iar procesele foarte scurte (market-data,
  io net producer) nu sunt observate deloc sau sunt observate parțial.
- Fix propus: pornim ținta oprită (`kill -STOP` imediat după fork), atașăm observer-ul, așteptăm
  mesajul „Watching PID” și apoi dăm `kill -CONT`. Workload-urile nu se modifică, se schimbă doar
  scriptul de rulare.
- Fără o defalcare pe syscall (de ex. un map indexat după syscall ID), atribuirea apelurilor
  (`clock_gettime`, `fsync`, `futex`) rămâne o deducție din cod și din histograme. Ar fi un bonus bun.
