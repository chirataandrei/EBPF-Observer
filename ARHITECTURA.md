# Arhitectura proiectului eBPF Observer

> Secțiunile 1–6 explică proiectul pornind de la partea obligatorie (TODO 1–6): ce e un program eBPF, cum se construiește, cum se măsoară un syscall. Secțiunea 4 descrie observer-ul în forma lui minimă, care a rămas nucleul celui final. **Secțiunea 7 descrie observer-ul așa cum e acum**, după bonus: toate programele, map-urile și modulele. Detaliile fiecărei funcționalități sunt în [REPORT.md](REPORT.md) și în `FAZA0.md`–`FAZA6.md`.

Acest document explică cum sunt organizate piesele proiectului, cum comunică între ele și ce se întâmplă, pas cu pas, de la `bazel build` până la linia JSON din `results/`.

---

## 1. Imaginea de ansamblu

Proiectul are două lumi complet separate, care se întâlnesc **doar în kernel**:

1. **Workload-urile** (`market-data/`, `cpu-intensive/`, `io-intensive/`): perechi producer → consumer care își trimit date prin IPC. Sunt „pacienții”.
2. **Observer-ul** (`observer/`): un program eBPF care se atașează la un PID și măsoară ce face acel proces din punctul de vedere al kernelului. Este „aparatul de măsură”.

Nu există nicio legătură de cod între ele: observer-ul nu include headere din workload-uri și workload-urile nu știu că sunt observate. Legătura este doar la rulare, prin **PID**.

```text
┌──────────────────────────────── USER SPACE ─────────────────────────────────┐
│                                                                             │
│   ┌────────────┐   IPC (shm / unix socket / TCP)   ┌────────────┐           │
│   │  producer  │ ────────────────────────────────► │  consumer  │           │
│   └─────┬──────┘                                   └─────┬──────┘           │
│         │ syscalls                                       │ syscalls         │
│         │ (send, write, futex...)                        │ (recv, futex,    │
│         │                                                │  write, fsync)   │
│                                                                             │
│   ┌──────────────────────────┐                                              │
│   │ observer (main.c)        │  ← pornit cu PID-ul consumer-ului            │
│   │  - încarcă programele BPF│                                              │
│   │  - citește map-urile/1s  │ ──► stdout ──► results/<wl>-<ipc>-<rol>.json │
│   └──────────▲───────────────┘                                              │
└──────────────┼──────────────────────────────────────────────────────────────┘
               │ bpf() syscall: citire map-uri
┌──────────────┼──────────────────── KERNEL ──────────────────────────────────┐
│              │                                                              │
│   ┌──────────┴──────────┐        ┌───────────────────────────────────────┐  │
│   │      BPF maps       │ ◄───── │ programe eBPF (observer.bpf.c)        │  │
│   │  syscall_start      │        │  atașate pe tracepoints:              │  │
│   │  stats (per-CPU)    │        │   raw_syscalls/sys_enter              │  │
│   └─────────────────────┘        │   raw_syscalls/sys_exit               │  │
│                                  │   sched/sched_process_exit            │  │
│                                  │  filtru: tgid == target_tgid          │  │
│                                  └───────────────▲───────────────────────┘  │
│                                                  │ se declanșează la ORICE  │
│                                                  │ syscall din sistem       │
└──────────────────────────────────────────────────┴──────────────────────────┘
```

Aceeași imagine, ca diagramă Mermaid (GitHub o desenează automat):

```mermaid
flowchart LR
    subgraph US[User space]
        P[producer] -- IPC --> C[consumer]
        O[observer<br/>main.c]
    end
    subgraph K[Kernel]
        TP[tracepoints<br/>sys_enter / sys_exit<br/>sched_process_exit]
        BPF[programe eBPF<br/>observer.bpf.c]
        M[(BPF maps<br/>syscall_start<br/>stats per-CPU)]
    end
    P -- syscalls --> TP
    C -- syscalls --> TP
    TP --> BPF
    BPF -- "filtrează după target_tgid<br/>actualizează" --> M
    O -- "load + attach<br/>(o singură dată)" --> BPF
    M -- "citire la fiecare 1s" --> O
    O -- "JSON / secundă" --> R[results/*.json]
```

