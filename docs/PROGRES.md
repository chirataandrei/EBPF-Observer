# Progres: unde a rămas lucrul la bonus

Punct de pornire pentru o sesiune nouă. Spune ce e gata, cum se lucrează în proiect, ce trebuie știut despre mediu și ce urmează. Detaliile sunt în documentele la care trimite.

## Documente

| Fișier | Ce conține |
|---|---|
| [README.md](../README.md) | enunțul temei: TODO 1–6, lista de bonus, punctaj |
| [observer/README.md](../observer/README.md) | definițiile metricilor de bonus și numele cheilor JSON |
| [REPORT.pdf](../REPORT.pdf) | **raportul final**: analiza cerută de enunț, câte o secțiune pe funcționalitate de bonus și cum am lucrat. O versiune mai veche a sursei Markdown și scriptul care a generat PDF-ul (`REPORT.md`, `scripts/report-pdf.sh`) sunt în istoricul git, la commit-ul `moved the phase documents to docs/` |
| [TODO1-6.md](TODO1-6.md), [ARHITECTURA.md](ARHITECTURA.md) | partea obligatorie; arhitectura de după TODO 1–6 și, în secțiunea 7, cea a observer-ului final |
| [PLAN.md](PLAN.md) | planul complet al bonusului: fazele P, 0–6, pașii, prioritățile, riscurile |
| [FAZA0.md](FAZA0.md) | fundația: module, opțiuni, logging, mai multe procese, `threads`, ring buffer, `--tree`, modul spawn |
| [FAZA1.md](FAZA1.md) | metricile de scheduler și validarea lor |
| [FAZA2.md](FAZA2.md) | tabelul per syscall, syscall-urile lente, alertele, stivele, mediul arm64 |
| [FAZA3.md](FAZA3.md) | graficele, comparația cu `bpftrace` (și `strace` / `perf` pe VM), overhead-ul observer-ului |
| [FAZA4.md](FAZA4.md) | page faults, RSS, bytes și operații de I/O, I/O pe descriptor, latența block I/O și validarea lor |
| [FAZA5.md](FAZA5.md) | scenariile (`scripts/scenario.sh`), workload-ul `scenarios/`, metricile de aplicație (`--app`) și corelarea lor cu kernelul |
| [FAZA6.md](FAZA6.md) | închiderea: pornirea oprită din `run.sh`, rezultatele finale, verificările, `scripts/validate.sh`, ce rămâne pentru VM |

## Stadiu

| Fază | Stare | Commit-uri |
|---|---|---|
| P.1 commit stare inițială | gata | `added run-all and summarize scripts` |
| P.2 rezultate de bază + analiza obligatorie în `REPORT.md` | gata (făcut odată cu Faza 6; secțiunea 3 din raport) | `final report` |
| 0 fundație (0.1–0.10) | gata | `split observer user side into modules` … `run.sh both role, docs for Phase 0` |
| 1 scheduler (1.1–1.6) | gata | `spin and sleeper test programs`, `scheduler metrics: …`, `scheduler validation script and summary table`, `docs for Phase 1` |
| 2 syscall-uri (2.1–2.5) | gata | `per-syscall table, slowest syscalls …`, `symbolize script for user stacks`, `docs for Phase 2` |
| 3 grafice, comparație cu alte unelte, overhead (3.1–3.3) | gata (coloanele `strace` / `perf` din 3.2 rămân pentru VM) | `observer self statistics …`, `overhead measurement script and results`, `comparison with strace, perf trace and bpftrace`, `plot script for results`, `docs for Phase 3` |
| 4 memorie și I/O (4.1–4.6) | gata | `pf-touch and io-lab test programs`, `page faults, resident memory, io bytes and operations, block io latency`, `memory and io validation script`, `per-resource io accounting, block request owner taken at submit`, `per-descriptor checks in validation, memory and io summary table`, `docs for Phase 4` |
| 5 scenarii, metrici de aplicație (5.1–5.5) | gata (uprobes verificate doar pe binare arm64 native, vezi mai jos) | `cpu-load and slow-consumer scenarios`, `configurable scenario workload`, `burst and multi-consumer scenarios`, `application-level metrics via uprobes`, `cpu-spike and disk-spike scenarios, scenario charts, application summary table`, `docs for Phase 5` |
| 6 închidere (6.1 rezultate finale, 6.2 calitate, 6.4 `REPORT.md`) | gata | `observed processes start stopped in run.sh`, `end-to-end validation script`, `wakeup gap allowance in scheduler validation`, `regenerated results with final schema`, `formatting and docs cleanup`, `final report`, `docs for Phase 6`, `fixes from an independent check` |
| **6.3 rularea pe VM-ul de curs** | **nefăcut** (nu se poate face din container; vezi „Ce urmează”) | — |

