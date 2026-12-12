# Plan de implementare: tot bonusul pentru eBPF Observer

## Context

TODO 1–6 sunt gata (`observer/observer.bpf.c`, `observer/main.c`, `observer/observer.h`), cu filtrare pe un singur `target_tgid` prin `bpf_get_ns_current_pid_tgid`. Bonusul valorează maximum 30 de puncte și cere ca fiecare funcționalitate să fie documentată în `REPORT.md` (ce face, cum a fost măsurată, exemplu de output, ce arată). Planul de mai jos acoperă toată lista oficială, în pași mici, ordonați astfel încât ce e făcut la orice moment să fie partea cu cea mai mare valoare. Nu se scrie cod până la aprobarea planului.

## Ce am găsit în cod și în mediu și schimbă recomandările

1. **`REPORT.md` nu există, iar în `results/` sunt doar 2 fișiere.** Analiza obligatorie valorează 30 de puncte, cât tot bonusul. Am pus-o ca Faza P, înaintea oricărui bonus.
2. **Cheia pentru starea per thread: `tid`, nu `(tgid, tid)`.** `sched_switch`, `sched_wakeup` și `sched_migrate_task` nu rulează în contextul thread-ului vizat, deci identificatorul sigur e `tid` (unic global). `tgid` stă în valoare. Statisticile per proces rămân pe cheia `tgid`.
3. **`is_target()` actual nu poate fi folosit în programele de scheduler.** `bpf_get_ns_current_pid_tgid` funcționează doar pentru `current`. Mediul de aici este un container (kernel `7.0.14-linuxkit`, PID namespace propriu), deci PID-ul din `argv` trebuie tradus o singură dată în `tgid` global și pus într-un map `targets`. Traducerea se face cu un program `iter/task` (CO-RE pe `task->thread_pid`, câmp care există în BTF-ul de aici). `bpf_task_from_vpid` nu apare în BTF, deci nu mă bazez pe el.
4. **Tracepoint-urile `exceptions:page_fault_user/kernel` lipsesc** în kernelul de aici (deși e x86_64) și istoric nu există pe arm64. Page faults se măsoară cu `fentry/fexit` pe `handle_mm_fault`, cu `kprobe/kretprobe` ca rezervă.
5. **Pentru scheduler recomand `tp_btf/*` în loc de `tracepoint/sched/*`.** Sunt aceleași tracepoint-uri, dar primesc `struct task_struct *`, deci am `tgid` direct. Merg la fel pe x86_64 și arm64 (nu folosesc trampoline). Syscall-urile rămân pe `tracepoint/raw_syscalls/*`.
6. **Mașina de aici este x86_64**, nu arm64. Planul rămâne portabil: numerele de syscall nu se scriu niciodată în BPF, ci vin din user space (vezi 2.1 și 4.3).
7. **`market-data` original durează ~30 ms**, deci un observer atașat după pornire nu prinde nimic. Un mod „pornește comanda sub observare” (`observer -- cmd`) rezolvă asta fără modificarea workload-ului. L-am urcat de la NICE la SHOULD (pasul 0.10).
8. **Lipsesc `bpftrace`, `stress-ng` și `matplotlib`** (există `strace`, `perf`, `bpftool`, `clang`). Se instalează în pașii care le folosesc.
9. **Un singur fișier de ieșire, cu linii de tipuri diferite**, deosebite prin cheia `event` (formatul din `observer/README.md`). Cheile cerute de enunț (`timestamp`, `pid`, `syscall_count`, `syscall_errors`, `unmatched_exits`, `start_failures`, `syscall_duration_histogram`) rămân neschimbate în linia `sample`.
10. Există modificări necomise (`results/market-data-long-unix-consumer.json`, `scripts/`). Se comit înainte de Faza 0.

## Arhitectura țintă (stabilită în Faza 0)

**`observer/observer.h`** (partajat kernel/user, toate câmpurile `__u64`, fără padding):
- `struct proc_stats`: contoare cumulative per proces, grupate pe secțiuni (syscall, sched, mem, io, diag). `stats_add`/`stats_sub` devin generice (parcurg structura ca tablou de `__u64`, cu `_Static_assert(sizeof % 8 == 0)`), deci un câmp nou cere doar struct + BPF + `print_sample`.
- `struct thread_state`: `tgid`, `sc_enter_ns`, `sc_nr`, `sc_fd`, `oncpu_ns`, `offcpu_ns`, `runnable_ns`, acumulatoare pe syscall-ul curent (`sc_runq_ns`, `sc_blocked_ns`, `sc_switches`), `pf_enter_ns`.
- `struct event`: antet (`ts_ns`, `type`, `tgid`, `tid`, `cpu`) plus payload per tip.
- Două familii de histograme: `SYSCALL_HIST_BUCKETS = 5` rămâne pentru cheia cerută; `LAT_BUCKETS = 8` (`<1us, <10us, <100us, <1ms, <10ms, <100ms, <1s, >=1s`) pentru toate cheile noi `*_histogram_us`.

**Map-uri:**

| Map | Tip | Cheie → valoare | Introdus în |
|---|---|---|---|
| `targets` | HASH (64) | `tgid` global → `{ns_tgid, flags, comm}` | 0.5 |
| `proc_stats` | PERCPU_HASH (64) | `tgid` → `struct proc_stats` | 0.5 |
| `threads` | HASH (16384) | `tid` → `struct thread_state` (înlocuiește `syscall_start`) | 0.6 |
| `events` | RINGBUF (1 MiB) | `struct event` | 0.7 |
| `sc_stats` | PERCPU_HASH (4096) | `{tgid, nr}` → `{count, errors, total_ns, max_ns}` | 2.1 |
| `io_class` | ARRAY (512) | `nr` → clasă I/O, completat din user space | 4.3 |
| `fd_stats` | LRU_HASH (4096) | `{tgid, fd}` → tip, inode, bytes, ops | 4.4 |
| `rq_start` | HASH (8192) | `struct request *` → `{ts, tgid}` | 4.5 |

