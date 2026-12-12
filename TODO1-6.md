# TODO 1–6 și fixul de PID namespace

Document despre ce face observer-ul (`observer/`), cum sunt acoperite TODO-urile 1–6 din `observer/README.md`, ce s-a adăugat după și de ce.

> Marcajele `TODO` nu mai apar în cod. Maparea de mai jos urmărește descrierea din `observer/README.md`: TODO 1–4 în `observer.bpf.c`, TODO 5–6 în `main.c`.

## Privire de ansamblu

```mermaid
flowchart LR
    subgraph K["Kernel (observer.bpf.c)"]
        E["tracepoint<br/>raw_syscalls/sys_enter"] -->|"TODO 1: salvează ts"| M1[("syscall_start<br/>HASH pid_tgid → ts")]
        X["tracepoint<br/>raw_syscalls/sys_exit"] -->|"TODO 2: now − ts"| M1
        X -->|"TODO 3: bucket"| M2[("stats<br/>PERCPU_ARRAY")]
        X -->|"TODO 4: ret &lt; 0"| M2
        T["tracepoint<br/>sched_process_exit"] -->|"curăță thread-ul"| M1
    end
    subgraph U["User space (main.c)"]
        R["TODO 5: însumează<br/>valorile per-CPU"] --> D["TODO 6: delta față<br/>de eșantionul anterior"]
        D --> J["o linie JSON / secundă"]
    end
    M2 --> R
```

Contoarele din kernel sunt **cumulative**. Valorile pe interval se obțin în user space, prin diferența dintre două citiri.

## Structura datelor (`observer.h`)

```c
struct syscall_stats {
	__u64 duration_hist[5];   /* <10us, <100us, <1ms, <10ms, >=10ms */
	__u64 errors;             /* return negativ */
	__u64 unmatched_exits;    /* exit fără enter înregistrat */
	__u64 start_failures;     /* ts-ul de intrare nu a putut fi stocat */
};
```

Structura e partajată de kernel și user space. Toate câmpurile sunt `__u64`, deci nu apare padding. Dimensiunea e aceeași în ambele părți.

## TODO 1–4 — `observer.bpf.c`

| TODO | Ce face | Unde |
|---|---|---|
| 1 | La `sys_enter` salvează `bpf_ktime_get_ns()` în `syscall_start`, cu cheia `pid_tgid` (per thread). Dacă `update_elem` eșuează, crește `start_failures`. | `on_sys_enter` |
| 2 | La `sys_exit` caută timestamp-ul de intrare și calculează `now − start`. Dacă lipsește, crește `unmatched_exits`. Apoi șterge intrarea. | `on_sys_exit` |
| 3 | Pune durata într-unul din cele 5 bucket-uri, după `duration_bucket()` (praguri 10 µs, 100 µs, 1 ms, 10 ms). | `on_sys_exit`, `duration_bucket` |
| 4 | Dacă `ctx->ret < 0`, crește `errors`. | `on_sys_exit` |

Mai există un program, `sched_process_exit`, care șterge din `syscall_start` intrarea unui thread care moare în mijlocul unui syscall. Fără el, harta ar putea acumula intrări orfane.

Filtrarea după proces se face cu `is_target()`, pe baza lui `const volatile target_tgid`, setat din user space prin `skel->rodata` înainte de load.

## TODO 5–6 — `main.c`

- **TODO 5 (însumare per-CPU):** `read_totals()` citește cheia 0 din `stats`. Pentru un `PERCPU_ARRAY`, `bpf_map__lookup_elem` umple câte o valoare pe CPU, deci buffer-ul are `ncpus` elemente (`libbpf_num_possible_cpus()`). `stats_add()` le însumează.
- **TODO 6 (delta pe interval):** `delta = cur; stats_sub(&delta, &prev); prev = cur;`. Asta transformă contoarele cumulative în valori pe secundă.

`print_sample()` scrie linia JSON. `syscall_count` este suma bucket-urilor histogramei, deci cele două sunt consistente prin construcție.

```json
{"timestamp":1797070655,"pid":42281,"syscall_count":1049339,"syscall_errors":0,
 "unmatched_exits":0,"start_failures":0,
 "syscall_duration_histogram":[1048216,1062,56,5,0]}
```

## Fixul: filtrare în PID namespace

### Problema

Rulat într-un container (PID namespace propriu), observer-ul pornea corect, dar toate valorile ieșeau **0**. Programele BPF rulau (~1,6 milioane de execuții), dar filtrul nu se potrivea niciodată.

