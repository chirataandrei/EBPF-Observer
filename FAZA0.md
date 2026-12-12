# Faza 0: fundația pentru bonus

Ce s-a schimbat în observer în Faza 0 din [PLAN.md](PLAN.md), de ce, cum a fost verificat și ce produce. Faza 0 nu adaugă metrici noi de kernel. Pregătește structura pe care se adaugă metricile din fazele următoare, fără rescrieri, și bifează deja 5 puncte din lista de bonus din `README.md`:

| Punct din lista de bonus | Unde |
|---|---|
| observe several processes at once / a whole process tree | 0.5, 0.8 |
| logging with levels (`-v`, `-q`) and a separate log file | 0.3 |
| command line options: sampling interval, output file, duration | 0.2 |
| send individual events to user space with a ring buffer | 0.7 |
| thread lifecycle events (`thread_start`, `thread_exit`) | 0.7 |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| 0.1 | Împarte `main.c` în module, pregătește `BUILD.bazel` | `split observer user side into modules` |
| 0.2 | Opțiuni `-i`, `-d`, `-o`, mai multe PID-uri, buclă fără derivă | `added command line options` |
| 0.3 | Logging pe niveluri, `--log-file`, mesajele libbpf și ale verifier-ului | `added leveled logging and log file` |
| 0.4 | `struct proc_stats`, schema JSON 2 (`meta` + `sample`), `summarize.py` | `versioned json schema and generic stats struct` |
| 0.5 | Map `targets`, iterator `iter/task`, statistici per proces | `observe several processes at once` |
| 0.6 | Map `threads` (stare per thread) în locul lui `syscall_start` | `per-thread state map` |
| 0.7 | Ring buffer, `thread_start` / `thread_exit` / `process_exit` / `process_exec` | `ring buffer events and thread lifecycle` |
| 0.8 | `-t/--tree`: urmărește și copiii proceselor | `follow process tree` |
| 0.10 | `observer -- COMANDĂ`: observă de la prima instrucțiune | `spawn mode for short-lived workloads` |
| 0.9 | `run.sh` cu rolul `both` și `OBSERVER_ARGS`, documentație | `run.sh both role, docs for Phase 0` |

## Cum rulezi

```console
bazel build //observer //testloads:threads
sudo ./bazel-bin/observer/observer [opțiuni] PID [PID...]
sudo ./bazel-bin/observer/observer [opțiuni] [PID...] -- COMANDĂ [ARG...]
./run.sh market-data-long unix both                     # producer + consumer în același fișier
OBSERVER_ARGS="-i 200 -v" ./run.sh cpu-intensive shm    # opțiuni în plus pentru observer
```

| Opțiune | Ce face | Implicit |
|---|---|---|
| `-i, --interval MS` | intervalul de eșantionare (10 ms – 1 h) | 1000 |
| `-d, --duration SEC` | se oprește după SEC secunde | până la Ctrl-C sau până ies toate procesele |
| `-o, --output FILE` | JSON în FILE în loc de stdout | stdout |
| `-t, --tree` | observă și copiii proceselor, existenți și viitori | nu |
| `-l, --log-file FILE` | diagnosticele în FILE în loc de stderr | stderr |
| `-v, --verbose` | `-v` = DEBUG, `-vv` = și mesajele libbpf + statistici verifier | INFO |
| `-q, --quiet` | doar erori | |
| `-- COMANDĂ` | pornește COMANDĂ și o observă de la prima instrucțiune | |

`observer PID` merge ca înainte, deci `run.sh` și `scripts/run-all.sh` nu au trebuit schimbate pentru rolurile existente.

**Comportament nou:** observer-ul se oprește singur când toate procesele observate au ieșit. Ultima linie `sample` a unui proces conține intervalul parțial până la ieșire; linia finală cu zero (din fișierele vechi) nu mai apare.

## Arhitectura după Faza 0