**Reguli pentru BPF:** structurile mari nu stau niciodată pe stivă (lookup în map sau `bpf_ringbuf_reserve`). Handler-ele de scheduler fac doar `lookup` în `threads`, nu creează intrări (altfel ultimul `sched_switch` de după `sched_process_exit` ar reînvia thread-ul). Pragurile modificabile la rulare stau în `.bss`, configurația fixă în `.rodata`.

**User space:** `main.c` se împarte în `main.c` (bucla), `cli.c`, `log.c`, `output.c` (JSON), `targets.c`, `events.c`, toate cu `obs.h`. BPF rămâne un singur obiect: `observer.bpf.c` include fragmente `sched.bpf.h`, `syscall.bpf.h`, `mem.bpf.h`, `io.bpf.h`, `events.bpf.h` (toate adăugate în `srcs` din `observer/BUILD.bazel`).

**Schema JSON v2** (JSONL, o linie = un obiect):
- `{"event":"meta","schema_version":2,"interval_ms":1000,"latency_bounds_us":[...],"arch":"x86_64","kernel":"...","targets":[...]}`: o dată, la început.
- `{"timestamp":...,"event":"sample","pid":...,"comm":"...", ...}`: una pe interval, pe proces.
- Evenimente individuale: `thread_start`, `thread_exit`, `process_start`, `process_exit`, `slow_syscall`, `latency_alert`, `block_device`, `observer_stats`.

**Graful de dependențe al Fazei 0:** `0.1 → 0.2 → 0.3` (user space) și `0.4 → 0.5 → 0.6 → 0.7 → 0.8` (date). 0.9 și 0.10 depind de ambele lanțuri. Faza 1 depinde de 0.6. Evenimentele din Fazele 2 și 5 depind de 0.7. Tot ce e „per proces” depinde de 0.5.

---

## Faza P: premise (nu e bonus, dar valorează mai mult)

**P.1 [MUST] Comite starea curentă.** Fișiere: `scripts/`, `results/`. Gata când `git status` e curat. Commit: `added run-all and summarize scripts`.

**P.2 [MUST] Rezultatele de bază și analiza obligatorie.** Rulează `scripts/run-all.sh`, apoi `scripts/summarize.py`. Scrie în `REPORT.md` răspunsurile la cele 3 întrebări din enunț (care IPC face cele mai multe syscall-uri, de ce diferă `shm`, cum se schimbă histograma între `cpu-intensive` și `io-intensive`). Gata când există 18 fișiere în `results/` și tabelele din raport provin din ele. Commit: `added baseline results and analysis`. Faza 6 reface aceste rezultate cu schema finală.

---

## Faza 0: fundația (deblochează tot restul; conține deja 6 puncte din lista de bonus)

**0.1 [MUST] Împarte partea de user space în module.** Fără schimbare de comportament. Fișiere: `observer/main.c`, noi `cli.c`, `log.c`, `output.c`, `obs.h`, `observer/BUILD.bazel` (surse noi; adaugă `-D__TARGET_ARCH_<arch>` derivat din `uname -m` la comanda `clang -target bpf`, necesar mai târziu pentru `PT_REGS_*`). Gata când ieșirea pe `./run.sh market-data-long unix` are aceleași chei ca înainte. Raport: nimic. Commit: `split observer user side into modules`.

**0.2 [MUST] Opțiuni de linie de comandă.** `getopt_long`: `-i/--interval MS`, `-o/--output FILE`, `-d/--duration SEC`, `-h`, PID-uri poziționale (mai multe acceptate; până la 0.5 se folosește primul). `observer PID` rămâne valid, deci `run.sh` merge neschimbat. Bucla trece de la `sleep()` la termene pe `CLOCK_MONOTONIC` (fără derivă), iar `cpu_percent` va folosi timpul real scurs. Gata când `observer -i 200 -d 3 -o /tmp/x.json PID` scrie 15 linii și iese cu 0. Raport: tabel cu opțiunile. Commit: `added command line options`.

**0.3 [MUST] Logging cu niveluri.** `log.c`: `log_err/warn/info/debug`, `-v` (repetabil), `-q`, `--log-file FILE`. Toate `fprintf(stderr)` existente trec prin el; `libbpf_set_print()` trimite mesajele libbpf în același log (debug doar la `-vv`). Stdout rămâne doar JSON. Gata când `-q` nu scrie nimic pe stderr, iar `-vv --log-file obs.log` conține log-ul de la verifier. Raport: exemplu de log. Commit: `added leveled logging and log file`.

**0.4 [MUST] Structurile din `observer.h` și schema JSON v2.** `struct syscall_stats` devine `struct proc_stats` (secțiuni goale pregătite), `stats_add`/`stats_sub` generice, `LAT_BUCKETS` și un singur `lat_bucket()` în BPF. `output.c` primește funcții mici de emitere (`json_u64`, `json_hist`). Linia `meta` plus `"event":"sample"`. `scripts/summarize.py` filtrează după `event == "sample"` și tolerează fișierele vechi. Gata când `summarize.py` dă aceleași tabele pe un fișier nou și pe unul vechi. Raport: descrierea schemei. Commit: `versioned json schema and generic stats struct`.