Puncte din lista de bonus deja acoperite:
- **mai multe procese / arbore de procese**, **logging pe niveluri**, **opțiuni CLI**, **ring buffer**, **thread lifecycle** (Faza 0);
- **CPU time, context switches, runnable delay, off-CPU, migrații** (Faza 1);
- **defalcare per syscall, top N lente, alerte cu dovezi, stive** (Faza 2);
- **script de grafice, comparație cu alte unelte, overhead-ul observer-ului** (Faza 3);
- **page faults, RSS, bytes și operații de I/O, I/O pe fișier / socket / pipe, latența block I/O** (Faza 4);
- **scenarii noi (rafale, consumer lent, `stress-ng`, mai mulți consumatori), metrici de aplicație corelate cu kernelul** (Faza 5).

Cu Faza 5, toată lista de bonus din [README.md](../README.md) e acoperită. Faza 6 nu a adăugat metrici: a refăcut rezultatele, a scris raportul și a schimbat `run.sh`.

## Ce face observer-ul acum

```console
bazel build //...
./bazel-bin/observer/observer [-i MS] [-d SEC] [-o FILE] [-t] [-v|-q] [-l LOG] \
    [--per-syscall K] [--top N] [--slow-us US] [--alert-us US] [--stacks] \
    [--self-stats] [--no-sched] [--per-fd K] [--app BINAR] PID... [-- COMANDĂ ARG...]
./run.sh <market-data|market-data-long|cpu-intensive|io-intensive|scenarios> <shm|unix|net> [consumer|producer|both]
OBSERVER_ARGS="-q --alert-us 1000" ./run.sh io-intensive net consumer
scripts/run-all.sh [workload...]      # toate combinațiile ipc x rol (implicit: cele patru workload-uri, 24 de fișiere)
scripts/validate.sh                   # verificare cap-coadă pe o mașină nouă: build, format, cele trei validate-*.py, o rulare pe workload
scripts/scenario.sh <baseline|cpu-load|slow-consumer|burst|multi-consumer|cpu-spike|disk-spike> [ipc] [rol]
scripts/validate-app.py [DIR_BINARE]  # metricile de aplicație față de răspunsuri cunoscute (binare native)
scripts/summarize.py [results]        # tabele Markdown (syscall-uri, histograme, scheduler, memorie și I/O)
scripts/validate-sched.py [SECUNDE]   # metricile de scheduler față de contabilitatea kernelului
scripts/validate-mem-io.py [DIR]      # page faults, RSS, I/O și block I/O față de pf-touch, io-lab și dd (DIR pe disc real, implicit /var/tmp)
scripts/symbolize.py OUT.json [--search PATH]
scripts/plot.py [results] [-o plots]  # grafice PNG (cere python3-matplotlib)
scripts/compare-tools.py WORKLOAD IPC | -- CMD   # observer față de strace -c, perf trace -s, bpftrace
scripts/overhead.py [-n RULĂRI] [WORKLOAD:IPC...]  # timp cu / fără observer -> runs/overhead/overhead.json
```

**Rulările noi merg în `runs/`, nu în `results/`.** `run.sh` (deci și `scripts/run-all.sh` și `scripts/scenario.sh`) și `scripts/overhead.py` scriu implicit în `runs/`, care nu e în git. `results/` ține rulările din care a fost scris raportul și nu e suprascris; ele au fost făcute cu `RESULTS_DIR=results` (respectiv `-o results/overhead/overhead.json`).

**`run.sh` pornește procesul observat oprit** (`SIGSTOP` într-un subshell, înainte de `exec`) și îl continuă după ce observer-ul și-a scris linia `meta`. Fiecare fișier din `results/` acoperă deci procesul de la prima instrucțiune, inclusiv la `market-data` (100 de mesaje, ~10 ms). Detalii și efecte secundare în [FAZA6.md](FAZA6.md). Variabile de mediu: `OBSERVER_ARGS`, `RUN_NAME`, `RESULTS_DIR`, `CONSUMER_CGROUP`, `WORKLOAD_BIN`, `SC_CONSUMERS`, `SC_APP`.