---

## 2. Structura directoarelor

```text
ebpf-observer/
├── MODULE.bazel, .bazelversion   # workspace Bazel (rules_cc), versiune fixată
├── run.sh                        # un experiment complet: workload + observer
├── REPORT.md                     # analiza și descrierea funcționalităților
├── example/                      # contor minimal de syscall-uri: punctul de start
├── observer/                     # observer-ul
│   ├── observer.h                # tipuri comune kernel ↔ user
│   ├── observer.bpf.c            # map-urile, syscall-urile, ciclul de viață
│   ├── sched.bpf.h, syscall.bpf.h, mem.bpf.h, io.bpf.h, app.bpf.h
│   │                             # fragmentele BPF, pe domenii
│   ├── main.c, cli.c, log.c, output.c, targets.c, events.c,
│   │   syscalls.c, io.c, fds.c, app.c, selfstats.c, obs.h
│   │                             # user space, pe module
│   ├── syscall_names.awk         # generează tabelul număr → nume de syscall
│   └── BUILD.bazel               # pipeline-ul de build eBPF
├── market-data/                  # workload de referință (100 de mesaje)
├── cpu-intensive/                # consumer care calculează mult
├── io-intensive/                 # consumer care scrie mult pe disc
│   └── <variantă>/               # shm/, unix-sock/, net-sock/ (+ net-sock-iovec/)
│       ├── producer.c
│       ├── consumer.c
│       └── include/utils.h       # structura pachetului, constante IPC
├── market-data-long/             # market-data cu 3 milioane de mesaje (adăugat)
├── scenarios/                    # copie configurabilă a market-data (adăugat)
├── testloads/                    # programe mici cu comportament cunoscut (adăugat)
├── scripts/                      # rulare în serie, scenarii, validare, tabele, grafice
├── results/                      # ieșirile observer-ului (livrabile)
└── plots/                        # graficele făcute din results/
```

---

## 3. Pipeline-ul de build pentru eBPF

Un program eBPF are două jumătăți compilate diferit: una pentru **mașina virtuală BPF din kernel**, una pentru **CPU-ul normal**. `observer/BUILD.bazel` (și `example/BUILD.bazel`) le leagă prin patru pași:

```text
 /sys/kernel/btf/vmlinux                      (tipurile kernelului care rulează)
          │
          │  ① genrule vmlinux_h:  bpftool btf dump ... format c
          ▼
      vmlinux.h ─────────────┐                 (toate structurile kernelului)
                             │
 observer.bpf.c ─────────────┤  ② genrule observer_bpf_o:
 observer.h ─────────────────┤     clang -O2 -g -target bpf
                             ▼
                      observer.bpf.o           (bytecode BPF, format ELF)
                             │
                             │  ③ genrule observer_skel_h:
                             │     bpftool gen skeleton
                             ▼
                      observer.skel.h          (bytecode-ul încorporat ca array
                             │                  + funcții observer_bpf__open/
                             │                  load/attach/destroy generate)
 main.c ─────────────────────┤
 observer.h ─────────────────┤  ④ cc_binary observer:  gcc ... -lbpf
                             ▼
              bazel-bin/observer/observer      (un singur executabil)
```

De reținut:
- `vmlinux.h` se generează din **kernelul pe care faci build-ul** (de aceea are tag-urile `no-cache`/`no-sandbox`): fiecare mașină își generează propriul header.
- **Skeleton-ul** este ce face legătura: bytecode-ul BPF ajunge *în interiorul* executabilului, deci nu trebuie distribuit separat un fișier `.o`.
- `observer.h` intră în **ambele** compilări, deci structura `syscall_stats` are exact același layout de memorie în kernel și în user space. Altfel citirea map-ului ar da gunoi.

---

## 4. Observer-ul în detaliu

### 4.1 Ciclul de viață (main.c)