**0.5 [MUST] Mai multe procese: map `targets` și statistici per proces.** Program nou `SEC("iter/task")` care, pentru fiecare task, citește cu CO-RE PID-ul din namespace-ul observer-ului (`thread_pid->numbers[level]`, comparat cu `pidns_ino`) și întoarce perechi `(ns_tgid, tgid global, tid, comm)`. `targets.c` rulează iteratorul la pornire și umple `targets`. `is_target()` devine `bpf_map_lookup_elem(&targets, &tgid)`. `stats` (PERCPU_ARRAY) devine `proc_stats` (PERCPU_HASH), cu intrarea zero creată din user space. Bucla emite o linie `sample` pe proces. Rezervă dacă iteratorul e respins de verifier: învățare leneșă în `sys_enter` cu helper-ul actual. JSON: `pid` (cel din namespace) și `comm`. Gata când `observer $PROD $CONS` dă două linii pe secundă cu valori diferite, iar un PID inexistent dă eroare clară. Raport: „observarea mai multor procese”, cu exemplu. Commit: `observe several processes at once`.

**0.6 [MUST] Map `threads` (stare per thread).** Înlocuiește `syscall_start`: cheia e `tid`, valoarea e `struct thread_state`. Populat de iteratorul din 0.5 (thread-urile existente) și creat la primul `sys_enter` dacă lipsește. Șters în `sched_process_exit`. `sys_enter` salvează și `sc_nr` (`ctx->id`). Gata când contoarele sunt neschimbate față de 0.5, iar `bpftool map dump name threads` arată câte o intrare pe thread și zero după ieșirea procesului. Raport: nimic. Commit: `per-thread state map`.

**0.7 [MUST] Ring buffer și primele evenimente: `thread_start` / `thread_exit`.** Map `events`, `struct event`, contor `dropped_events` în `proc_stats` când `bpf_ringbuf_reserve` eșuează. `events.c`: `ring_buffer__new` + `ring_buffer__poll` cu timeout până la următorul termen de eșantionare (înlocuiește așteptarea din 0.2). Programe `tp_btf/sched_process_fork` (copil cu același `tgid` → `thread_start`, creează intrarea în `threads`) și `tp_btf/sched_process_exit` (`thread_exit`). Test nou: `testloads/threads.c` (pornește și oprește K thread-uri pe secundă). JSON: `{"event":"thread_start","pid":..,"tid":..,"parent_tid":..}`, `{"event":"thread_exit","pid":..,"tid":..,"lifetime_ms":..}`, plus `dropped_events` în `sample`. Gata când numărul de `thread_start` este K pe secundă, egal cu `thread_exit`, și `dropped_events` e 0. Raport: „ring buffer” și „ciclul de viață al thread-urilor”. Commit: `ring buffer events and thread lifecycle`.

**0.8 [SHOULD] Arbore de procese (`-t/--tree`).** În handler-ul de fork: părinte în `targets`, copil cu `tgid` nou și flag-ul de arbore → inserează copilul în `targets` și `proc_stats`, emite `process_start`. La ieșirea liderului de grup: `process_exit`; user space scoate ținta după ultimul eșantion. La pornire, iteratorul adaugă descendenții existenți. Test: `testloads/forker.c` sau `bash -c 'for i in 1 2 3; do sleep 1 & done; wait'`. Gata când copiii apar ca linii `sample` separate fără a fi dați în linia de comandă. Raport: exemplu cu arbore. Commit: `follow process tree`.

**0.9 [MUST] Scripturi și documentație la zi.** `run.sh`: rolul `both` (producer + consumer în același fișier) și `OBSERVER_ARGS` trecut mai departe. `scripts/run-all.sh` neschimbat ca interfață. Actualizează `CLAUDE.md` și `ARHITECTURA.md` (map-uri noi, module). Scrie secțiunea „Fundație” din `REPORT.md`. Commit: `run.sh both role, docs for new architecture`.

**0.10 [SHOULD] Mod „pornește comanda” (`observer [opt] -- cmd args`).** Fork, copilul așteaptă pe un pipe, părintele îl adaugă în `targets`, apoi copilul face `exec`. Prinde procesul de la primul syscall, deci `market-data` original (30 ms) devine observabil. Gata când `observer -- ./md-unix-consumer` raportează toate syscall-urile, cu `unmatched_exits` 0. Raport: de ce contează pentru rulări scurte. Commit: `spawn mode for short-lived workloads`.

> **Linie de tăiere 0.** Deja bifate din lista oficială: mai multe procese / arbore, logging, opțiuni CLI, ring buffer, thread lifecycle. Fără nicio metrică nouă, e un bonus parțial solid.

---

## Faza 1: metrici de scheduler

Fișiere în toată faza: `observer/sched.bpf.h`, `observer/observer.h`, `observer/output.c`. Teste noi în `testloads/` (director nou, cu `BUILD.bazel`): `spin.c` (N thread-uri în buclă), `sleeper.c` (`nanosleep` periodic).

**1.1 [MUST] Timp de CPU și utilizare.** `tp_btf/sched_switch(preempt, prev, next, prev_state)`: pentru `prev` țintă adună `now - oncpu_ns` în `cpu_ns`; pentru `next` țintă setează `oncpu_ns`. La `sched_process_exit` se creditează ultima felie. **Corecție pentru feliile în curs:** la eșantionare, user space parcurge `threads` și adaugă `now - oncpu_ns` pentru thread-urile aflate pe CPU (un consumer `cpu-intensive` poate rula secunde fără niciun switch; fără corecție ar apărea 0% urmat de 300%). JSON: `cpu_time_ms` (cumulativ), `cpu_percent`. Gata când `spin` cu 1 thread dă 99–100%, cu 2 thread-uri ~200%, `sleeper` sub 1%, iar `cpu_time_ms` diferă cu sub 2% de `perf stat -e task-clock -p PID`. Commit: `cpu time and utilization from sched_switch`.