- `bpf_get_current_pid_tgid()` întoarce PID-ul din namespace-ul **inițial**.
- `argv[1]` e PID-ul din namespace-ul containerului, adică cel din `ps`.
- Cele două valori diferă, deci `is_target()` era mereu fals.

Pe o mașină fără containere cele două coincid și nu apărea problema.

```mermaid
flowchart LR
    subgraph Inainte["Înainte"]
        A1["argv[1] = 6882<br/>(PID în container)"] --> C1{"== tgid din kernel<br/>(PID global)?"}
        C1 -->|"nu"| Z["syscall_count = 0"]
    end
    subgraph Dupa["După"]
        A2["argv[1] = 6882<br/>(PID în container)"] --> C2{"bpf_get_ns_current_pid_tgid<br/>(dev, ino) → tgid în același ns"}
        C2 -->|"da"| OK["numără syscall-urile"]
    end
```

### Soluția

**`observer.bpf.c`** — două constante noi în `.rodata` și un `is_target()` nou:

```c
const volatile __u64 pidns_dev;
const volatile __u64 pidns_ino;

static __always_inline bool is_target(void)
{
	struct bpf_pidns_info ns;

	if (bpf_get_ns_current_pid_tgid(pidns_dev, pidns_ino, &ns, sizeof(ns)))
		return false;
	return ns.tgid == target_tgid;
}
```

Cheia din `syscall_start` rămâne `bpf_get_current_pid_tgid()`. E doar un identificator unic per thread, deci nu trebuie să coincidă cu PID-ul din container.

**`main.c`** — înainte de load:

```c
struct stat st;
stat("/proc/self/ns/pid", &st);
skel->rodata->pidns_dev = st.st_dev;
skel->rodata->pidns_ino = st.st_ino;
```

`stat()` identifică namespace-ul în care rulează observer-ul. Nu e o metrică citită din `/proc`, deci nu încalcă restricția temei. Pe host, namespace-ul e cel inițial și comportamentul e neschimbat.

### Verificare

Pe un proces Python care face `os.stat` în buclă, rezultatul a fost de ~840–920 mii de syscall-uri pe secundă, cu 0 erori. Înainte de fix, același test dădea 0.

## Workload nou: `market-data-long`

Workload-ul original `market-data` citește `updates.txt` cu 100 de linii și se termină în ~30 ms. Observer-ul eșantionează o dată pe secundă și pornește după consumer, deci nu prindea nimic. Workload-urile existente nu pot fi modificate, deci am adăugat unul nou:

- `market-data-long/` conține copii ale variantelor `shm`, `unix-sock` și `net-sock`, cu binare `mdl-*`. Codul sursă e identic cu originalul.
- `market-data-long/gen-updates.sh [linii]` generează `updates.txt` (implicit 3 milioane de linii, ~25 MB), în același format. Fișierul e în `.gitignore`.
- `run.sh` acceptă `market-data-long` și generează fișierul dacă lipsește.

```console
./run.sh market-data-long unix consumer
```

### Rezultat (`results/market-data-long-unix-consumer.json`)

Syscall-uri pe secundă pentru consumer-ul pe socket unix. Ultimul sample e 0, pentru că procesul s-a terminat.

```mermaid
xychart-beta
    title "syscall_count pe secundă (market-data-long, unix, consumer)"
    x-axis ["t+0", "t+1", "t+2", "t+3"]
    y-axis "syscall-uri" 0 --> 1200000
    bar [1049339, 1106082, 839736, 0]
```

Distribuția duratelor, însumată pe toate sample-urile:

| Bucket | Număr |
|---|---|
| < 10 µs | 2.991.443 |
| 10–100 µs | 3.560 |
| 100 µs – 1 ms | 143 |
| 1–10 ms | 11 |
| ≥ 10 ms | 0 |

Peste 99,8 % din syscall-uri durează sub 10 µs. Cele lente sunt probabil `recv` care așteaptă producer-ul. `syscall_errors`, `unmatched_exits` și `start_failures` sunt 0 în toate sample-urile.

## Cum rulezi

```console
bazel build //observer
sudo ./bazel-bin/observer/observer <PID>
./run.sh market-data-long unix consumer
```

Dacă `tracefs` nu e montat (de exemplu în container), atașarea eșuează cu `No such file or directory`:

```console
mount -t tracefs nodev /sys/kernel/tracing
```
