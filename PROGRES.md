# Progres: unde a rămas lucrul la bonus

Punct de pornire pentru o sesiune nouă. Spune ce e gata, cum se lucrează în proiect, ce trebuie știut despre mediu și ce urmează. Detaliile sunt în documentele la care trimite.

## Documente

| Fișier | Ce conține |
|---|---|
| [README.md](README.md) | enunțul temei: TODO 1–6, lista de bonus, punctaj |
| [observer/README.md](observer/README.md) | definițiile metricilor de bonus și numele cheilor JSON |
| [TODO1-6.md](TODO1-6.md), [ARHITECTURA.md](ARHITECTURA.md) | partea obligatorie și arhitectura de după TODO 1–6 |
| [PLAN.md](PLAN.md) | planul complet al bonusului: fazele P, 0–6, pașii, prioritățile, riscurile |
| [FAZA0.md](FAZA0.md) | fundația: module, opțiuni, logging, mai multe procese, `threads`, ring buffer, `--tree`, modul spawn |
| [FAZA1.md](FAZA1.md) | metricile de scheduler și validarea lor |
| [FAZA2.md](FAZA2.md) | tabelul per syscall, syscall-urile lente, alertele, stivele, mediul arm64 |
| [FAZA3.md](FAZA3.md) | graficele, comparația cu `bpftrace` (și `strace` / `perf` pe VM), overhead-ul observer-ului |
| [CLAUDE.md](CLAUDE.md) | reguli, comenzi și arhitectura pe scurt (în engleză) |

## Stadiu

| Fază | Stare | Commit-uri |
|---|---|---|
| P.1 commit stare inițială | gata | `added run-all and summarize scripts` |
| **P.2 rezultate de bază + analiza obligatorie în `REPORT.md`** | **nefăcut** (valorează 30 de puncte, cât tot bonusul) | — |
| 0 fundație (0.1–0.10) | gata | `split observer user side into modules` … `run.sh both role, docs for Phase 0` |
| 1 scheduler (1.1–1.6) | gata | `spin and sleeper test programs`, `scheduler metrics: …`, `scheduler validation script and summary table`, `docs for Phase 1` |
| 2 syscall-uri (2.1–2.5) | gata | `per-syscall table, slowest syscalls …`, `symbolize script for user stacks`, `docs for Phase 2` |
| 3 grafice, comparație cu alte unelte, overhead (3.1–3.3) | gata (coloanele `strace` / `perf` din 3.2 rămân pentru VM) | `observer self statistics …`, `overhead measurement script and results`, `comparison with strace, perf trace and bpftrace`, `plot script for results`, `docs for Phase 3` |
| 4 memorie și I/O | următoarea | — |
| 5 scenarii, metrici de aplicație | nefăcut | — |
| 6 închidere (rezultate finale, VM-ul de curs, `REPORT.md` final) | nefăcut | — |

Puncte din lista de bonus deja acoperite:
- **mai multe procese / arbore de procese**, **logging pe niveluri**, **opțiuni CLI**, **ring buffer**, **thread lifecycle** (Faza 0);
- **CPU time, context switches, runnable delay, off-CPU, migrații** (Faza 1);
- **defalcare per syscall, top N lente, alerte cu dovezi, stive** (Faza 2);
- **script de grafice, comparație cu alte unelte, overhead-ul observer-ului** (Faza 3).

## Ce face observer-ul acum

```console
bazel build //...
./bazel-bin/observer/observer [-i MS] [-d SEC] [-o FILE] [-t] [-v|-q] [-l LOG] \
    [--per-syscall K] [--top N] [--slow-us US] [--alert-us US] [--stacks] \
    [--self-stats] [--no-sched] PID... [-- COMANDĂ ARG...]
./run.sh <market-data|market-data-long|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer|both]
OBSERVER_ARGS="-q --alert-us 1000" ./run.sh io-intensive net consumer
scripts/run-all.sh [workload...]      # toate combinațiile ipc x rol
scripts/summarize.py [results]        # tabele Markdown (syscall-uri, histograme, scheduler)
scripts/validate-sched.py [SECUNDE]   # metricile de scheduler față de contabilitatea kernelului
scripts/symbolize.py OUT.json [--search PATH]
scripts/plot.py [results] [-o plots]  # grafice PNG (cere python3-matplotlib)
scripts/compare-tools.py WORKLOAD IPC | -- CMD   # observer față de strace -c, perf trace -s, bpftrace
scripts/overhead.py [-n RULĂRI] [WORKLOAD:IPC...]  # timp cu / fără observer -> results/overhead/overhead.json
```