**1.2 [MUST] Comutări de context.** În același handler: `prev_state == 0` → involuntară (preempțiune), altfel voluntară. JSON: `context_switches`, `voluntary_context_switches`, `involuntary_context_switches`. Gata când suma pe o rulare se potrivește cu `perf stat -e context-switches -p PID` (toleranță de câteva unități la atașare). Commit: `context switch counters`.

**1.3 [MUST] Migrări între CPU-uri.** `tp_btf/sched_migrate_task(p, dest_cpu)`; ținta e `p`, nu `current`. JSON: `cpu_migrations`. Gata când `taskset -c 0 spin` dă 0, iar nefixat dă valori apropiate de `perf stat -e cpu-migrations`. Commit: `cpu migrations`.

**1.4 [MUST] Întârziere runnable.** `tp_btf/sched_wakeup` și `sched_wakeup_new` setează `runnable_ns`; la preempțiune (`prev_state == 0`) îl setează `sched_switch`. Când thread-ul devine `next`: `delay = now - runnable_ns`, se adună în `runnable_delay_ns` și în histogramă. JSON: `runnable_delay_ms`, `runnable_delay_histogram_us`. Gata când două `spin` fixate pe același CPU arată fiecare ~500 ms de întârziere pe secundă, iar unul singur pe un CPU liber arată ~0. Commit: `runnable delay`.

**1.5 [MUST] Timp off-CPU, împărțit runnable / blocat.** La ieșirea de pe CPU se salvează `offcpu_ns`; la revenire `off = now - offcpu_ns`. Partea blocată = până la wakeup, partea runnable = de la wakeup până la rulare (o preempțiune e în întregime runnable). JSON: `off_cpu_time_ms`, `off_cpu_blocked_ms`, `off_cpu_runnable_ms`, `off_cpu_histogram_us`. Gata când `sleeper` e aproape integral „blocked” și, pentru un proces cu un thread, `cpu_time` + `off_cpu` pe interval ≈ intervalul (±2%). Commit: `off-cpu time split into runnable and blocked`.

**1.6 [MUST] Validare și raport.** `scripts/validate.sh`: rulează un test cunoscut sub observer și sub `perf stat`, afișează tabel de comparație. Reface `results/` pentru `cpu-intensive` și `market-data-long`. Raport, secțiunea „Scheduler”: de ce consumer-ul `shm` are multe comutări voluntare (futex), de ce `cpu-intensive` are aproape 100% CPU și puține syscall-uri. Commit: `scheduler metrics validation and report`.

> **Linie de tăiere 1.** Cu Fazele 0 și 1 sunt acoperite 5 din cele 9 metrici de kernel și 5 din 6 funcții de observer.

---

## Faza 2: statistici de syscall mai bune, alerte, stive

Fișiere: `observer/syscall.bpf.h`, `observer/events.c`, `observer/output.c`, nou `observer/syscall_names.c`.

**2.1 [MUST] Defalcare per syscall.** Map `sc_stats` cu cheia `{tgid, nr}`. Tabelul de nume se generează la build, portabil: genrule care rulează `cc -E -dM` pe `<sys/syscall.h>` și transformă `#define SYS_x n` în `syscall_names.h` (corect pe x86_64 și arm64 fără nimic scris de mână). JSON: `"syscalls":[{"name":"recvfrom","nr":45,"count":..,"errors":..,"total_us":..,"max_us":..}]`, sortate după timp total, primele K (`--per-syscall K`, implicit 8). Gata când suma `count` == `syscall_count` și numerele se potrivesc cu `strace -c -f -p PID` pe aceeași rulare cu număr fix de mesaje. Raport: tabel per IPC (`futex` la `shm`, `recvfrom`/`sendto` la sockeți, `write`/`fsync` la `io-intensive`). Commit: `per-syscall breakdown`.

**2.2 [MUST] Top N cele mai lente syscall-uri pe interval.** Prag `slow_threshold_ns` în `.bss` (`--slow-us`, implicit 1000). La `sys_exit` peste prag: eveniment `slow_syscall` în ring buffer. User space ține un top N pe interval (`--top N`, implicit 5) și îl pune în linia `sample`. Dacă apar `dropped_events`, user space dublează pragul și scrie un avertisment în log. JSON: `"slowest_syscalls":[{"name":"fsync","tid":..,"duration_us":..}]`. Gata când `sleeper` cu 50 ms are `clock_nanosleep` ~50000 µs pe primul loc și `io-intensive` are `fsync`. Commit: `top N slowest syscalls per interval`.

**2.3 [SHOULD] Dovezi de planificare în interiorul unui syscall.** `sys_enter` resetează `sc_runq_ns`, `sc_blocked_ns`, `sc_switches` din `thread_state`; handler-ele din Faza 1 le adună. Evenimentul `slow_syscall` primește `blocked_us`, `runnable_us`, `switches`. Depinde de 1.4 și 1.5. Gata când un `nanosleep` lent apare ca „blocked”, iar același test fixat pe un CPU ocupat cu `spin` arată `runnable_us` mare. Commit: `scheduling evidence for slow syscalls`.

**2.4 [SHOULD] Alerte de latență.** `--alert-us N`: peste prag se emite `{"event":"latency_alert","pid":..,"tid":..,"syscall":"fsync","duration_us":..,"blocked_us":..,"runnable_us":..,"switches":..}` și o linie lizibilă în log (`WARN`). Depinde de 2.3. Gata când pragul de 10 ms pe `io-intensive` produce alerte doar pentru `fsync`, iar sub `stress-ng` apar alerte cu `runnable_us` dominant. Raport: două alerte comentate (una blocată pe disc, una în așteptarea CPU-ului). Commit: `latency alerts with evidence`.

