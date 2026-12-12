# Faza 1: metrici de scheduler

Ce s-a adăugat în observer în Faza 1 din [PLAN.md](PLAN.md), cum funcționează, cum a fost verificat și ce arată pe workload-uri. Faza se sprijină pe fundația din [FAZA0.md](FAZA0.md): map-ul `threads` (stare per thread), slot-urile de statistici per proces și iteratorul `iter/task`.

Faza 1 acoperă 5 dintre metricile de kernel din lista de bonus (`observer/README.md` §1, §3, §5, §6, §7):

| Metrică din `observer/README.md` | Chei JSON | Pas |
|---|---|---|
| §1 CPU time | `cpu_time_ms`, `cpu_percent` | 1.1 |
| §3 Context switches | `context_switches`, `voluntary_context_switches`, `involuntary_context_switches` | 1.2 |
| §7 CPU migrations | `cpu_migrations` | 1.3 |
| §5 CPU runnable delay | `runnable_delay_ms`, `runnable_delay_histogram_us` | 1.4 |
| §6 Off-CPU time | `off_cpu_time_ms`, `off_cpu_blocked_ms`, `off_cpu_runnable_ms`, `off_cpu_histogram_us` | 1.5 |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| teste | `testloads/spin`, `testloads/sleeper` și `selfstat.h` (contabilitatea kernelului, pentru comparație) | `spin and sleeper test programs` |
| 1.1–1.5 | `sched.bpf.h`, câmpurile noi din `proc_stats` / `thread_state` / `task_rec`, corecția pentru intervalele în curs, cheile JSON | `scheduler metrics: cpu time, context switches, migrations, runnable and off-cpu time` |
| 1.6 | `scripts/validate-sched.py`, tabel de scheduler în `summarize.py`, rezultate refăcute pentru `cpu-intensive` și `market-data-long` | `scheduler validation script and summary table` |
| — | acest fișier, `CLAUDE.md` | `docs for Phase 1` |

Pașii 1.1–1.5 sunt într-un singur commit: toate metricile se calculează în aceleași două funcții (`switch_out`, `switch_in`) din același handler `sched_switch`, deci separarea ar fi produs commit-uri intermediare artificiale.

## Cum rulezi

Nu e nevoie de nicio opțiune nouă: cheile apar în fiecare linie `sample`.

```console
bazel build //observer //testloads:all
sudo ./bazel-bin/observer/observer PID                                # proces existent
sudo ./bazel-bin/observer/observer -- ./bazel-bin/testloads/spin 2 5  # de la prima instrucțiune
sudo scripts/validate-sched.py                                        # comparația cu kernelul
scripts/summarize.py                                                  # include tabelul de scheduler
```

## Cum funcționează

### Programe BPF

Toate sunt în `observer/sched.bpf.h`, inclus în `observer.bpf.c`:

| Program | Tracepoint | Ce face |
|---|---|---|
| `on_switch` | `tp_btf/sched_switch(preempt, prev, next, prev_state)` | încheie felia pe CPU a lui `prev` și începe perioada lui off-CPU; încheie perioada off-CPU a lui `next` și începe felia lui pe CPU |
| `on_wakeup` | `tp_btf/sched_wakeup(p)` | un thread blocat devine runnable |
| `on_wakeup_new` | `tp_btf/sched_wakeup_new(p)` | un thread nou devine runnable pentru prima dată |
| `on_migrate` | `tp_btf/sched_migrate_task(p, dest_cpu)` | `cpu_migrations++` |

Plus două modificări în programele existente:
- `on_task_exit` creditează ultima felie pe CPU înainte să șteargă intrarea thread-ului.
- `get_thread` (intrare creată la primul syscall) pornește felia de acum: thread-ul care face syscall-ul rulează.