```text
 main(PID)
   │
   ├─ libbpf_num_possible_cpus()  → câte CPU-uri (pentru map-ul per-CPU)
   ├─ observer_bpf__open()        → parsează bytecode-ul din skeleton
   ├─ skel->rodata->target_tgid = PID     ← configurare ÎNAINTE de load
   ├─ observer_bpf__load()        → verifier-ul kernelului validează programele,
   │                                se creează map-urile
   ├─ observer_bpf__attach()      → programele se agață de tracepoints
   │
   └─ buclă la fiecare 1s:
        ├─ read_totals()   → citește stats[0] de pe toate CPU-urile, le adună  (TODO 6)
        ├─ delta = cur - prev                                                  (TODO 5)
        ├─ prev = cur
        └─ print_sample()  → o linie JSON pe stdout
   Ctrl-C / SIGTERM → observer_bpf__destroy() (detașare + eliberare)
```

`target_tgid` este o variabilă `const volatile` din secțiunea `.rodata`. Valoarea ei se scrie înainte de load, iar verifier-ul o vede ca **constantă**, deci filtrul `tgid == target_tgid` costă practic nimic.

### 4.2 Partea din kernel (observer.bpf.c)

Măsurăm **durata fiecărui syscall**: momentul intrării, momentul ieșirii, iar diferența ajunge în histogramă.

```text
 Thread T al procesului țintă:

 user ──────┐                              ┌────── user
            │ sys_enter                    │ sys_exit (ret)
            ▼                              │
 kernel     ●━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━●
            │◄────────── durata ──────────►│
            │                              │
   on_sys_enter (TODO 2)          on_sys_exit (TODO 3)
   syscall_start[pid_tgid] = now  start = syscall_start[pid_tgid]
                                   ├─ lipsă? → unmatched_exits++
                                   ├─ d = now - start
                                   ├─ delete syscall_start[pid_tgid]
                                   ├─ duration_hist[bucket(d)]++   (TODO 1)
                                   └─ ret < 0 ? → errors++

   on_thread_exit (TODO 4): delete syscall_start[pid_tgid]
   (un thread care moare în mijlocul unui syscall ar lăsa o intrare orfană)
```

**De ce cheia este `pid_tgid` (pe 64 de biți) și nu PID-ul procesului?**
`bpf_get_current_pid_tgid()` întoarce `(tgid << 32) | tid`. Partea de sus (tgid) este PID-ul procesului și o folosim la filtrare. Partea de jos (tid) identifică **thread-ul**. Două thread-uri ale aceluiași proces pot fi simultan în syscall-uri diferite, așa că intrarea și ieșirea trebuie potrivite per thread.

**Bucket-urile histogramei** (`SYSCALL_HIST_BUCKETS = 5`):

```text
 bucket:   [0]       [1]        [2]       [3]        [4]
 durată:  <10µs    <100µs     <1ms      <10ms     >=10ms
          rapid ◄──────────────────────────────────► a blocat / a așteptat
```

Durata include **tot** timpul dintre intrare și ieșire: execuția în kernel, plus timpul în care thread-ul a dormit (de exemplu `recv` care așteaptă date, `futex` care așteaptă un mutex) sau a așteptat un CPU liber.

### 4.3 Map-urile

| Map | Tip | Cheie → valoare | Rol |
| --- | --- | --- | --- |
| `syscall_start` | `HASH`, 16384 intrări | `pid_tgid` → timestamp (ns) | starea temporară „thread-ul X e în syscall din momentul T” |
| `stats` | `PERCPU_ARRAY`, 1 intrare | `0` → `struct syscall_stats` | contoarele cumulative |

**De ce `PERCPU_ARRAY`?** Syscall-urile se termină simultan pe mai multe CPU-uri. Cu un map obișnuit, toate CPU-urile ar scrie în aceeași memorie, ceea ce cere operații atomice și cache-line bouncing. Cu per-CPU, fiecare CPU are propria copie și incrementează fără sincronizare. Costul se mută în user space, la citire:

```text
  kernel:  CPU0: {hist, errors...}   CPU1: {...}   CPU2: {...}   CPU3: {...}
                     │                   │             │             │
  user:    bpf_map__lookup_elem(stats, 0) → array cu ncpus elemente
                     └─────── stats_add() pentru fiecare ───────────┘
                                         ▼
                                  total cumulativ
                                         │  minus totalul de acum 1s
                                         ▼
                                delta pe interval → JSON
```