**2.5 [SHOULD] Stive user-space pentru syscall-uri lente (`--stacks`).** `bpf_get_stack(ctx, buf, size, BPF_F_USER_STACK | BPF_F_USER_BUILD_ID)` direct în zona rezervată din ring buffer (maximum 16 cadre, nimic pe stiva BPF). Ieșire: `"stack":[{"build_id":"..","offset":"0x.."}]`, cu adresă brută când build-id-ul nu poate fi citit. `scripts/symbolize.py` rezolvă offset-urile cu `addr2line -f -e <binar>`, deci observer-ul nu citește `/proc/PID/maps`. Depinde de 2.2. Gata când stiva unui `fsync` lent din consumer-ul `io-intensive` se rezolvă la `main` → `fsync`. Raport: o stivă simbolizată și limitele (frame pointers). Commit: `user stack traces for slow syscalls`.

---

## Faza 3: instrumente de analiză cu efort mic și vizibilitate mare

**3.1 [MUST] Script de grafice.** `scripts/plot.py` (matplotlib; `sudo apt install python3-matplotlib`): histograme pe workload / IPC, serii de timp pentru orice cheie numerică din `sample`, comparație între IPC-uri. Scrie PNG-uri în `plots/`, care se comit și se includ în `REPORT.md`. Gata când `scripts/plot.py results/` generează toate graficele fără erori, inclusiv pe fișiere cu un singur eșantion. Commit: `plot script for results`.

**3.2 [SHOULD] Comparație cu `strace -c`, `perf trace -s`, `bpftrace`.** `scripts/compare-tools.sh` rulează același workload cu număr fix de mesaje sub fiecare unealtă (`sudo apt install bpftrace`) și scoate un tabel: număr de syscall-uri per nume și timpul de rulare al workload-ului sub fiecare. Depinde de 2.1. Gata când numărătorile diferă cu sub 1% între observer, `strace -c` și `bpftrace`. Raport: tabelul și explicația diferențelor (ptrace față de eBPF). Commit: `comparison with strace, perf trace and bpftrace`.

**3.3 [MUST] Overhead-ul observer-ului.** `scripts/overhead.sh`: 5 rulări ale unui workload cu durată fixă (`market-data-long` unix și `io-intensive`), fără observer și cu observer la niveluri diferite (doar syscall, plus scheduler, plus per-syscall, plus evenimente), raportând mediana și abaterea. În plus `--self-stats`: `bpf_enable_stats(BPF_STATS_RUN_TIME)` și citirea `run_time_ns` / `run_cnt` per program cu `bpf_obj_get_info_by_fd`, emise ca `{"event":"observer_stats","programs":[{"name":"on_sys_exit","run_cnt":..,"avg_ns":..}]}`. Gata când tabelul are procente de încetinire și cost în ns pe eveniment. Commit: `observer overhead measurement`.

> **Linie de tăiere 2: „bonus solid”.** Aici sunt acoperite: 5 din 9 metrici de kernel, toate cele 3 puncte de la syscall-uri, toate cele 6 funcții de observer și 2–3 din 4 puncte de analiză. Ce urmează adaugă lățime, nu fundație.

---

## Faza 4: memorie și I/O

**4.1 [MUST] Page faults.** `fentry/handle_mm_fault` salvează `pf_enter_ns` în `thread_state`; `fexit` citește valoarea întoarsă: `VM_FAULT_MAJOR` → major, altfel minor; încercările cu `VM_FAULT_RETRY` nu se numără (kernelul le reia). Rezervă: `kprobe/kretprobe` pe aceeași funcție (de aici `-D__TARGET_ARCH_*` din 0.1). Fișier: `observer/mem.bpf.h`. Test: `testloads/pf-touch.c` (mmap anonim de N pagini cu `MADV_NOHUGEPAGE`, atinge fiecare pagină; mărimea paginii din `sysconf`, pentru arm64 cu pagini de 16K/64K). JSON: `page_faults`, `minor_page_faults`, `major_page_faults`, `page_fault_duration_histogram_us`. Gata când `pf-touch` cu 25600 de pagini raportează 25600 ± câteva sute minore și numerele se potrivesc cu `perf stat -e minor-faults,major-faults`. Raport: vârful de faults la inițializare față de regimul stabil. Commit: `page fault counters and latency`.

**4.2 [SHOULD] RSS.** `tracepoint/kmem/rss_stat` (există aici; independent de arhitectură): pentru `curr == 1` și `current` țintă, salvează `size` per `member` (file, anon, shmem). Valoarea inițială vine din iteratorul din 0.5 (`mm->rss_stat[]` prin CO-RE), altfel RSS ar fi 0 până la primul eveniment. Stocare într-un map separat `rss` (HASH `tgid` → 4 valori), pentru că e instantaneu, nu contor cumulativ. JSON: `rss_bytes`, `rss_anon_bytes`, `rss_file_bytes`, `rss_shmem_bytes`. Gata când `pf-touch` crește RSS cu N × mărimea paginii și valoarea e la sub 1–2% de `VmRSS` (citit doar de scriptul de validare, nu de observer). Raport: la `shm`, zona partajată apare ca shmem în ambele procese. Commit: `rss memory from rss_stat`.