**De ce `tp_btf` și cheie pe `tid`.** `sched_switch`, `sched_wakeup` și `sched_migrate_task` nu rulează în contextul thread-ului despre care sunt. `bpf_get_current_pid_tgid()` ar întoarce alt task. `tp_btf` primește direct `struct task_struct *`, deci `p->pid` (tid-ul global) e la o citire distanță și e cheia map-ului `threads`. Merge identic pe x86_64 și arm64 (nu cere trampoline ca `fentry`).

**Cost pentru restul sistemului.** `sched_switch` rulează la fiecare comutare din sistem. Pentru task-urile neobservate handler-ul face doar două căutări în `threads` (una pentru `prev`, una pentru `next`), fără nicio scriere. Handler-ele nu creează niciodată intrări: ultimul `sched_switch` de după `sched_process_exit` nu trebuie să reînvie thread-ul.

### Starea unui thread

Trei câmpuri noi în `struct thread_state`, toate timestamp-uri `bpf_ktime_get_ns()`, 0 însemnând „nu e în starea asta”:

| Câmp | Setat la | Șters la |
|---|---|---|
| `oncpu_ns` | intrarea pe CPU (`next` în `sched_switch`) | ieșirea de pe CPU |
| `offcpu_ns` | ieșirea de pe CPU | intrarea pe CPU |
| `runnable_ns` | ieșire involuntară (preemptat), `sched_wakeup`, `sched_wakeup_new` | intrarea pe CPU, ieșire voluntară |

```
             switch out                 sched_wakeup              switch in
  on CPU ─────────────► off CPU, blocat ────────────► runnable ─────────────► on CPU
    │                                                    ▲
    └──── switch out involuntar (preemptat) ─────────────┘
```

La ieșirea de pe CPU (`switch_out`):
- `cpu_ns += now - oncpu_ns`.
- Comutarea e **voluntară** dacă thread-ul a cerut să doarmă (`prev_state != TASK_RUNNING`) și nu a fost preemptat. Altfel e **involuntară** și thread-ul rămâne runnable din acest moment. E aceeași regulă ca a kernelului pentru `nvcsw` / `nivcsw`.

La intrarea pe CPU (`switch_in`):
- dacă `runnable_ns` e setat: `runnable_delay_ns += now - runnable_ns` și histograma `runnable_hist`.
- dacă `offcpu_ns` e setat: `offcpu_ns += now - offcpu_ns`, histograma `offcpu_hist`, iar partea de după `max(runnable_ns, offcpu_ns)` merge în `offcpu_runnable_ns`. Restul perioadei e partea blocată.

Un `sched_wakeup` e ignorat dacă thread-ul e încă pe CPU (trezit înainte să apuce să iasă) sau deja runnable.

### Thread-urile care existau înainte de pornire

Iteratorul `iter/task` raportează acum pentru fiecare task (`task_rec`):
- `flags`: `TASK_REC_ON_CPU` (`task->on_cpu`) sau `TASK_REC_RUNNABLE` (`__state == TASK_RUNNING` fără să fie pe CPU);
- `cpu_ns`: `se.sum_exec_runtime` (CPU consumat de thread până acum);
- `dead_cpu_ns`: `signal->sum_sched_runtime` (CPU consumat de thread-urile deja terminate ale procesului).

`add_threads()` din `targets.c` folosește asta în două feluri:
- **Starea de start.** Un thread pe CPU primește `oncpu_ns = acum`. Celelalte primesc `offcpu_ns = acum`, iar cele runnable și `runnable_ns = acum`. Fără asta, un thread care se învârte pe un CPU liber fără să fie comutat ar fi arătat 0% până la prima comutare.
- **`cpu_time_ms` cumulativ.** `base_cpu_ns` = suma `cpu_ns` a thread-urilor + `dead_cpu_ns`. `cpu_time_ms` e `base_cpu_ns` + ce a numărat observer-ul, deci e timpul de CPU al procesului de la pornirea lui, cum cere `observer/README.md`, nu doar de la atașare. Câmpul `task->__state` are alt nume înainte de 5.14 (`state`); `task_state()` alege prin CO-RE.