Ieșirea (schema 2, JSON Lines):
- o linie `meta` (setările rulării);
- pentru fiecare interval, câte o linie `sample` per proces, cu: cheile din enunț, `comm`, `interval_ms`, cheile de scheduler (`cpu_time_ms` cumulativ, `cpu_percent`, `*context_switches`, `cpu_migrations`, `runnable_delay_*`, `off_cpu_*`), `syscalls[]`, `slowest_syscalls[]` și `dropped_events`;
- evenimente individuale: `thread_start`, `thread_exit`, `process_start`, `process_exec`, `process_exit`, `latency_alert`;
- cu `--self-stats`, o linie `observer_stats` pe interval (rulări și timp per program BPF, CPU-ul observer-ului). Cu `--no-sched`, cheile de scheduler lipsesc.

Fișiere principale:
- `observer/observer.h`: structurile comune;
- `observer.bpf.c` cu fragmentele `sched.bpf.h` și `syscall.bpf.h`;
- user space: `main.c`, `cli.c`, `log.c`, `output.c`, `targets.c`, `events.c`, `syscalls.c`, `selfstats.c`, `obs.h`;
- `syscall_names.awk`, care generează tabelul de nume la build.

Teste cu comportament cunoscut, în `testloads/`:
- `threads`: K thread-uri scurte pe secundă;
- `spin`: N thread-uri în buclă;
- `sleeper`: somn periodic.

`spin` și `sleeper` afișează la final pe stderr cifrele kernelului (`selfstat.h`).

## Reguli de lucru

- **Restricțiile temei:** observer-ul e doar C + eBPF + libbpf; nu citește `/proc` pentru metrici pe care le poate colecta eBPF; workload-urile (`market-data/`, `cpu-intensive/`, `io-intensive/`) nu se modifică (teste noi sunt permise); `results/*.json` se comit ca livrabile.
- **Commit-uri:** mesaje scurte în engleză, la timpul trecut sau nominale (`per-thread state map`, `docs for Phase 2`). Autor doar proprietarul depozitului. Nicio mențiune despre unelte de generare sau asistenți, nici trailer-e `Co-Authored-By`.
- **Format C:** `clang-format -i` cu `.clang-format` din director (stil kernel Linux). Verificare: `clang-format --dry-run --Werror observer/*.c observer/*.h testloads/*.c testloads/*.h`.
- **O metrică nouă** se adaugă astfel: câmpuri `__u64` în `struct proc_stats` (valorile instantanee merg în map separat), actualizare în BPF prin `slot_stats()`, afișare în `print_sample()`. Structurile mari nu stau pe stiva BPF.
- **Documentația:** fiecare fază primește un `FAZAn.md` în română, cu aceeași structură: puncte de bonus acoperite, pași și commit-uri, cum rulezi, cum funcționează, ieșire cu exemplu real, verificare, ce arată pe workload-uri, abateri de la plan, limite. Ce se cere pentru `REPORT.md` (ce face, cum s-a măsurat, exemplu, ce arată) e deja în aceste fișiere și se mută acolo la final.
- **Mod de lucru cerut:** câte o fază pe rând, cu commit pe pas (sau pe grup de pași strâns legați) și un `FAZAn.md` la final.

## Mediul de lucru (important)

- **Containerul nu e o mașină obișnuită.** E un container Docker x86_64 pe un Mac Apple Silicon: programele rulează prin **Rosetta**, pe un kernel **arm64** (`7.0.14-linuxkit`). `uname -m` spune `x86_64`, dar `vmlinux.h` are `struct user_pt_regs`, iar syscall-urile ajung în kernel cu numerele de arm64 (`clock_nanosleep` = 115, `read` = 63).
  - Arhitectura kernelului se ia din `vmlinux.h`, niciodată din `uname -m`. `observer/BUILD.bazel` face deja asta (`KERNEL_ARCH`, `SYSCALL_HDR`).