```mermaid
flowchart LR
    subgraph K["Kernel (observer.bpf.c)"]
        SE["raw_syscalls/sys_enter"] --> TH[("threads<br/>HASH tid → thread_state")]
        SX["raw_syscalls/sys_exit"] --> TH
        SX --> ST[("stats<br/>PERCPU_ARRAY[slot]<br/>proc_stats")]
        TG[("targets<br/>HASH tgid → slot, pid, flags")]
        SE -. filtru .-> TG
        SX -. filtru .-> TG
        F["tp_btf/sched_process_fork"] --> TG
        F --> TH
        X["tp_btf/sched_process_exit"] --> TH
        E["tp_btf/sched_process_exec"]
        F --> RB[("events<br/>RINGBUF")]
        X --> RB
        E --> RB
        IT["iter/task<br/>dump_tasks"]
    end
    subgraph U["User space"]
        TS["targets.c<br/>rezolvă PID-uri, spawn"]
        EV["events.c<br/>evenimente → JSON"]
        M["main.c<br/>buclă: poll + eșantion"]
        O["output.c<br/>JSON Lines"]
    end
    IT -- "o dată, la pornire" --> TS
    TS -- "inserează ținte și thread-uri" --> TG
    RB -- "ring_buffer__poll" --> EV
    ST -- "la fiecare interval" --> M
    EV --> O
    M --> O
```

### Fișiere

| Fișier | Rol |
|---|---|
| `observer/observer.h` | tipuri comune kernel / user: `proc_stats`, `target_info`, `thread_state`, `event`, `task_rec`, constante |
| `observer/observer.bpf.c` | map-urile și programele BPF |
| `observer/main.c` | încărcare, atașare, bucla de eșantionare |
| `observer/cli.c` | parsarea opțiunilor (`getopt_long`) |
| `observer/log.c` | niveluri de log, fișier de log, redirecționarea mesajelor libbpf |
| `observer/output.c` | writer JSON (`jw_*`), liniile `meta` și `sample` |
| `observer/targets.c` | lista de ținte, rularea iteratorului, modul spawn |
| `observer/events.c` | citirea ring buffer-ului, liniile de eveniment |
| `observer/obs.h` | declarațiile modulelor din user space |
| `testloads/threads.c` | test cu comportament cunoscut: K thread-uri scurte pe secundă |

### Map-uri

| Map | Tip | Cheie → valoare | Scris de | Rol |
|---|---|---|---|---|
| `targets` | HASH (256) | tgid global → `{slot, ns_tgid, flags}` | user space, `on_fork` | ce procese observăm; filtrul tuturor programelor |
| `stats` | PERCPU_ARRAY (256) | slot → `struct proc_stats` | `sys_exit`, `new_event` | contoarele cumulative, câte un slot pe proces |
| `threads` | HASH (16384) | tid global → `struct thread_state` | `sys_enter`, `on_fork`, user space | starea per thread (syscall în curs, slot) |
| `events` | RINGBUF (1 MiB) | `struct event` | `on_fork`, `on_task_exit`, `on_exec` | evenimente individuale spre user space |

Variabile globale: `.rodata pidns_ino` (namespace-ul de PID al observer-ului), `.bss next_slot` (alocatorul de slot-uri), `.bss spawn_parent` / `spawn_flags` (modul spawn).

### Schema JSON 2

Fișierul de ieșire are o linie JSON pe obiect, deosebite prin cheia `event`:

| `event` | Când | Chei specifice |
|---|---|---|
| `meta` | o dată, prima linie | `schema_version`, `interval_ms`, `arch`, `kernel`, `syscall_histogram_bounds_us`, `latency_histogram_bounds_us`, `targets` |
| `sample` | la fiecare interval, câte una pe proces | cheile din TODO 1–6 neschimbate + `comm`, `interval_ms`, `dropped_events` |
| `thread_start` | thread nou într-un proces observat | `tid`, `parent_tid` |
| `thread_exit` | iese un thread | `tid`, `lifetime_ms` |
| `process_start` | copil nou (`--tree` sau spawn) | `parent_pid` |
| `process_exec` | procesul face `exec` (se schimbă `comm`) | |
| `process_exit` | iese ultimul thread al procesului | |

Toate liniile încep cu `timestamp` (secunde, ceas real) și `event`. Evenimentele au în plus `ktime_ns` (`CLOCK_MONOTONIC`, același ceas cu `bpf_ktime_get_ns`), `pid`, `tid`, `comm`, `cpu`. PID-urile sunt cele din namespace-ul observer-ului, adică cele din `ps`.

## Funcționalitățile, una câte una

### 0.2 Opțiuni de linie de comandă

**Ce face.** Intervalul, durata și fișierul de ieșire se aleg din linia de comandă. Bucla nu mai folosește `sleep(1)`: fiecare eșantion are un termen fix pe `CLOCK_MONOTONIC` (`next += interval`), deci timpul petrecut la citirea map-urilor nu se adună de la un interval la altul. Fiecare linie `sample` are `interval_ms`, durata măsurată a intervalului, de care vor avea nevoie metricile din Faza 1 (`cpu_percent`).