Ieșirea (schema 2, JSON Lines):
- o linie `meta` (setările rulării);
- pentru fiecare interval, câte o linie `sample` per proces, cu: cheile din enunț, `comm`, `interval_ms`, cheile de scheduler (`cpu_time_ms` cumulativ, `cpu_percent`, `*context_switches`, `cpu_migrations`, `runnable_delay_*`, `off_cpu_*`), cheile de memorie (`page_faults`, `minor_page_faults`, `major_page_faults`, `page_fault_duration_histogram_us`, `rss_*_bytes`), cheile de I/O (`read_bytes`, `write_bytes`, `read_operations`, `write_operations`, `io_errors`, `io_duration_histogram_us`, `block_io_requests`, `block_io_latency_histogram_us`, `io[]` pe descriptor), `syscalls[]`, `slowest_syscalls[]` și `dropped_events`;
- evenimente individuale: `thread_start`, `thread_exit`, `process_start`, `process_exec`, `process_exit`, `latency_alert`;
- la fiecare interval, o linie `block_device` pentru fiecare disc cu cereri terminate;
- cu `--app`, cheile de aplicație în `sample`: `messages_published`, `messages_started`, `messages_finished`, `message_latency_*`, `processing_time_*`, `queue_depth`;
- cu `--self-stats`, o linie `observer_stats` pe interval (rulări și timp per program BPF, CPU-ul observer-ului). Cu `--no-sched`, cheile de scheduler lipsesc.

Fișiere principale:
- `observer/observer.h`: structurile comune;
- `observer.bpf.c` cu fragmentele `sched.bpf.h`, `syscall.bpf.h`, `mem.bpf.h`, `io.bpf.h` și `app.bpf.h`;
- user space: `main.c`, `cli.c`, `log.c`, `output.c`, `targets.c`, `events.c`, `syscalls.c`, `io.c`, `fds.c`, `app.c`, `selfstats.c`, `obs.h`;
- `syscall_names.awk`, care generează tabelul de nume la build.

Teste cu comportament cunoscut, în `testloads/`:
- `threads`: K thread-uri scurte pe secundă;
- `spin`: N thread-uri în buclă;
- `sleeper`: somn periodic;
- `pf-touch`: număr cunoscut de pagini anonime, de fișier (fault-uri majore) și partajate;
- `io-lab`: bytes și operații cunoscute pe un fișier, un pipe și un `socketpair`, plus citiri care eșuează.

Workload-ul `scenarios/` (binare `sc-unix-*`, `sc-shm-*`) e o copie configurabilă a `market-data`: parametri `SC_*` din mediu (vezi `scenarios/shared-libs/scenario.h`) și marcajele `work_publish` / `work_start` / `work_finish` pentru `--app`.

`spin` și `sleeper` afișează la final pe stderr cifrele kernelului (`selfstat.h`); `pf-touch` și `io-lab` afișează ce au făcut și ce spune kernelul despre ele.

## Reguli de lucru

- **Restricțiile temei:** observer-ul e doar C + eBPF + libbpf; nu citește `/proc` pentru metrici pe care le poate colecta eBPF; workload-urile (`market-data/`, `cpu-intensive/`, `io-intensive/`) nu se modifică (teste noi sunt permise); `results/*.json` se comit ca livrabile.
- **Commit-uri:** mesaje scurte în engleză, la timpul trecut sau nominale (`per-thread state map`, `docs for Phase 2`). Autor doar proprietarul depozitului. Nicio mențiune despre unelte de generare sau asistenți, nici trailer-e `Co-Authored-By`.
- **Format C:** `clang-format -i` cu `.clang-format` din director (stil kernel Linux). Verificare: `clang-format --dry-run --Werror` pe fișierele `.c` și `.h` din `observer/`, `testloads/` și `scenarios/` (o face și `scripts/validate.sh`).
- **O metrică nouă** se adaugă astfel: câmpuri `__u64` în `struct proc_stats` (valorile instantanee merg în map separat), actualizare în BPF prin `slot_stats()`, afișare în `print_sample()`. Structurile mari nu stau pe stiva BPF.
- **Documentația:** fiecare fază primește un `FAZAn.md` în română, cu aceeași structură: puncte de bonus acoperite, pași și commit-uri, cum rulezi, cum funcționează, ieșire cu exemplu real, verificare, ce arată pe workload-uri, abateri de la plan, limite. Ce se cere pentru `REPORT.md` (ce face, cum s-a măsurat, exemplu, ce arată) e deja în aceste fișiere și se mută acolo la final.
- **Mod de lucru cerut:** câte o fază pe rând, cu commit pe pas (sau pe grup de pași strâns legați) și un `FAZAn.md` la final.