**De ce contoare cumulative și delta în user space?** Kernelul doar adună, nu resetează niciodată, deci nu există niciun race la reset între BPF și user space. Intervalul îl stabilește exclusiv `main.c`.

### 4.4 Contoarele de diagnostic

| Câmp | Când crește | Ce înseamnă |
| --- | --- | --- |
| `unmatched_exits` | `sys_exit` fără `sys_enter` înregistrat | observer-ul s-a atașat în timp ce thread-ul era deja într-un syscall (normal la început, de exemplu un `recv` blocat) |
| `start_failures` | `bpf_map_update_elem` pe `syscall_start` eșuează | map-ul e plin (peste 16384 de thread-uri simultan în syscall) |
| `syscall_errors` | `ret < 0` | syscall-ul a întors eroare (`-EAGAIN`, `-EINTR`...). Nu e neapărat un bug |

### 4.5 Formatul ieșirii

```json
{"timestamp":1765300000,"pid":1234,"syscall_count":5021,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[4980,35,6,0,0]}
```

`syscall_count` nu se numără separat: este suma bucket-urilor histogramei.

---

## 5. Workload-urile

### 5.1 Model comun

Toate sunt **single-threaded**: un proces producer și un proces consumer. Producer-ul pornește primul, pentru că el creează obiectul de shm sau socket-ul de ascultare. Consumer-ul se conectează după el.

```text
                     market-data / io-intensive              cpu-intensive
 producer:  citește updates.txt linie cu linie      generează MAX_VALUES_PRODUCED
            → PacketData{timestamp, price, symbol}  numere uint32_t
                         │                                    │
                         ▼ IPC                                ▼ IPC
 consumer:  market-data:  map_set(symbol, price)    collatz_cpu_work(value)
            io-intensive: map_set + write(log)      (calcul pur, fără I/O)
                          + fsync la fiecare mesaj
```

| Workload | Ce face consumer-ul cu fiecare mesaj | Profil |
| --- | --- | --- |
| **market-data** | actualizează un hashmap `simbol → preț` | ușor, cazul de referință |
| **cpu-intensive** | rulează Collatz pentru 3000–5000 de numere (`COLLATZ_BATCH`) | timpul se duce în user space, puține syscall-uri |
| **io-intensive** | hashmap + `write()` în `updates.log` + `fsync()` (`SYNC_INTERVAL = 1`) | multe syscall-uri, iar `fsync` așteaptă discul, deci syscall-uri lungi |

### 5.2 Cele trei mecanisme IPC

```text
 ── shm ──────────────────────────────────────────────────────────────────
   producer                    /dev/shm/shm-object-name                consumer
      │  shm_open + mmap   ┌──────────────────────────────┐  shm_open + mmap │
      └──────────────────► │ struct Info                  │ ◄────────────────┘
                           │  mutex, cond                 │
         scrie direct  ──► │  packets[100]  (buffer       │ ──► citește direct
         în memorie        │   circular)                  │     din memorie
                           │  nrProduced, nrConsumed      │
                           │  finished                    │
                           └──────────────────────────────┘
   Transferul datelor: ZERO syscall-uri.
   Syscall-uri apar doar la contention: pthread_mutex_lock / pthread_cond_wait
   → futex() când buffer-ul e gol (consumer) sau plin (producer).

 ── unix-sock ─────────────────────────────────────────────────────────────
   producer ── socket(AF_UNIX) bind /tmp/producer_consumer.sock, accept
   consumer ── connect → recv_all() într-o buclă
   Fiecare mesaj: ≥1 send (producer) + ≥1 recv (consumer). Fără stiva TCP/IP.

 ── net-sock ──────────────────────────────────────────────────────────────
   producer ── socket(AF_INET) bind 127.0.0.1:12026, accept
   consumer ── connect → recv_all()
   Ca unix-sock, dar datele trec prin stiva TCP/IP (loopback): mai mult cost
   în kernel per syscall.

 ── net-sock-iovec (doar io-intensive, nu e în run.sh) ─────────────────────
   Ca net-sock, dar trimite câte 64 de pachete deodată (writev / readv):
   ~64× mai puține syscall-uri pentru aceleași date.
```

### 5.3 Ce ar trebui să vadă observer-ul (ipoteze pentru REPORT.md)