**Cum a fost verificat.** `observer -i 200 -d 3 -o x.json PID` a scris exact 15 eșantioane în 3,25 s și a ieșit cu 0. Un PID sau un interval invalid dă un mesaj scurt și cod 1.

### 0.3 Logging pe niveluri

**Ce face.** Pe stdout (sau în `-o`) ajunge doar JSON. Diagnosticele trec prin `log.c` cu nivelurile ERROR, WARN, INFO, DEBUG, cu oră la milisecundă. Cu `--log-file` merg în fișier; erorile apar și pe terminal. Mesajele libbpf sunt redirecționate în același log, iar la `-vv` observer-ul cere de la kernel și statisticile verifier-ului (`kernel_log_level = 4`).

**Exemplu** (`-vv -l obs.log`):

```text
13:07:16.679 DEBUG libbpf: loading object 'observer_bpf' from buffer
13:07:16.690 DEBUG libbpf: prog 'on_fork': -- BEGIN PROG LOAD LOG --
processed 5098 insns (limit 1000000) max_states_per_insn 3 total_states 210 peak_states 210 mark_read 0
13:11:08.728 INFO  observing PID 401308 (mdl-unix-produc), global tgid 44013, slot 0
13:11:08.728 INFO  observing PID 401362 (mdl-unix-consum), global tgid 44067, slot 1
13:14:23.268 INFO  PID 423377 (threads) exited
13:14:23.299 INFO  all observed processes have exited
```

**Ce arată.** Numărul de instrucțiuni parcurse de verifier, per program, la sfârșitul Fazei 0:

| Program | Instrucțiuni verificate |
|---|---|
| `on_sys_enter` | 64 |
| `on_sys_exit` | 114 |
| `on_fork` | 5098 |
| `on_task_exit` | 1959 |
| `on_exec` | 950 |
| `dump_tasks` | 936 |

`on_fork` e cel mai mare pentru că apelează `ns_pid_of()` de mai multe ori, iar bucla din ea (până la 8 niveluri de namespace) se verifică pe fiecare ramură. Limita verifier-ului este 1.000.000, deci marja pentru fazele următoare e mare. Programele de pe calea fierbinte (`sys_enter` / `sys_exit`) au rămas mici.

### 0.4 Structura de date și schema versionată

**Ce face.** `struct syscall_stats` a devenit `struct proc_stats`: o structură care conține **doar contoare `__u64`** (verificat cu `_Static_assert`). User space le adună pe CPU-uri și face diferența față de eșantionul anterior cuvânt cu cuvânt, deci o metrică nouă nu mai cere modificări în `stats_add` / `stats_sub`. `LAT_BUCKETS` (8 bucket-uri, puteri ale lui 10, de la `<1us` la `>=1s`) și `lat_bucket()` sunt pregătite pentru toate histogramele `*_histogram_us` din fazele următoare; `syscall_duration_histogram` rămâne cu cele 5 bucket-uri cerute de enunț.

Prima linie a fișierului descrie rularea:

```json
{"timestamp":1797074249,"event":"meta","schema_version":2,"interval_ms":200,"arch":"x86_64","kernel":"7.0.14-linuxkit","syscall_histogram_bounds_us":[10,100,1000,10000],"latency_histogram_bounds_us":[1,10,100,1000,10000,100000,1000000],"targets":[{"pid":445956,"comm":"md-unix-consume"}]}
```

`scripts/summarize.py` citește doar liniile `sample`, acceptă și fișierele vechi (fără cheia `event`) și pune câte un rând pe proces când un fișier are mai multe procese.

**Cum a fost verificat.** `summarize.py` a dat același tip de tabel pe un fișier vechi și pe unul nou.

### 0.5 Mai multe procese și traducerea PID-urilor

**Ce face.** Filtrul nu mai e o constantă `target_tgid`, ci o căutare în map-ul `targets` (tgid global → slot). Fiecare proces are propriul slot în `stats`, deci propria linie `sample`.

**De ce un iterator.** PID-urile din linia de comandă sunt cele din namespace-ul observer-ului, iar programele BPF văd ID-uri globale. Vechiul `is_target()` folosea `bpf_get_ns_current_pid_tgid`, care merge doar pentru thread-ul curent. Programele de scheduler din Faza 1 rulează însă pe alt thread decât cel vizat (de exemplu `sched_switch` vede `prev` și `next`), deci traducerea trebuie făcută o singură dată, înainte. Programul `iter/task` parcurge toate task-urile la cererea user space-ului și scrie pentru fiecare `(tgid, tid)` global, PID-urile din namespace-ul observer-ului, părintele, ora de start și `comm`. `ns_pid_of()` caută în `pid->numbers[]` nivelul al cărui namespace are inode-ul observer-ului (CO-RE, fără câmpuri fixe).

