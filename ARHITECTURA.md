# Arhitectura proiectului eBPF Observer

> Secțiunea 4 descrie observer-ul de după TODO 1–6. Faza 0 a bonusului (mai multe procese, map-ul `threads`, ring buffer, opțiuni CLI, logging, modul spawn) a schimbat map-urile și împărțirea pe fișiere: vezi [FAZA0.md](FAZA0.md). Metricile de scheduler (Faza 1) sunt descrise în [FAZA1.md](FAZA1.md), iar fazele următoare în `FAZA2.md`–`FAZA5.md`; stadiul la zi e în [PROGRES.md](PROGRES.md).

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
├── run.sh                        # orchestrează un experiment complet
├── example/                      # contor minimal de syscall-uri: punctul de start
├── observer/                     # ← AICI se lucrează
│   ├── observer.h                # tipuri comune kernel ↔ user
│   ├── observer.bpf.c            # partea din kernel (TODO 1–4)
│   ├── main.c                    # partea din user space (TODO 5–6)
│   └── BUILD.bazel               # pipeline-ul de build eBPF
├── market-data/                  # workload de referință
├── cpu-intensive/                # consumer care calculează mult
└── io-intensive/                 # consumer care scrie mult pe disc
    └── <variantă>/               # shm/, unix-sock/, net-sock/ (+ net-sock-iovec/)
        ├── producer.c
        ├── consumer.c
        └── include/utils.h       # structura pachetului, constante IPC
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
    ├─ io-net-consumer &         → PID C   (se conectează, începe fluxul)
    ├─ sudo observer C > results/io-intensive-net-consumer.json &
    │
    ├─ wait C P                           (până se termină workload-ul)
    ├─ sleep 1.5                          (ultimul interval complet)
    └─ trap EXIT → kill observer
```

```mermaid
sequenceDiagram
    participant R as run.sh
    participant P as producer
    participant C as consumer
    participant O as observer
    participant K as kernel (BPF)
    R->>P: pornește
    R->>C: pornește (după 0.5s)
    C->>P: connect / shm_open
    R->>O: sudo observer PID_C
    O->>K: load + attach (target_tgid = PID_C)
    loop fiecare mesaj
        P->>C: date prin IPC
        C->>K: syscall → sys_enter/sys_exit → actualizează maps
    end
    loop fiecare secundă
        O->>K: citește stats (per-CPU)
        O->>R: linie JSON → results/*.json
    end
    C-->>R: exit
    R->>O: kill (trap EXIT)
```

Observer-ul se atașează **după** ce consumer-ul a pornit, deci primele syscall-uri sunt ratate și pot apărea câteva `unmatched_exits` la început. E normal.

---

## 7. Puncte de extensie (bonus)

> Primele două puncte de mai jos (mai multe procese, ring buffer) sunt implementate în Faza 0, iar „metrică nouă” se face acum altfel (fără `stats_add`/`stats_sub`): vezi [FAZA0.md](FAZA0.md#cum-se-adaugă-o-metrică-nouă).

Arhitectura e gândită să crească pe aceleași axe:

```text
 metrică nouă (ex. context switches)
   ├─ observer.h       → câmp nou în struct syscall_stats (sau struct nou)
   ├─ observer.bpf.c   → program nou pe tracepoint (sched/sched_switch)
   ├─ main.c           → stats_add / stats_sub / print_sample
   └─ JSON             → cheie cu numele din observer/README.md

 mai multe procese     → target_tgid (constantă) devine un HASH map de PID-uri
 evenimente individuale → BPF_MAP_TYPE_RINGBUF (thread_start/exit, alerte de latență)
 per-syscall           → map indexat după ctx->id (numărul syscall-ului)
```

Toate metricile suplimentare și tracepoint-urile sugerate sunt descrise în `observer/README.md`.