```text
                    nr. syscall-uri/s        unde cad în histogramă
                    ─────────────────        ───────────────────────────────
 shm                mic (doar futex)         puține, dar unele lungi (așteptare)
 unix-sock          mare (recv/msg)          majoritatea <10µs
 net-sock           mare (recv/msg)          <10µs / <100µs (stiva TCP)
 net-sock-iovec     mic (batch)              mai lungi per apel, mult mai puține

 cpu-intensive      mic                      consumer-ul e rar în kernel
 io-intensive       mare                     coadă lungă de la fsync (≥1ms)
```

Acestea sunt **așteptări**, nu rezultate. Raportul trebuie să le confirme sau să le infirme cu datele din `results/`.

> Atenție: și `printf` din consumer face syscall-uri (`write` pe stdout). `run.sh` redirecționează stdout în `/dev/null`, deci stdout nu este terminal, libc folosește buffering complet și `write`-urile sunt rare. Rulat manual în terminal, consumer-ul ar face câte un `write` per linie, ceea ce schimbă rezultatele.

---

## 6. Un experiment complet: `run.sh`

```text
 ./run.sh io-intensive net consumer
    │
    ├─ bazel build //...
    ├─ cd io-intensive/net-sock/           (fișierele de input au cale relativă)
    ├─ io-net-producer &         → PID P   (creează socket-ul, așteaptă accept)
    ├─ sleep 0.5
    ├─ ( kill -STOP $BASHPID; exec io-net-consumer ) &   → PID C, oprit înainte de exec
    ├─ sudo observer C > fișier temporar în results/ &
    ├─ așteaptă linia meta       (observer-ul o scrie după ce s-a atașat)
    ├─ kill -CONT C                       (consumer-ul pornește, deja observat)
    │
    ├─ wait -n                            (pentru fiecare proces, inclusiv observer-ul)
    ├─ verifică dacă există eșantioane
    └─ mută fișierul temporar în results/io-intensive-net-consumer.json
```

```mermaid
sequenceDiagram
    participant R as run.sh
    participant P as producer
    participant C as consumer
    participant O as observer
    participant K as kernel (BPF)
    R->>P: pornește
    R->>C: pornește oprit (SIGSTOP înainte de exec)
    R->>O: sudo observer PID_C
    O->>K: load + attach, PID_C în map-ul targets
    O->>R: linia meta
    R->>C: SIGCONT
    C->>P: connect / shm_open
    loop fiecare mesaj
        P->>C: date prin IPC
        C->>K: syscall → sys_enter/sys_exit → actualizează maps
    end
    loop fiecare interval
        O->>K: citește map-urile
        O->>R: linii JSON în fișierul temporar
    end
    C-->>R: exit
    P-->>R: exit
    O-->>R: iese singur după ultimul eșantion
    R->>R: verifică eșantioanele și salvează rezultatul în results/
```

**De ce pornește oprit procesul observat.** Atașarea durează ~0,3 s, iar `market-data` își termină cele 100 de mesaje în câteva milisecunde: atașat după pornire, observer-ul nu mai găsea procesul. Procesul observat (consumer-ul, producer-ul sau amândoi, după rol) e pornit într-un subshell care își trimite singur `SIGSTOP` înainte de `exec`. `run.sh` îi dă `SIGCONT` abia după ce observer-ul a scris linia `meta`. Fișierul acoperă astfel procesul de la prima instrucțiune până la ieșire, fără `unmatched_exits`. Prețul: timpul petrecut oprit apare ca timp off-CPU blocat în primul eșantion (~50 ms; ~550 ms la rolul `both`, unde consumer-ul așteaptă și cele 0,5 s lăsate producer-ului).

La o eroare de pornire, la terminarea cu eroare a unui proces sau în lipsa eșantioanelor, scriptul întoarce un cod nenul și păstrează rezultatul anterior.

Cu rolul `both`, observer-ul primește ambele PID-uri și scrie câte o linie `sample` pentru fiecare proces. Variabilele de mediu (`OBSERVER_ARGS`, `RUN_NAME`, `RESULTS_DIR`, `CONSUMER_CGROUP`, `WORKLOAD_BIN`, `SC_*`) sunt descrise în antetul scriptului.