**4.3 [MUST] I/O total: bytes și operații.** User space completează `io_class[nr]` (read / write / nu e I/O) din `SYS_*` sub `#ifdef` (`read`, `pread64`, `readv`, `recvfrom`, `recvmsg`, `write`, `pwrite64`, `writev`, `sendto`, `sendmsg`), deci BPF nu conține numere de syscall. `sys_enter` salvează `sc_fd` (`ctx->args[0]`); `sys_exit` adună `ret` la bytes dacă `ret >= 0`, altfel `io_errors`. Fișier: `observer/io.bpf.h`. Test: `testloads/io-lab.c` sau `dd`. JSON: `read_bytes`, `write_bytes`, `read_operations`, `write_operations`, `io_errors`, `io_duration_histogram_us`. Gata când `dd if=/dev/zero of=f bs=4k count=1000` dă exact 4096000 `write_bytes` și 1000 de operații, iar la `market-data-long` unix bytes = mesaje × `sizeof(PacketData)`. Raport: la `shm` datele nu apar deloc ca I/O (transfer fără syscall), ceea ce e chiar o concluzie. Commit: `io bytes and operations`.

**4.4 [SHOULD] I/O per resursă (fișier, socket, pipe).** La `sys_exit` de I/O: `current->files->fdt->fd[fd]->f_inode` prin CO-RE → `i_mode` (S_IFSOCK / S_IFIFO / S_IFREG / altele), `i_ino`, numele din dentry pentru fișiere. Se agregă în `fd_stats`; la `close` intrarea se marchează pentru emitere și ștergere (refolosirea fd-urilor). JSON: `"io":[{"fd":4,"type":"socket","ino":..,"read_bytes":..,"read_operations":..},{"fd":5,"type":"file","name":"updates.log","write_bytes":..}]` (`--per-fd K`). Depinde de 4.3. Gata când consumer-ul `io-intensive` unix arată citiri pe socket și scrieri pe `updates.log`, iar `io-lab` cu pipe arată tipul `pipe`. Commit: `per-resource io accounting`.

**4.5 [SHOULD] Latența block I/O.** `tp_btf/block_rq_issue(rq)` salvează `{ts, tgid dacă current e țintă}` în `rq_start` (suprascris la reemitere); `tp_btf/block_rq_complete(rq, error, nr_bytes)` calculează latența. Cererile atribuite merg în `proc_stats`, restul (de exemplu jurnalul `jbd2`) într-o linie la nivel de dispozitiv. JSON: `block_io_requests`, `block_io_latency_histogram_us` în `sample`, plus `{"event":"block_device","dev":"8:0","requests":..,"latency_histogram_us":[..]}`. Gata când consumer-ul `io-intensive` (fsync la fiecare mesaj) produce cereri și histograma seamănă cu `bpftrace` / `biolatency`. Raport: coada lungă a `fsync` explicată prin latența discului. Commit: `block io latency`.

**4.6 [MUST] Raport pentru Faza 4** și refacerea `results/` pentru `io-intensive`. Commit: `memory and io metrics report`.

---

## Faza 5: scenarii noi și metrici de aplicație

**5.1 [MUST] Scenarii care nu cer cod nou de workload.** `scripts/scenario.sh cpu-load` (workload original plus `stress-ng --cpu $(nproc)`; `sudo apt install stress-ng`) și `scripts/scenario.sh slow-consumer` (consumer-ul original pus într-un cgroup v2 cu `cpu.max` redus, deci încetinit fără a fi modificat). Ieșire: `results/scenario-<nume>-<ipc>-<rol>.json`. Depinde de Faza 1. Gata când sub `stress-ng` cresc vizibil `runnable_delay_ms` și comutările involuntare față de rularea de bază. Raport: grafice înainte / după. Commit: `cpu-load and slow-consumer scenarios`.

**5.2 [SHOULD] Workload nou configurabil `scenarios/`.** Copie a `market-data` (variantele `unix-sock` și `shm`), cu binare `sc-*` și parametri din variabile de mediu: ritm și rafale (`SC_BURST`, `SC_PAUSE_US`), întârziere în consumer (`SC_DELAY_US`), număr de consumatori (`SC_CONSUMERS`, producer-ul unix acceptă N conexiuni). Fișiere: `scenarios/**`, `scenarios/BUILD.bazel`, `run.sh` (workload nou). Workload-urile originale rămân neatinse. Gata când `./run.sh scenarios unix both` merge și rafalele se văd ca dinți în `syscall_count` la `-i 100`. Commit: `configurable scenario workload`.

**5.3 [SHOULD] Scenarii de rafale și mai mulți consumatori.** `scripts/scenario.sh burst` și `multi-consumer` (folosește `--tree` sau mai multe PID-uri). Depinde de 5.2 și 0.5. Raport: cum se împarte timpul de CPU între consumatori și ce face rafala cu off-CPU. Commit: `burst and multi-consumer scenarios`.

**5.4 [NICE] Metrici de aplicație prin uprobes.** În `scenarios/` se adaugă funcții marcaj `noinline`: `work_publish(id)`, `work_start(id, publish_ns)`, `work_finish(id)` (numele din `observer/README.md` §12). Observer-ul le atașează cu `bpf_program__attach_uprobe_opts` (`func_name`), opțiunea `--app BINAR`. Producer-ul pune deja `CLOCK_MONOTONIC` în `PacketData.timestamp`, aceeași bază de timp ca `bpf_ktime_get_ns`, deci latența mesajului = `now - publish_ns`, fără sincronizare de ceasuri. JSON: `messages`, `message_latency_histogram_us`, `processing_time_histogram_us`, `queue_depth` (publicate − începute, necesită ambele procese observate). Marcajele se apelează la fiecare al N-lea mesaj (un uprobe costă în jur de 1–2 µs). Gata când cu `SC_DELAY_US=1000` latența și `queue_depth` cresc, iar la `shm` adâncimea e limitată de `BUFFER_LIMIT`. Commit: `application-level metrics via uprobes`.