- **Unelte care nu merg:** `strace` nu vede syscall-uri, `perf` din container nu se potrivește cu kernelul, iar `sched_process_exec` apare de două ori la fiecare exec. Validarea se face cu programe cu număr cunoscut (`dd bs=1 count=N`, `testloads/`) și cu `/proc/thread-self` citit de teste.
- **`bpftrace` merge,** dar `pid` din `bpftrace` e PID-ul global, nu cel din namespace-ul containerului: filtrarea se face după `comm` (așa face `scripts/compare-tools.py`). Coloanele `strace` / `perf` ale comparației se completează pe VM-ul de curs.
- **Stivele binarelor x86 de aici au un singur cadru** (codul tradus de Rosetta). Mecanismul a fost verificat cu un binar arm64 nativ, static, fără libc: `clang --target=aarch64-linux-gnu -nostdlib -static -fno-omit-frame-pointer -fuse-ld=/usr/lib/llvm-18/bin/ld.lld -Wl,--build-id`.
- **`llvm-addr2line` pornește în ~10 s;** `addr2line` din binutils e instant și înțelege arm64.
- **Sistemul:** se rulează ca root, fără binarul `sudo`, într-un namespace de PID propriu. 10 CPU-uri.
- **Pachete instalate de noi:** `clang-format`, `lld-18`, `python3-matplotlib`, `bpftrace`. Lipsește `stress-ng` (se instalează în Faza 5).
- **Ținta reală e VM-ul de curs** (Ubuntu 26.04, posibil arm64). Pasul 6.3 rulează totul acolo.

## Lucruri deschise

- **`results/` nu e comis.**
  - `cpu-intensive` are metricile de scheduler, dar nu și câmpurile din Faza 2.
  - `market-data-long` și `io-intensive` sunt la zi cu Faza 2.
  - Există și `market-data-long-unix-both.json` și `cpu-intensive-shm-both.json`.
  - Totul se regenerează cu `scripts/run-all.sh` la pasul 6.1, înainte de commit.
- **`io-intensive` net producer are 0 syscall-uri în rezultate.** `run.sh` atașează observer-ul după ce producer-ul își trimisese deja datele. Soluția e modul spawn (`observer -- ...`) sau o notă în raport.
- **Mai rulează o buclă rămasă dintr-o sesiune veche:** PID 2879, `while :; do cat /etc/hostname …`, care ține un CPU ocupat. Merită oprită înainte de măsurători de overhead sau de scheduler.
- **Ridicarea automată a pragului** de syscall-uri lente a fost testată doar oprind observer-ul cu `SIGSTOP` (fără asta, ring buffer-ul nu se umple aici).
- **Overhead-ul e măsurat doar aici, cu 5 rulări:** pe VM-ul de curs se reface cu `scripts/overhead.py` (pentru `io-intensive`, cu `-n 15`: zgomotul discului e mai mare decât efectul). Tot acolo: `sudo scripts/compare-tools.py market-data-long unix` pentru coloanele `strace` și `perf`.
- **`plots/` e generat din `results/` de acum,** deci se regenerează odată cu ele la pasul 6.1 (`scripts/plot.py`).

## Ce urmează

Ordinea din [PLAN.md](PLAN.md):

1. **Faza 4:**
   - 4.1 page faults: `fentry`/`fexit` pe `handle_mm_fault`; tracepoint-urile `exceptions:page_fault_*` lipsesc aici;
   - 4.2 RSS: `kmem:rss_stat`;
   - 4.3 bytes și operații de I/O: clasa syscall-ului vine din user space, deci la arm64 atenție la numere: se folosesc numele din `syscall_names.h`;
   - 4.4 I/O per fd;
   - 4.5 latența block I/O.
2. **Faza 5:** scenarii (`stress-ng`, cgroup `cpu.max`), workload `scenarios/`, uprobes.
3. **P.2 și Faza 6:** rezultatele finale, `REPORT.md` (analiza obligatorie + secțiunile din `FAZA*.md`), rularea pe VM-ul de curs.

Pentru numerele de syscall din BPF (de exemplu clasificarea I/O din 4.3) se folosește tabelul generat (`syscall_names.h`), după nume, nu `SYS_*` din header-ele userland-ului: acestea ar da numerele de x86_64, greșite pe acest kernel.