---

## 7. Observer-ul final (după bonus)

Nucleul din secțiunea 4 a rămas: durata unui syscall se măsoară între `sys_enter` și `sys_exit`, contoarele sunt cumulative și per-CPU, iar user space face diferența pe interval. În jurul lui s-au adăugat ținte multiple, stare per thread, evenimente individuale și programe pe alte tracepoint-uri.

```mermaid
flowchart LR
    subgraph K["Kernel"]
        SYS["raw_syscalls<br/>sys_enter / sys_exit"]
        SCH["sched_switch, wakeup,<br/>migrate_task"]
        LIFE["sched_process_fork,<br/>exit, exec"]
        MEM["handle_mm_fault,<br/>kmem/rss_stat"]
        BLK["block_io_start,<br/>rq_issue, rq_complete"]
        UP["uprobes: work_publish,<br/>work_start, work_finish"]
        IT["iter/task"]
        TG[("targets")]
        TH[("threads")]
        ST[("stats")]
        OTH[("sc_stats, fd_stats,<br/>rss, app, blk_devs")]
        RB[("events<br/>ring buffer")]
    end
    subgraph U["User space (observer)"]
        MAIN["main.c<br/>buclă de eșantionare"]
        TS["targets.c"]
        EV["events.c"]
        OUT["output.c<br/>JSON Lines"]
    end
    SYS --> TH & ST & OTH & RB
    SCH --> TH & ST
    LIFE --> TG & TH & RB
    MEM --> ST & OTH
    BLK --> ST & OTH
    UP --> ST & OTH
    IT -- "la cerere" --> TS
    TS --> TG & TH
    ST & OTH -- "la fiecare interval" --> MAIN
    RB -- "ring_buffer__poll" --> EV
    MAIN & EV --> OUT
```

### 7.1 Programele BPF

| Program | Punct de atașare | Fișier | Ce face |
|---|---|---|---|
| `on_sys_enter`, `on_sys_exit` | `tracepoint/raw_syscalls/sys_enter`, `sys_exit` | `observer.bpf.c` | durata syscall-ului, histograma, erorile; la ieșire și tabelul per syscall, bytes de I/O, I/O pe descriptor, evenimentul de syscall lent (`syscall.bpf.h`, `io.bpf.h`) |
| `on_fork`, `on_task_exit`, `on_exec` | `tp_btf/sched_process_fork`, `exit`, `exec` | `observer.bpf.c` | thread-uri și procese noi (`--tree`, modul spawn), `thread_start` / `thread_exit` / `process_*`, curățarea stării |
| `dump_tasks` | `iter/task` | `observer.bpf.c` | rulat la cerere: traduce PID-urile din namespace în tgid-uri globale, găsește thread-urile și descendenții, dă starea de pornire (pe CPU / runnable, timp de CPU, RSS) |
| `on_switch`, `on_wakeup`, `on_wakeup_new`, `on_migrate` | `tp_btf/sched_switch`, `sched_wakeup`, `sched_wakeup_new`, `sched_migrate_task` | `sched.bpf.h` | timp pe CPU, comutări voluntare / involuntare, întârziere runnable, off-CPU, migrări |
| `on_fault_enter`, `on_fault_exit` | `fentry` / `fexit` pe `handle_mm_fault` | `mem.bpf.h` | page faults minore / majore și durata lor |
| `on_rss_stat` | `tracepoint/kmem/rss_stat` | `mem.bpf.h` | memoria rezidentă pe categorii |
| `on_io_start`, `on_rq_issue`, `on_rq_complete` | `tp_btf/block_io_start`, `block_rq_issue`, `block_rq_complete` | `io.bpf.h` | cererile de disc ale procesului și latența lor; totaluri pe dispozitiv |
| `on_work_publish`, `on_work_start`, `on_work_finish` | uprobes pe marcajele din binarele date cu `--app` | `app.bpf.h` | latența mesajului, timpul de procesare, adâncimea cozii |

Toate programele filtrează la fel: caută tgid-ul global în `targets` (sau tid-ul în `threads`) și ies imediat dacă procesul nu e observat.

### 7.2 Map-urile