**5.5 [NICE] Corelare aplicație–kernel în raport.** Grafice din `scripts/plot.py` cu latența mesajului lângă `runnable_delay_ms` (sub `stress-ng`) și lângă latența block I/O. Commit: `correlation of app latency with kernel metrics`.

---

## Faza 6: închidere

**6.1 [MUST] Reface toate `results/*.json` cu schema finală** (`scripts/run-all.sh`, scenariile) și regenerează tabelele și graficele din `REPORT.md`. Commit: `regenerated results with final schema`.

**6.2 [MUST] Calitatea codului.** `clang-format` cu `observer/.clang-format`, zero avertismente cu `-Wall -Wextra`, verificarea că nu există nicio mențiune interzisă de `CLAUDE.md` în cod sau commit-uri, `CLAUDE.md` și `ARHITECTURA.md` la zi. Commit: `formatting and docs cleanup`.

**6.3 [MUST] Rulare completă pe VM-ul de curs (Ubuntu 26.04, eventual arm64).** Build curat, `scripts/validate.sh`, un `run.sh` din fiecare workload; orice program respins de verifier se dezactivează cu `bpf_program__set_autoload(false)` și apare în log ca avertisment, nu ca eroare fatală. Commit: `portability fixes`.

**6.4 [MUST] `REPORT.md` final**: cuprins, o secțiune pe funcționalitate (ce face, cum a fost măsurată, exemplu, ce arată), limite cunoscute. Commit: `final report`.

---

## Workload-uri de test adăugate (niciunul nu modifică cele existente)

| Test | Ce face | Folosit în |
|---|---|---|
| `testloads/threads.c` | pornește și oprește K thread-uri pe secundă | 0.7 |
| `testloads/forker.c` | fork de copii cu durată scurtă | 0.8 |
| `testloads/spin.c` | N thread-uri în buclă ocupată | 1.1–1.5, 2.3 |
| `testloads/sleeper.c` | `nanosleep` periodic, perioadă dată | 1.1, 1.5, 2.2, 2.4 |
| `testloads/pf-touch.c` | mmap și atingerea a N pagini | 4.1, 4.2 |
| `testloads/io-lab.c` | scrieri în fișier cu `fsync`, pipe, socketpair | 4.3–4.5 |
| `scenarios/` | producer / consumer configurabil (rafale, consumer lent, N consumatori, marcaje) | 5.2–5.5 |
| `stress-ng`, cgroup `cpu.max` | încărcare externă pe workload-urile originale | 5.1, 2.4 |

## Riscuri și cum le reduc

| Risc | Reducere |
|---|---|
| Verifier: stivă de 512 B | `proc_stats`, `event` și stivele nu stau pe stiva BPF: lookup în map sau `bpf_ringbuf_reserve`. Fără `memset` pe structuri mari. |
| Verifier: complexitate, bucle | Bucle cu limită constantă, `lat_bucket()` ca lanț de `if`. Indici de tablou mascați (`& (N-1)`). Un program per tracepoint, fără tail calls. |
| Verifier diferit pe arm64 / alt kernel | Pasul 6.3 devreme dacă e posibil: după fiecare fază, un build și o rulare pe VM-ul de curs. Programele opționale pot fi dezactivate individual la încărcare. |
| Tracepoint sau helper lipsă | `exceptions:page_fault_*`: nu se folosește. `fentry` pe arm64 cere kernel ≥ 6.4 (Ubuntu 26.04 e în regulă); rezervă `kprobe`. `kmem:rss_stat` și `block:*` sunt generice. Numerele de syscall vin din `<sys/syscall.h>` la build (arm64 nu are `open`, `fork`, `recv`/`send`). Pe arm64 `bpf_get_stack` merge bine (frame pointer implicit); pe x86_64 depinde de `-fno-omit-frame-pointer` în binar și libc (implicit în Ubuntu ≥ 24.04). |
| Overhead pe `sched_switch` (rulează la toate comutările din sistem) | Ieșire timpurie: un lookup în `threads` pentru `prev` și unul pentru `next`, nimic altceva dacă nu sunt ținte. Măsurat în 3.3. |
| Contenție pe map-uri | Contoarele sunt PERCPU. `threads` e scris doar de thread-ul în cauză sau de CPU-ul care îl comută. `fd_stats` este LRU, deci nu se umple. |
| Pierdere de evenimente în ring buffer | Contor `dropped_events` vizibil în JSON, prag adaptiv în 2.2, buffer configurabil (`--ringbuf-kb`). Contoarele agregate nu depind de ring buffer, deci rămân corecte chiar dacă se pierd evenimente. |
| Timp de CPU greșit pentru thread-uri care nu se comută | Corecția pentru feliile în curs din 1.1; atenție ca felia adăugată la un eșantion să fie scăzută din următorul. |
| Interpretarea RSS | `rss_stat` raportează pe categorii; zona `shm` apare ca shmem în ambele procese. Contoarele per-CPU ale kernelului sunt aproximative, deci validarea acceptă 1–2%. |
| Interpretarea page faults | Vârful de la pornire e inițializare, nu lipsă de memorie. THP schimbă numărul de faults (testul dezactivează THP). Pagini de 16K/64K pe arm64. |
| Diferențe în VM | `fsync` pe un director partajat cu gazda (virtiofs / 9p) nu trece prin stratul block al VM-ului: rulează `io-intensive` pe discul VM-ului. Ceasurile și latențele au zgomot din hypervisor: mediane din 5 rulări. Fără contoare hardware `perf` în unele VM-uri: validarea folosește doar evenimente software. |
| PID namespace (container) | Rezolvare o singură dată prin iterator (0.5), cu rezerva „învățare leneșă”. În JSON apare mereu PID-ul văzut de utilizator. |
| `tracefs` nemontat | Deja documentat în `TODO1-6.md`; `tp_btf` și `fentry` nu depind de el, deci scade și acest risc. |
| Rescrierea repetată a `results/` | Schema e versionată; `summarize.py` și `plot.py` ignoră cheile necunoscute; refacerea completă e un singur pas (6.1). |