**Ordinea:** observer-ul se atașează întâi și abia apoi scanează. Un thread pornit între cele două momente apare în scanare; unul pornit după e prins de `sys_enter` sau de `on_fork`.

**Exemplu** (`./run.sh market-data-long unix both`):

```json
{"timestamp":1797074374,"event":"sample","pid":459474,"comm":"mdl-unix-produc","interval_ms":1001,"syscall_count":1321850,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[1320610,1081,156,3,0],"dropped_events":0}
{"timestamp":1797074374,"event":"sample","pid":459540,"comm":"mdl-unix-consum","interval_ms":1001,"syscall_count":1318892,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[1316761,2090,38,3,0],"dropped_events":0}
```

**Ce arată.** Pe socket unix, producer-ul și consumer-ul fac practic același număr de syscall-uri pe secundă (diferență sub 0,3%): fiecare `send` are un `recv` pereche. Consumer-ul are mai multe apeluri de 10–100 µs, adică momentele în care `recv` așteaptă date. Mediul de test rulează într-un container cu namespace de PID propriu (PID 401308 în container = tgid 44013 global), deci traducerea a fost testată exact în cazul pentru care există. Un PID inexistent dă `no process with PID ...` și cod 1.

### 0.6 Starea per thread

**Ce face.** `threads` (HASH, cheie = tid global) înlocuiește `syscall_start`. Valoarea ține tgid-ul, slot-ul procesului și syscall-ul în curs (ora de intrare, numărul). Intrările vin din trei locuri: user space pentru thread-urile găsite la pornire, `on_fork` pentru thread-urile noi, `sys_enter` pentru orice thread nevăzut încă. Sunt șterse în `sched_process_exit`. Faza 1 adaugă aici câmpurile de scheduler (`oncpu_ns`, `runnable_ns`, ...) fără alte schimbări de structură.

**Cum a fost verificat.** Pe un proces Python cu 3 thread-uri care dorm: 4 intrări în map cât timp rulează (`bpftool map dump name threads`), 0 după ce iese. Cele 4 `unmatched_exits` din primul eșantion sunt exact cele 4 `sleep` aflate în curs la atașare.

### 0.7 Ring buffer și ciclul de viață al thread-urilor

**Ce face.** Map-ul `events` (`BPF_MAP_TYPE_RINGBUF`, 1 MiB) trimite evenimente individuale. Programele `tp_btf/sched_process_fork`, `sched_process_exit` și `sched_process_exec` primesc direct `struct task_struct *`, deci au tgid-ul fără să depindă de thread-ul curent. Între eșantioane, bucla principală stă în `ring_buffer__poll()` până la termenul următor; înainte de fiecare eșantion golește buffer-ul, ca evenimentele să apară înaintea eșantionului din care fac parte. Dacă buffer-ul e plin, evenimentul pierdut se numără în `dropped_events` al procesului; contoarele agregate nu depind de ring buffer, deci rămân corecte.

Pe lângă `thread_start` / `thread_exit`, `process_exit` permite oprirea automată, iar `process_exec` actualizează `comm`. `sched_process_exit` rulează o dată pe thread; ultimul thread al procesului se recunoaște după `signal->live == 0` (contorul e deja decrementat când rulează tracepoint-ul).

**Cum a fost măsurat.** `testloads/threads 5 6 100` pornește 5 thread-uri pe secundă, fiecare trăiește 100 ms, timp de 6 secunde:

| Ce | Așteptat | Măsurat |
|---|---|---|
| `thread_start` pe secundă după atașare | 5 | 5, 5, 5, 5, 5 |
| `thread_exit` | 30 de thread-uri de lucru + thread-ul principal | 31 |
| `lifetime_ms` al thread-urilor de lucru | ≈ 100 | între 100,1 și 106,4 |
| `dropped_events` | 0 | 0 |

Primele 5 thread-uri rulau deja la atașare: nu au `thread_start`, dar au `thread_exit` (de aici 25 de start-uri și 31 de exit-uri).