Procesele pornite cu `-- COMANDĂ` sau găsite cu `--tree` sunt înregistrate la `fork`, înainte să ruleze, deci pornesc de la zero, iar prima lor așteptare după `sched_wakeup_new` intră în `runnable_delay`.

### Intervalele în curs (corecția din user space)

Kernelul creditează o felie sau o așteptare doar când se termină. Un thread care se învârte 5 s fără comutare (cazul `spin` pe un CPU liber) ar fi arătat 0%, 0%, 0%, 0%, apoi 500%. La fel, un thread blocat 5 s ar fi apărut cu tot off-CPU-ul în ultimul eșantion.

La fiecare eșantion, `targets_add_inflight()` parcurge map-ul `threads` și adaugă la totalurile procesului ce e în curs:
- thread pe CPU: `now - oncpu_ns` la `cpu_ns`;
- thread off-CPU: `now - offcpu_ns` la `offcpu_ns` (și partea runnable la `offcpu_runnable_ns`), iar `now - runnable_ns` la `runnable_delay_ns`.

Ceasul e `CLOCK_MONOTONIC`, același cu `bpf_ktime_get_ns()`. Două detalii păstrează totalurile monotone:
1. Contoarele din kernel se citesc **înainte** de `threads`, iar `now` se ia **înainte** de fiecare citire a intrării. O stare văzută în intrare era încă în curs la `now`, deci kernelul va credita mai târziu cel puțin cât s-a estimat.
2. În `sample()` (`main.c`), dacă un contor citit e mai mic decât valoarea de la eșantionul anterior (o estimare încă neajunsă din urmă, sau o intrare citită pe jumătate actualizată), delta e 0 și se păstrează valoarea veche. Nimic nu se numără de două ori și nicio diferență nu devine negativă.

Histogramele conțin doar perioadele încheiate.

## Ieșire

Cheile noi stau în linia `sample`, după cheile cerute de enunț și înainte de `dropped_events`. Toate sunt pe interval, cu excepția lui `cpu_time_ms`, care e cumulativ. Histogramele folosesc limitele din `meta.latency_histogram_bounds_us` (`<1us, <10us, <100us, <1ms, <10ms, <100ms, <1s, >=1s`).

| Cheie | Ce e |
|---|---|
| `cpu_time_ms` | timp de CPU cumulativ al procesului (toate thread-urile), de la pornirea lui |
| `cpu_percent` | `Δcpu_time / Δtimp real * 100`; poate depăși 100 la procese cu mai multe thread-uri |
| `context_switches` | ieșiri de pe CPU ale thread-urilor procesului = voluntare + involuntare |
| `voluntary_context_switches` | thread-ul a cedat CPU-ul (somn, lock, I/O) |
| `involuntary_context_switches` | thread-ul a fost preemptat cât încă avea de lucru |
| `cpu_migrations` | mutări ale unui thread pe alt CPU |
| `runnable_delay_ms`, `runnable_delay_histogram_us` | timp gata de rulare, dar fără CPU; histograma are câte o intrare pe așteptare |
| `off_cpu_time_ms`, `off_cpu_histogram_us` | timp între ieșirea de pe CPU și revenire; histograma are câte o intrare pe perioadă |
| `off_cpu_blocked_ms` | partea din off-CPU în care thread-ul aștepta un eveniment sau o resursă |
| `off_cpu_runnable_ms` | partea din off-CPU în care thread-ul aștepta un CPU |

Exemplu: două thread-uri `spin` fixate pe același CPU (`observer -- taskset -c 9 testloads/spin 2 3`), al doilea eșantion:

```json
{"timestamp":1797075503,"event":"sample","pid":587688,"comm":"spin","interval_ms":999,"syscall_count":0,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[0,0,0,0,0],"cpu_time_ms":1999.414,"cpu_percent":100.0,"context_switches":333,"voluntary_context_switches":0,"involuntary_context_switches":333,"cpu_migrations":0,"runnable_delay_ms":999.246,"runnable_delay_histogram_us":[0,0,0,0,333,0,0,0],"off_cpu_time_ms":1998.495,"off_cpu_blocked_ms":999.249,"off_cpu_runnable_ms":999.246,"off_cpu_histogram_us":[0,0,0,0,333,0,0,0],"dropped_events":0}
```

Ce arată: cele două thread-uri își împart un CPU (100% în total). Fiecare e preemptat la ~3 ms (333 de comutări involuntare pe secundă, toate așteptările în găleata `<10ms`) și stă ~500 ms/s runnable. Cele 999 ms „blocate” sunt ale thread-ului principal, care așteaptă în `pthread_join`.

Exemplu: `sleeper 10` (doarme 10 ms în buclă):

```json
{"timestamp":1797075507,"event":"sample","pid":588134,"comm":"sleeper","interval_ms":998,"syscall_count":97,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[0,0,0,0,97],"cpu_time_ms":7.016,"cpu_percent":0.0,"context_switches":97,"voluntary_context_switches":97,"involuntary_context_switches":0,"cpu_migrations":15,"runnable_delay_ms":0.269,"runnable_delay_histogram_us":[0,95,2,0,0,0,0,0],"off_cpu_time_ms":997.613,"off_cpu_blocked_ms":997.344,"off_cpu_runnable_ms":0.269,"off_cpu_histogram_us":[0,0,0,0,0,97,0,0],"dropped_events":0}
```

Ce arată: un `nanosleep` = un syscall `>=10ms` = o comutare voluntară = o perioadă off-CPU în găleata `<100ms`. După fiecare trezire, thread-ul așteaptă un CPU câteva microsecunde (găleata `<10us`).

## Verificare

### Metoda