## Tabel cu toți pașii

Efort: S ≈ sub 1 oră, M ≈ 1–3 ore, L ≈ peste 3 ore.

| Id | Pas | Prioritate | Depinde de | Efort | Risc |
|---|---|---|---|---|---|
| P.1 | Comite starea curentă | MUST | – | S | mic |
| P.2 | Rezultate de bază + analiza obligatorie | MUST | P.1 | M | mic |
| 0.1 | Module user space + BUILD | MUST | P.1 | S | mic |
| 0.2 | Opțiuni CLI | MUST | 0.1 | S | mic |
| 0.3 | Logging | MUST | 0.2 | S | mic |
| 0.4 | `observer.h` + schema JSON v2 | MUST | 0.1 | M | mic |
| 0.5 | `targets` + mai multe procese | MUST | 0.4 | L | mediu |
| 0.6 | Map `threads` | MUST | 0.5 | M | mic |
| 0.7 | Ring buffer + thread lifecycle | MUST | 0.6, 0.2 | M | mediu |
| 0.8 | Arbore de procese | SHOULD | 0.7 | M | mediu |
| 0.9 | Scripturi + documentație | MUST | 0.5, 0.3 | S | mic |
| 0.10 | Mod „pornește comanda” | SHOULD | 0.5 | M | mic |
| 1.1 | Timp CPU, `cpu_percent` | MUST | 0.6 | M | mediu |
| 1.2 | Comutări de context | MUST | 1.1 | S | mic |
| 1.3 | Migrări | MUST | 0.6 | S | mic |
| 1.4 | Întârziere runnable | MUST | 1.1 | M | mediu |
| 1.5 | Off-CPU runnable / blocat | MUST | 1.4 | M | mediu |
| 1.6 | Validare + raport scheduler | MUST | 1.1–1.5 | M | mic |
| 2.1 | Defalcare per syscall | MUST | 0.6 | M | mic |
| 2.2 | Top N syscall-uri lente | MUST | 0.7 | M | mic |
| 2.3 | Dovezi de planificare în syscall | SHOULD | 2.2, 1.5 | S | mic |
| 2.4 | Alerte de latență | SHOULD | 2.3, 0.3 | S | mic |
| 2.5 | Stive user-space | SHOULD | 2.2 | M | mare |
| 3.1 | Script de grafice | MUST | 0.4 | M | mic |
| 3.2 | Comparație cu alte unelte | SHOULD | 2.1 | M | mic |
| 3.3 | Overhead | MUST | 1.5, 2.2 | M | mic |
| 4.1 | Page faults | MUST | 0.6 | M | mediu |
| 4.2 | RSS | SHOULD | 0.5 | M | mediu |
| 4.3 | I/O total | MUST | 0.6 | M | mic |
| 4.4 | I/O per resursă | SHOULD | 4.3 | L | mare |
| 4.5 | Latența block I/O | SHOULD | 0.5 | M | mediu |
| 4.6 | Raport memorie și I/O | MUST | 4.1, 4.3 | S | mic |
| 5.1 | Scenarii `cpu-load`, `slow-consumer` | MUST | 1.5 | S | mic |
| 5.2 | Workload `scenarios/` | SHOULD | P.1 | M | mic |
| 5.3 | Scenarii rafale, multi-consumer | SHOULD | 5.2, 0.5 | S | mic |
| 5.4 | Metrici de aplicație (uprobes) | NICE | 5.2, 0.5 | L | mare |
| 5.5 | Corelare aplicație–kernel | NICE | 5.4, 3.1 | M | mic |
| 6.1 | Refacerea rezultatelor | MUST | tot ce e implementat | S | mic |
| 6.2 | Calitatea codului | MUST | – | S | mic |
| 6.3 | Rulare pe VM-ul de curs | MUST | – | M | mediu |
| 6.4 | `REPORT.md` final | MUST | 6.1 | M | mic |

Dacă timpul se termină: 6.1–6.4 se fac oricum, pe ce există în acel moment. Ordinea de renunțare: 5.5, 5.4, 4.4, 2.5, 4.5, 5.3, 5.2, 4.2.

## Verificare de la un capăt la altul

1. `bazel build //...` fără avertismente; `clang-format --dry-run -Werror` pe `observer/*.c` și `observer/*.h`.
2. `sudo ./bazel-bin/observer/observer -vv --log-file /tmp/obs.log -d 3 <PID>`: toate programele se încarcă, log-ul nu are erori de verifier.
3. `scripts/validate.sh`: comparațiile cu `perf stat` și `strace -c` în toleranțele din pașii 1.1–1.4, 2.1, 4.1, 4.3.
4. `./run.sh market-data-long unix both`, `./run.sh cpu-intensive shm`, `./run.sh io-intensive net`: fișierele din `results/` au linia `meta`, linii `sample` pentru fiecare proces, `dropped_events` 0.
5. `scripts/summarize.py` și `scripts/plot.py results/` rulează pe toate fișierele.
6. Aceleași comenzi pe VM-ul de curs (pasul 6.3).