```json
{"timestamp":1797074058,"event":"thread_start","ktime_ns":67841660559920,"pid":423377,"tid":423493,"comm":"threads","cpu":9,"parent_tid":423377}
{"timestamp":1797074057,"event":"thread_exit","ktime_ns":67840760252253,"pid":423377,"tid":423380,"comm":"threads","cpu":2,"lifetime_ms":106.368}
```

**Ce arată.** Durata de viață depășește cu 0,1–6 ms valoarea cerută: timpul de creare a thread-ului și de trezire după `nanosleep`.

### 0.8 Arborele de procese (`--tree`)

**Ce face.** Cu `-t`, ținta primește flag-ul `TARGET_TREE`. Când un astfel de proces face `fork`, `on_fork` înregistrează copilul în `targets` și `threads` **înainte ca acesta să ruleze** și emite `process_start`; copilul moștenește flag-ul, deci se urmăresc și nepoții. La pornire, user space adaugă și descendenții existenți, folosind părintele raportat de iterator.

Slot-urile se iau dintr-un contor comun în `.bss` (`next_slot`), incrementat atomic atât din kernel (`__sync_fetch_and_add`), cât și din user space (prin `.bss` mapat în memorie). Slot-urile nu se refolosesc, deci un proces nou pornește mereu de la contoare zero.

**Cum a fost verificat.** `bash -c 'sleep 4 & sleep 1; for i in 1 2 3; do sleep 1.5 & done; wait'` observat cu `-t`:

- la pornire: `bash` și cei doi copii existenți (`sleep 4`, `sleep 1`);
- după o secundă: 3 `process_start` cu `parent_pid` = PID-ul shell-ului, apoi `process_exec` (`comm` devine `sleep`);
- fiecare proces are propriile linii `sample` și un `process_exit`; după ultimul, observer-ul s-a oprit singur.

```json
{"timestamp":1797074148,"event":"process_start","ktime_ns":67931910626753,"pid":434536,"tid":434536,"comm":"bash","cpu":9,"parent_pid":434419}
```

### 0.10 Modul spawn (`-- COMANDĂ`)

**Ce face.** Observer-ul pornește el comanda. Înainte de `fork()` scrie propriul tgid global în `.bss spawn_parent`; `on_fork` vede că părintele e observer-ul și înregistrează copilul ca țintă, încă din `fork()`. Copilul face apoi `execvp`. Astfel procesul e observat de la prima instrucțiune, ceea ce atașarea la un PID deja pornit nu poate face. Când JSON-ul merge pe stdout, ieșirea standard a comenzii e trimisă în `/dev/null`, ca în `run.sh`. La final observer-ul colectează procesul copil (`waitpid`) și scrie codul lui de ieșire în log.

**De ce contează.** `market-data` original termină 100 de mesaje în ~15 ms, mai puțin decât durează pornirea observer-ului, deci prin atașare nu se vedea nimic.

**Cum a fost măsurat.**

```console
cd market-data/unix-sock && ../../bazel-bin/market-data/md-unix-producer &
sudo ../../bazel-bin/observer/observer -i 200 -- ../../bazel-bin/market-data/md-unix-consumer
```

```json
{"timestamp":1797074249,"event":"sample","pid":445956,"comm":"md-unix-consume","interval_ms":201,"syscall_count":239,"syscall_errors":4,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[230,3,4,2,0],"dropped_events":0}
```

Pe un caz cu număr cunoscut de apeluri, `dd if=/dev/zero of=/dev/null bs=1 count=N` (un `read` și un `write` pe octet):

| N | `syscall_count` | `unmatched_exits` |
|---|---|---|
| 1000 | 2179 | 0 |
| 5000 | 10178 | 0 |

Diferența este 7999 pentru 4000 de octeți, adică 2 apeluri pe octet (±1). Partea fixă, de ~179 de apeluri, e pornirea programului (încărcarea bibliotecilor, `execve`), prinsă integral.

**Ce arată.** Consumer-ul `market-data` face 239 de syscall-uri pentru 100 de mesaje: ~100 de `recv`, restul pornire și oprire. Aceste apeluri lipseau complet din măsurătorile făcute prin atașare.

### 0.9 `run.sh` și documentație

`run.sh <workload> <ipc> both` observă producer-ul și consumer-ul în același fișier (`results/<workload>-<ipc>-both.json`), iar `OBSERVER_ARGS` trece opțiuni în plus observer-ului. Mesajul final numără doar liniile `sample`. `.gitignore` ignoră `updates.log` scris de consumer-ii `io-intensive`. `CLAUDE.md` și `ARHITECTURA.md` trimit la arhitectura nouă.