| Map | Tip | Cheie → valoare | Rol |
|---|---|---|---|
| `targets` | HASH | tgid global → `{slot, PID în namespace, flags}` | ce procese sunt observate; filtrul tuturor programelor |
| `threads` | HASH | tid global → `struct thread_state` | starea per thread: syscall-ul în curs, timestamp-urile de scheduler, fault-ul în curs, mesajul în lucru |
| `stats` | PERCPU_ARRAY | slot → `struct proc_stats` | toate contoarele cumulative ale unui proces (doar `__u64`) |
| `sc_stats` | PERCPU_HASH | `{slot, nr}` → `struct sc_stat` | număr, erori, timp total și maxim pe interval pentru fiecare syscall |
| `io_class` | ARRAY | număr de syscall → citire / scriere | completat de user space după numele syscall-urilor |
| `fd_stats` | LRU_HASH | `{slot, fd, inode}` → bytes, operații, tip, nume | I/O pe descriptor |
| `rss` | ARRAY | slot → bytes pe categorii | valoare instantanee |
| `app` | ARRAY | slot → ultimul ID publicat / început | valoare instantanee, pentru `queue_depth` |
| `rq_start` | HASH | adresa cererii de disc → proprietar, momentul trimiterii | latența block I/O |
| `blk_devs` | PERCPU_HASH | dispozitiv → cereri, bytes, histogramă | liniile `block_device` |
| `events` | RINGBUF | `struct event` | evenimente individuale: ciclul de viață, syscall-uri lente (cu stivă la `--stacks`) |

Un proces observat primește un **slot** (un index), care nu se refolosește. Contoarele cumulative stau în `stats[slot]`, deci adunarea pe CPU-uri și diferența pe interval din user space sunt aceleași pentru orice metrică. Valorile instantanee (RSS, pozițiile din coadă) au map-uri separate, pentru că din ele nu se face diferență.

### 7.3 User space

| Fișier | Rol |
|---|---|
| `main.c` | încărcare, atașare, bucla de eșantionare pe termene `CLOCK_MONOTONIC`, `ring_buffer__poll` între eșantioane |
| `cli.c` | opțiunile din linia de comandă |
| `log.c` | niveluri de log, fișier de log, mesajele libbpf |
| `output.c` | writer-ul JSON Lines (`jw_*`), liniile `meta` și `sample` |
| `targets.c` | lista de ținte, rularea iteratorului, modul spawn, corecția pentru intervalele în curs |
| `events.c` | evenimentele din ring buffer, lista celor mai lente syscall-uri, alertele |
| `syscalls.c` | tabelul per syscall pe interval, numele syscall-urilor |
| `io.c`, `fds.c` | clasele de I/O, liniile `block_device`, tabelul `io[]` pe descriptor |
| `app.c` | `--app`: verificarea binarului, atașarea uprobes, `queue_depth` |
| `selfstats.c` | `--self-stats`: costul programelor BPF și al procesului observer |

### 7.4 Ieșirea

Un fișier are o linie JSON pe obiect, deosebite prin cheia `event`: o linie `meta` (setările rulării), câte o linie `sample` pe proces la fiecare interval, evenimente individuale (`thread_start`, `thread_exit`, `process_start`, `process_exec`, `process_exit`, `latency_alert`), linii `block_device` și, cu `--self-stats`, linii `observer_stats`. Cheile cerute de enunț (`syscall_count`, `syscall_errors`, `unmatched_exits`, `start_failures`, `syscall_duration_histogram`) au rămas neschimbate în linia `sample`. Lista completă a cheilor e în [REPORT.md](REPORT.md).

### 7.5 Cum se adaugă o metrică

```text
 metrică nouă
   ├─ observer.h       → contor __u64 nou în struct proc_stats
   │                     (o valoare instantanee primește map propriu)
   ├─ *.bpf.h          → programul o actualizează prin slot: slot_stats(slot)
   ├─ output.c         → o linie în print_sample(), cu numele din observer/README.md
   └─ nimic altceva: adunarea pe CPU-uri și diferența pe interval sunt generice
```

Structurile mari nu stau pe stiva BPF (limita e de 512 bytes): se folosesc valori din map sau `bpf_ringbuf_reserve`.