## Mediul de lucru (important)

- **Containerul nu e o mașină obișnuită.** E un container Docker x86_64 pe un Mac Apple Silicon: programele rulează prin **Rosetta**, pe un kernel **arm64** (`7.0.14-linuxkit`). `uname -m` spune `x86_64`, dar `vmlinux.h` are `struct user_pt_regs`, iar syscall-urile ajung în kernel cu numerele de arm64 (`clock_nanosleep` = 115, `read` = 63).
  - Arhitectura kernelului se ia din `vmlinux.h`, niciodată din `uname -m`. `observer/BUILD.bazel` face deja asta (`KERNEL_ARCH`, `SYSCALL_HDR`).
- **Unelte care nu merg:** `strace` nu vede syscall-uri, `perf` din container nu se potrivește cu kernelul, iar `sched_process_exec` apare de două ori la fiecare exec. Validarea se face cu programe cu număr cunoscut (`dd bs=1 count=N`, `testloads/`) și cu `/proc/thread-self` citit de teste.
- **`/workspace` e partajat cu gazda și nu trece prin stratul de block:** cererile de disc apar doar pentru fișiere din `/var/tmp` sau `/tmp` (discul VM-ului). De aceea `scripts/validate-mem-io.py` lucrează în `/var/tmp`, iar workload-urile rulate de `run.sh` au aici `block_io_requests` 0.
- **Kernelul nu are `CONFIG_KALLSYMS_ALL`:** simbolurile de date (`__per_cpu_offset`, `runqueues`) nu pot fi folosite ca `__ksym`. O încercare de a aduna părțile per-CPU ale contoarelor de RSS a fost abandonată din acest motiv.
- **`bpftrace` merge,** dar `pid` din `bpftrace` e PID-ul global, nu cel din namespace-ul containerului: filtrarea se face după `comm` (așa face `scripts/compare-tools.py`). Coloanele `strace` / `perf` ale comparației se completează pe VM-ul de curs.
- **Stivele binarelor x86 de aici au un singur cadru** (codul tradus de Rosetta). Mecanismul a fost verificat cu un binar arm64 nativ, static, fără libc: `clang --target=aarch64-linux-gnu -nostdlib -static -fno-omit-frame-pointer -fuse-ld=/usr/lib/llvm-18/bin/ld.lld -Wl,--build-id`.
- **`llvm-addr2line` pornește în ~10 s;** `addr2line` din binutils e instant și înțelege arm64.
- **Sistemul:** se rulează ca root, fără binarul `sudo`, într-un namespace de PID propriu. 10 CPU-uri.
- **Uprobes nu merg pe binare x86_64 de aici:** breakpoint-ul arm64 scris de kernel strică codul pe care îl traduce Rosetta și programul crapă cu `SIGSEGV`. Observer-ul refuză astfel de binare la `--app`. Metricile de aplicație se verifică pe copii arm64 native ale `scenarios/` (comanda e în [FAZA5.md](FAZA5.md), „Limite cunoscute”), date prin `WORKLOAD_BIN=/var/tmp/sc-native`. `/var/tmp/sc-native` nu supraviețuiește refacerii containerului.
- **cgroup v2 se poate scrie** (`/sys/fs/cgroup`, `cpu.max`), dar un cgroup nou trebuie făcut `threaded`, pentru că părintele conține procese. `scripts/scenario.sh` face asta singur.
- **Pachete instalate de noi:** `clang-format`, `lld-18`, `python3-matplotlib`, `bpftrace`, `stress-ng`, `gcc-aarch64-linux-gnu`.
- **Nu edita `run.sh` sau scripturile cât timp rulează o măsurătoare:** bash citește scriptul pe măsură ce îl execută, iar o rulare în curs se strică (pățit în Faza 6).
- **Ținta reală e VM-ul de curs** (Ubuntu 26.04, posibil arm64). Pasul 6.3 rulează totul acolo.