`perf stat` și `strace` nu se pot folosi în mediul de aici (vezi [FAZA0.md](FAZA0.md#observații-despre-mediul-de-test)). Ca referință independentă am folosit contabilitatea proprie a kernelului: fiecare program de test citește la final, pentru fiecare thread, `/proc/thread-self/schedstat` (timp pe CPU, timp de așteptare în coada de rulare) și `/proc/thread-self/sched` (`nr_voluntary_switches`, `nr_involuntary_switches`, `se.nr_migrations`). Apoi afișează totalul pe stderr (`testloads/selfstat.h`). Doar testul citește `/proc`, observer-ul nu.

`scripts/validate-sched.py` rulează fiecare test sub observer în modul spawn, deci observer-ul vede toată viața procesului, la fel ca `schedstat`. Apoi verifică trei lucruri:
1. totalurile observer-ului față de ale kernelului, cu toleranțe mici;
2. forma așteptată pe intervalele întregi (de exemplu `cpu_percent` ≈ 100 × numărul de thread-uri);
3. identitatea `(timp CPU + off-CPU) / interval = numărul de thread-uri`: în fiecare moment, un thread e fie pe CPU, fie în afara lui.

### Rezultat (`scripts/validate-sched.py 4`, 38/38 verificări trec)

| test | metrică | observer | kernel | ok |
|---|---|---:|---:|:-:|
| spin 1 thread | cpu_time_ms | 4010.805 | 4007.763 | yes |
| spin 1 thread | voluntary_context_switches | 9 | 9 | yes |
| spin 1 thread | involuntary_context_switches | 6 | 6 | yes |
| spin 1 thread | cpu_migrations | 6 | 6 | yes |
| spin 1 thread | runnable_delay_ms | 6.640 | 6.537 | yes |
| spin 1 thread | cpu_percent per interval | 100.0 | 97..101 | yes |
| spin 1 thread | (cpu + off-cpu) / interval | 2.000 | 2 threads | yes |
| spin 2 threads | cpu_time_ms | 8007.707 | 8003.141 | yes |
| spin 2 threads | voluntary / involuntary | 74 / 4 | 74 / 4 | yes |
| spin 2 threads | cpu_migrations | 4 | 4 | yes |
| spin 2 threads | cpu_percent per interval | 200.0 | 195..201 | yes |
| spin 2 threads pe 1 CPU | cpu_time_ms | 4019.373 | 4015.969 | yes |
| spin 2 threads pe 1 CPU | involuntary_context_switches | 1345 | 1344 | yes |
| spin 2 threads pe 1 CPU | runnable_delay_ms | 4006.926 | 4006.414 | yes |
| spin 2 threads pe 1 CPU | runnable_delay_ms per interval | 999.8 | 900..1010 | yes |
| spin 2 threads pe 1 CPU | cpu_percent per interval | 100.0 | 95..101 | yes |
| sleeper 10 ms | cpu_time_ms | 10.970 | 9.476 | yes |
| sleeper 10 ms | voluntary_context_switches | 397 | 397 | yes |
| sleeper 10 ms | cpu_migrations | 51 | 51 | yes |
| sleeper 10 ms | runnable_delay_ms | 5.319 | 4.442 | yes |
| sleeper 10 ms | voluntary per interval | 96.7 | 80..101 | yes |
| sleeper 10 ms | (cpu + off-cpu) / interval | 0.999 | 1 thread | yes |
| sleeper 10 ms + 2 ms work | cpu_time_ms | 635.587 | 633.141 | yes |
| sleeper 10 ms + 2 ms work | cpu_percent per interval | 15.7 | 14..18 | yes |

(Tabel prescurtat; scriptul afișează toate rândurile.)

Ce reiese:
- **Comutările și migrările sunt identice** cu ale kernelului (o singură diferență de 1 din 1344, comutarea de la ieșire).
- **Timpul de CPU diferă cu 1,5–5 ms în plus** la observer: testul își citește cifrele chiar înainte de `exit`, iar observer-ul mai numără ieșirea propriu-zisă.
- **`runnable_delay` e cu câteva microsecunde pe așteptare mai mare** la `sleeper`. Kernelul pornește ceasul la punerea în coadă, observer-ul la tracepoint-ul `sched_wakeup` (puțin mai devreme sau mai târziu, în funcție de calea de trezire). Pe 400 de treziri face ~1 ms.

### Atașarea la un proces care rulează deja

`spin 1 6` și `sleeper 10 6`, observer pornit după 2 s cu `-d 3`:

```
pid     comm     cpu_time_ms  cpu_percent  voluntary  off_cpu_time_ms
540802  spin        3058.856        100.1          0         1001.39   (thread-ul principal, în join)
540804  sleeper       11.083          0.0         97         1001.052
540802  spin        4060.639        100.0          0         1001.783
...
```

`cpu_time_ms` pornește de la ~3000 (2 s înainte de atașare plus primul interval), nu de la 1000: valoarea de bază din `se.sum_exec_runtime` funcționează. `spin` are 100% chiar din primul eșantion, deși nu e comutat deloc: starea de start din iterator și corecția pentru intervalele în curs funcționează.

### Verifier

Instrucțiuni procesate de verifier (`-vv --log-file`):

| Program | Instrucțiuni |
|---|---:|
| `on_sys_enter` | 72 |
| `on_sys_exit` | 114 |
| `on_switch` | 422 |
| `on_wakeup`, `on_wakeup_new` | 21 |
| `on_migrate` | 24 |
| `on_fork` | 5107 |
| `on_task_exit` | 2006 |
| `on_exec` | 950 |
| `dump_tasks` | 1006 |

## Ce arată pe workload-uri

Rezultatele `cpu-intensive` și `market-data-long` au fost refăcute (`scripts/run-all.sh cpu-intensive market-data-long`, plus `./run.sh market-data-long unix both` și `./run.sh cpu-intensive shm both`). Tabelul de mai jos vine din `scripts/summarize.py` și dă ratele pe secundă de timp observat:

| workload | ipc | rol | cpu_time_ms | cpu % | voluntary/s | involuntary/s | migrations/s | runnable ms/s | blocked ms/s | syscalls/s |
|---|---|---|--:|--:|--:|--:|--:|--:|--:|--:|
| cpu-intensive | net | consumer | 6052 | 85.8 | 0 | 1 | 0.0 | 0.0 | 0 | 1421 |
| cpu-intensive | net | producer | 5498 | 90.9 | 0 | 0 | 0.0 | 0.0 | 0 | 1656 |
| cpu-intensive | shm | consumer | 52541 | 99.0 | 0 | 0 | 0.0 | 0.0 | 0 | 0 |
| cpu-intensive | shm | producer | 49267 | 99.4 | 0 | 2 | 0.0 | 0.0 | 0 | 0 |
| cpu-intensive | unix | consumer | 5757 | 52.2 | 0 | 0 | 0.0 | 0.0 | 451 | 2 |
| cpu-intensive | unix | producer | 5118 | 84.3 | 0 | 0 | 0.0 | 0.0 | 0 | 3 |
| market-data-long | net | consumer | 1252 | 61.0 | 342 | 0 | 1.0 | 0.7 | 41 | 1464418 |
| market-data-long | net | producer | 1409 | 68.3 | 93 | 8 | 1.0 | 0.1 | 3 | 1461303 |
| market-data-long | shm | consumer | 866 | 81.3 | 1230 | 0 | 1.0 | 2.9 | 28 | 1104239 |
| market-data-long | shm | producer | 881 | 83.5 | 3746 | 6 | 0.0 | 6.3 | 38 | 972523 |
| market-data-long | unix | consumer | 1955 | 95.9 | 140 | 0 | 6.5 | 0.4 | 8 | 1484875 |
| market-data-long | unix | producer | 2044 | 66.8 | 70 | 19 | 27.3 | 3.1 | 7 | 994726 |

Ultimul eșantion al unui proces care iese acoperă doar o parte din interval, așa că la rulările scurte (2–3 eșantioane) mediile `cpu %` ies puțin mai mici decât în realitate.

Observații:
- **`cpu-intensive` cu `shm` stă tot timpul pe CPU (99%), fără niciun syscall și fără nicio comutare voluntară.** Consumer-ul verifică în buclă `produced_count > consumed_count` sub un `pthread_mutex` din memoria partajată. Mutex-ul nu e aproape niciodată disputat, deci se ia și se eliberează în user space (fără `futex`). Procesul nu cedează niciodată CPU-ul: e așteptare activă. Cele 1–2 comutări involuntare pe secundă sunt preempțiuni rare, posibile pentru că mașina are 10 CPU-uri.
- **`cpu-intensive` cu `unix`: consumer-ul e 52% pe CPU și 45% blocat.** Așteaptă în `recv` datele producer-ului, iar CPU + blocat ≈ intervalul. Metricile de scheduler arată ce syscall-urile singure nu arată: cu doar 2 syscall-uri pe secundă, aproape jumătate din timp e petrecut în ele.
- **`market-data-long` cu `shm` are cele mai multe comutări voluntare (1230/s la consumer, 3746/s la producer), deși are mai puține syscall-uri decât `unix` și `net`.** Ambele procese folosesc `pthread_cond_wait` / `pthread_cond_signal` pe un buffer limitat. Când buffer-ul e gol sau plin, unul dintre procese doarme în `futex` și e trezit de celălalt. Perioadele off-CPU sunt scurte: histograma consumer-ului `[0,638,573,18,1,0,0,0]` are aproape totul sub 1 ms, adică fiecare proces așteaptă puțin după celălalt.
- **`runnable_delay` e mic peste tot (sub 7 ms/s).** Mașina are CPU-uri libere, deci nimeni nu așteaptă după procesor. Scenariul `cpu-load` din pasul 5.1 (workload + încărcare externă) e cel care ar trebui să-l facă vizibil.
- **Producer-ul `unix` migrează de ~27 de ori pe secundă,** iar consumer-ul are 140 de comutări voluntare pe secundă. Producer-ul e trezit pe ce CPU e liber când consumer-ul golește buffer-ul socket-ului.

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| Validare cu `perf stat -e task-clock,context-switches,cpu-migrations` | validare față de `/proc/thread-self/schedstat` și `sched`, citite de programele de test | `perf` nu se potrivește cu kernelul din container; contabilitatea kernelului e aceeași sursă din care citește și `perf` pentru aceste evenimente software |
| `scripts/validate.sh` | `scripts/validate-sched.py` | parsarea JSON și toleranțele sunt mai simple în Python; numele lasă loc altor validări în fazele următoare |
| Un commit pe pas (1.1–1.5) | un singur commit pentru metrici | toate se calculează în același handler; vezi „Pași și commit-uri” |
| Corecția pentru intervalele în curs doar pentru CPU | și pentru off-CPU și runnable delay | fără ea, identitatea `cpu + off-cpu = interval` nu ar fi ținut pe eșantioane, iar un thread blocat secunde întregi ar fi apărut tot în ultimul eșantion |
| — | `cpu_time_ms` include CPU-ul de dinainte de atașare (`se.sum_exec_runtime`, `signal->sum_sched_runtime`, citite de iterator) | `observer/README.md` cere timpul cumulativ al procesului |
| — | `off_cpu_blocked_ms` / `off_cpu_runnable_ms` | `observer/README.md` §6 cere să se folosească starea thread-ului ca să se distingă așteptarea după CPU de așteptarea după o resursă |
| Secțiunea „Scheduler” în `REPORT.md` | acest fișier | `REPORT.md` nu există încă; secțiunile de aici se pot muta acolo |

## Limite cunoscute

- **Primul interval după atașare** pornește de la starea dată de iterator. Un thread care iese de pe CPU chiar între iterare și crearea intrării lui pierde o felie de câteva microsecunde.
- **`runnable_delay_ms` poate ieși peste `run_delay` al kernelului cu câțiva µs la fiecare trezire:** kernelul nu numără așteptarea când trezirea face CPU-ul să replanifice imediat. Constatat și explicat în Faza 6 ([FAZA6.md](FAZA6.md)); `scripts/validate-sched.py` acceptă de atunci această diferență.
- **`runnable_delay_ms` și `off_cpu_runnable_ms` nu sunt identice.** Prima include și prima așteptare a unui thread nou (după `sched_wakeup_new`), care nu e precedată de o perioadă off-CPU.
- **Corecția pentru intervalele în curs citește o intrare `thread_state` fără blocare.** Dacă intrarea e actualizată chiar atunci, un interval poate primi o estimare puțin prea mare. Următorul raportează 0 până când contorul din kernel ajunge din urmă, fără numărare dublă.
- **Histogramele conțin doar perioadele încheiate.** Un somn de 5 s apare în `off_cpu_time_ms` pe fiecare eșantion, dar în `off_cpu_histogram_us` o singură dată, la final.
- **Timpul off-CPU nu spune pe ce resursă se așteaptă.** Corelarea cu syscall-ul în curs vine în pașii 2.3 (dovezi de planificare în syscall-urile lente) și 2.5 (stive).
- **Overhead-ul lui `sched_switch` asupra întregului sistem** (două căutări în hash pe comutare) nu e încă măsurat: e pasul 3.3.
- **Cifrele vin din containerul emulat** (x86_64 pe Apple Silicon). Rularea pe VM-ul de curs (pasul 6.3) rămâne de făcut.