## Cum se adaugă o metrică nouă

1. Un contor (sau o histogramă) `__u64` nou în `struct proc_stats` din `observer.h`. Valorile instantanee, de tip RSS, nu intră aici: au map-ul lor.
2. În BPF, contorul se actualizează prin slot: `slot_stats(t->slot)` sau `slot_stats(st->slot)` din `thread_state`. Starea per thread nouă (timestamp-uri etc.) intră în `struct thread_state`.
3. În `print_sample()` din `output.c`, o linie `jw_u64("nume_din_observer_README", s->camp)` sau `jw_u64_array(...)`.

Adunarea pe CPU-uri și diferența pe interval nu trebuie atinse. Structurile mari nu se pun pe stiva BPF (limita e 512 B): se folosesc valori din map sau `bpf_ringbuf_reserve`.

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| `proc_stats` ca PERCPU_HASH cheiat pe tgid | PERCPU_ARRAY indexat după slot, slot-ul stă în `targets` și `thread_state` | o singură căutare pe calea fierbinte, iar kernelul poate crea un proces nou fără să copieze o structură mare de pe stivă |
| Rezervă „învățare leneșă” dacă iteratorul e respins | nu a fost nevoie | iteratorul trece de verifier (936 de instrucțiuni) |
| Doar `thread_start` / `thread_exit` | plus `process_start`, `process_exit`, `process_exec` | `process_start` e necesar pentru `--tree`; `process_exit` pentru oprirea automată; `process_exec` pentru `comm` corect |
| Observer-ul rulează până e oprit | se oprește singur când ies toate procesele | ultimul eșantion conține intervalul parțial până la ieșire; o rulare cu `-- COMANDĂ` se termină odată cu comanda |
| Modul spawn cu un pipe de sincronizare | înregistrare în `on_fork` prin `spawn_parent` | cu pipe, `read()`-ul blocat al copilului ar fi apărut ca `unmatched_exit` |
| — | `-mcpu=v3` la compilarea BPF | `__sync_fetch_and_add` cu valoare întoarsă cere instrucțiunile atomice din BPF v3 (kernel ≥ 5.12) |
| Secțiunea „Fundație” în `REPORT.md` | acest fișier | `REPORT.md` nu există încă; secțiunile de aici se pot muta acolo |

## Limite cunoscute

- **Maximum 256 de procese pe rulare** (`MAX_TARGETS`), pentru că slot-urile nu se refolosesc. La depășire apare un avertisment, iar pierderea se numără în `dropped_events` al părintelui.
- Dacă se pierde un `process_start` (ring buffer plin), copilul e în map, dar nu are linii `sample`. Dacă se pierde un `process_exit`, verificarea `kill(pid, 0)` de la fiecare eșantion oprește totuși urmărirea (doar întreabă kernelul dacă procesul există, nu citește nicio metrică).
- Un semnal care sosește exact înainte de `epoll_wait` poate întârzia oprirea cu cel mult un interval.
- `ns_pid_of()` caută cel mult 8 niveluri de namespace-uri imbricate (kernelul permite 32).

## Observații despre mediul de test

Testele de mai sus au rulat într-un container Docker x86_64 pe un Mac Apple Silicon (CPU raportat „VirtualApple”, kernel `7.0.14-linuxkit`), ca root, într-un namespace de PID propriu. Consecințe:

- **`strace` nu vede niciun syscall** aici: kernelul e arm64, iar binarele x86_64 rulează traduse de Rosetta (aflat în Faza 2, vezi [FAZA2.md](FAZA2.md#mediul-de-test-kernel-arm64-userland-x86_64)), iar **`perf`** din container nu se potrivește cu kernelul linuxkit. Comparația cu aceste unelte (pasul 3.2 din plan) trebuie făcută pe VM-ul de curs. Până atunci, validarea s-a făcut pe cazuri cu rezultat cunoscut (`dd`, `testloads/threads`).
- **`process_exec` apare de două ori la fiecare `exec`**: tracepoint-ul chiar se declanșează de două ori, cel mai probabil din cauza traducerii x86 pe ARM. Observer-ul raportează ce vede kernelul; pe o mașină nativă trebuie să apară o singură dată.
- Fișierele din `results/` generate în acest mediu folosesc încă schema 1 (au fost rulate înainte de Faza 0). Se regenerează cu `scripts/run-all.sh` (pasul 6.1 din plan).