## Lucruri deschise

- **Pasul 6.3 (VM-ul de curs) nu e făcut.** Tot ce e în `results/`, `plots/` și `REPORT.md` e măsurat în containerul de aici.
- **Coloanele `strace` și `perf` ale comparației sunt goale** (uneltele nu merg aici); parserii lor sunt verificați doar pe ieșiri de probă.
- **Uprobes (`--app`) și stivele (`--stacks`) sunt verificate doar pe binare arm64 native** din `/var/tmp/sc-native`, care nu supraviețuiește refacerii containerului (comanda de compilare e în [FAZA5.md](FAZA5.md)). `results/scenario-cpu-spike-*` și `scenario-disk-spike-*` sunt făcute cu ele.
- **`results/disk/` e făcut de mână** (consumer-ul `io-intensive` pornit din `/var/tmp`, comanda e în [REPORT.pdf](../REPORT.pdf), secțiunea 11), pentru că `run.sh` rulează din directorul workload-ului, care aici nu trece prin stratul de block.
- **Fiecare combinație din `results/` e rulată o singură dată;** overhead-ul are 5 rulări pe nivel.
- **Rulările `market-data-long` din `results/` au 3 000 001 mesaje:** generatorul scria o linie goală în plus, corectată după aceea ([FAZA6.md](FAZA6.md), „Corecturi după o verificare independentă”). O rulare nouă are 3 000 000; raportul explică diferența.
- **Pe mașina unui coleg (VM emulat) au picat 5 verificări de scheduler și 3 de aplicație;** aici trec toate. Nu am schimbat toleranțe; de urmărit pe VM-ul cursului.
- **Ridicarea automată a pragului** de syscall-uri lente a fost testată doar oprind observer-ul cu `SIGSTOP` (fără asta, ring buffer-ul nu se umple aici).
- **Prezența sondelor `--app` încetinește `sc-unix` chiar dacă marcajele nu sunt apelate;** cauza nu e stabilită ([FAZA5.md](FAZA5.md), „Limite cunoscute”).
- **`runnable_delay_ms` iese peste `run_delay` al kernelului cu câțiva µs la fiecare trezire** (~7 µs aici, cu mașina liberă): kernelul nu numără așteptarea la o trezire pe un CPU liber. `scripts/validate-sched.py` acceptă până la 0,1 ms pe trezire ([FAZA6.md](FAZA6.md)). Dacă verificarea pică pe VM doar la această metrică, de comparat întâi diferența pe trezire.

## Ce urmează

Doar **pasul 6.3: rularea pe VM-ul de curs** (Ubuntu 26.04). De făcut acolo:

1. `sudo apt install -y build-essential clang llvm libbpf-dev bpftool python3-matplotlib bpftrace stress-ng clang-format`, apoi `scripts/validate.sh`. Scriptul face build-ul, verifică formatul, rulează cele trei `validate-*.py` (cu binarele Bazel, care acolo sunt native, deci și `--app`) și câte o rulare observată din fiecare workload, fără să atingă `results/`.
2. Dacă se vrea ca cifrele din raport să fie cele de pe VM: comenzile din [REPORT.pdf](../REPORT.pdf), secțiunea 11 (`scripts/run-all.sh`, cele două rulări `both`, scenariile fără `WORKLOAD_BIN`, `scripts/overhead.py`, `scripts/summarize.py`, `scripts/plot.py`), apoi actualizarea cifrelor din raport. Pe un disc obișnuit, `results/disk/` nu mai e necesar.
3. `sudo scripts/compare-tools.py market-data-long unix` pentru coloanele `strace` și `perf` din secțiunea 8.2 a raportului.
4. `scripts/scenario.sh slow-consumer` (cgroup-ul rădăcină real, nu cel al unui container).
5. De verificat cu ochiul: `process_exec` apare o singură dată pe exec, stivele au mai multe cadre pe binarele Bazel, `io-intensive` are `block_io_requests` ≈ 10 000.

Pentru numerele de syscall din BPF se folosește tabelul generat (`syscall_names.h`), după nume, nu `SYS_*` din header-ele userland-ului: acestea ar da numerele de x86_64, greșite pe acest kernel. Așa e făcută clasificarea de I/O din Faza 4 (`io_init()` în `observer/io.c`).
