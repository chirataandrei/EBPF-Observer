# Faza 4: memorie și I/O

Ce s-a adăugat în Faza 4 din [PLAN.md](PLAN.md): page faults, memoria rezidentă (RSS), bytes și operații de I/O (total și pe descriptor) și latența cererilor de disc. Faza se sprijină pe ce există din [FAZA0.md](FAZA0.md) (sloturi, `thread_state`, iteratorul de task-uri, modul spawn) și pe histogramele de latență din [FAZA1.md](FAZA1.md).

Puncte din lista de bonus acoperite:

| Punct din lista de bonus | Unde |
|---|---|
| page faults (minor / major) și durata lor | 4.1: `observer/mem.bpf.h` |
| memoria procesului (RSS) | 4.2: `observer/mem.bpf.h` |
| bytes citiți / scriși și numărul de operații de I/O | 4.3: `observer/io.bpf.h` |
| I/O pe resursă (fișier, socket, pipe) | 4.4: `observer/io.bpf.h`, `observer/fds.c` |
| latența block I/O | 4.5: `observer/io.bpf.h`, `observer/io.c` |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| teste | `testloads/pf-touch.c`, `testloads/io-lab.c` | `pf-touch and io-lab test programs` |
| 4.1, 4.2, 4.3, 4.5 | page faults, RSS, bytes și operații, latența block I/O | `page faults, resident memory, io bytes and operations, block io latency` |
| validare | `scripts/validate-mem-io.py` | `memory and io validation script` |
| 4.4, 4.5 | `--per-fd`, tabelul `io[]`; proprietarul unei cereri de disc se ia la trimitere | `per-resource io accounting, block request owner taken at submit` |
| validare, tabele | verificări pe descriptor; tabelul „Memory and I/O” în `scripts/summarize.py` | `per-descriptor checks in validation, memory and io summary table` |
| 4.6 | acest fișier, `CLAUDE.md`, `PROGRES.md`, `plots/` regenerate | `docs for Phase 4` |

## Cum rulezi

```console
bazel build //...
sudo ./bazel-bin/observer/observer [--per-fd K] PID            # cheile noi apar în fiecare sample
sudo ./bazel-bin/observer/observer -- ./bazel-bin/testloads/pf-touch 25600 1000 2000 5000
sudo ./bazel-bin/observer/observer -- ./bazel-bin/testloads/io-lab 1000 4096 500
sudo scripts/validate-mem-io.py [DIR]      # DIR pe un disc real; implicit /var/tmp
scripts/summarize.py results               # ultimul tabel: memorie și I/O
scripts/plot.py results --keys read_bytes,write_bytes,rss_bytes,minor_page_faults
```

| Opțiune nouă | Ce face |
|---|---|
| `--per-fd K` | în fiecare `sample`, tabelul `io[]` cu cei K descriptori cu cei mai mulți bytes din interval (implicit 4; 0 oprește și colectarea) |

Nu există opțiune pentru page faults, RSS sau block I/O: sunt mereu pornite. Dacă `handle_mm_fault` nu poate fi urmărit pe un kernel, observer-ul pornește fără cheile de page faults și spune asta printr-un avertisment și prin `"page_faults":0` în linia `meta`.

Programe de test (afișează pe stderr ce spune kernelul despre ele):

| Program | Ce face |
|---|---|
| `pf-touch ANON [HOLD_MS [FILE [SHMEM]]]` | atinge `ANON` pagini anonime, `FILE` pagini dintr-un fișier scos din page cache (fault-uri majore) și `SHMEM` pagini partajate, apoi așteaptă `HOLD_MS` |
| `io-lab [BLOCURI [MĂRIME [MESAJE]]]` | scrie și citește un fișier cu `write`/`pwrite`/`writev` și `read`/`pread`, cu `fsync` la fiecare 10 blocuri; trimite mesaje de 64 de bytes printr-un pipe și un `socketpair`; face 7 citiri care eșuează |

## Cum funcționează

### 4.1 Page faults

- `fentry/handle_mm_fault` notează în `thread_state.pf_enter_ns` momentul intrării (dacă nu e deja notat).
- `fexit/handle_mm_fault` citește valoarea întoarsă și numără ca funcția `mm_account_fault` din kernel:
  - o încercare terminată cu `VM_FAULT_RETRY` nu se numără; timpul de intrare rămâne, deci durata include și reluarea;
  - o eroare (`VM_FAULT_ERROR`) nu se numără;
  - e **major** dacă rezultatul are `VM_FAULT_MAJOR` sau dacă fault-ul e o reluare (`FAULT_FLAG_TRIED`); altfel e **minor**.
- Durata intră în `fault_hist[]`, cu aceleași limite ca histogramele de scheduler (`latency_histogram_bounds_us`).
- Cele două programe se atașează manual, după restul: dacă funcția lipsește din BTF sau atașarea eșuează, restul observer-ului merge mai departe.

### 4.2 RSS

- `tracepoint/kmem/rss_stat` dă, la fiecare schimbare, noua valoare în bytes a unui contor (`file`, `anon`, `swap`, `shmem`) pentru `mm`-ul curent. Programul o salvează în map-ul `rss` (ARRAY indexat după slot), doar când `curr` e 1 și procesul e țintă.
- Valoarea de pornire nu poate veni din tracepoint (un proces care nu mai alocă nimic nu mai produce evenimente), așa că se citește direct `mm->rss_stat[k].count`: în iteratorul de task-uri (procese deja pornite), la `fork` (copilul din `--tree`) și la `exec` (spațiu de adrese nou).
- E o valoare instantanee, nu un contor, deci nu stă în `struct proc_stats`: user space o citește din `rss` chiar înainte de a scrie linia.
- `rss_bytes` = file + anon + shmem, ca `VmRSS`.

### 4.3 Bytes și operații

- User space completează map-ul `io_class` (număr de syscall → citire / scriere) **după nume**, din tabelul generat `syscall_names.h`: `read`, `pread64`, `readv`, `preadv`, `preadv2`, `recvfrom`, `recvmsg`, `recv` și perechile lor de scriere. Programul BPF nu conține niciun număr de syscall, deci merge la fel pe arm64 și pe x86_64.
- La `sys_exit`, `count_io()` caută clasa syscall-ului: dacă a eșuat, crește `io_errors`; altfel adună valoarea întoarsă la bytes, crește operațiile și pune durata în `io_hist[]`.

### 4.4 I/O pe descriptor

- `sys_enter` salvează primul argument în `thread_state.sc_fd`.
- La ieșirea dintr-un syscall de I/O reușit, `count_fd()` ajunge la fișier prin `current->files->fdt->fd[fd]` și ia din inode numărul (`i_ino`) și tipul (`i_mode`).
- Cheia din map-ul `fd_stats` (`LRU_HASH`, 4096 de intrări) este `{slot, fd, ino}`. Inode-ul face parte din cheie, deci un număr de descriptor închis și refolosit pentru alt fișier începe o intrare nouă.
- La crearea intrării se salvează tipul și un nume: ultima componentă a căii pentru fișiere, numele protocolului pentru socket-uri (`UNIX-STREAM`, `TCP`).
- `fds.c` transformă valorile cumulative în valori pe interval, le sortează după bytes și scrie primele K. La ieșirea unui proces, intrările lui sunt șterse.

### 4.5 Latența block I/O

- `tp_btf/block_io_start` rulează când cererea e construită, în contextul task-ului care a trimis-o: aici cererea își primește proprietarul (slotul țintei), în map-ul `rq_start`, cu adresa cererii drept cheie.
- `tp_btf/block_rq_issue` notează momentul în care cererea pleacă spre driver.
- `tp_btf/block_rq_complete` calculează latența (issue → complete). Cererile cu proprietar merg în `proc_stats` (`block_requests`, `block_hist[]`); toate cererile merg în map-ul `blk_devs`, pe dispozitiv.
- `block_io_start` există din Linux 6.5. Pe un kernel mai vechi programul nu se încarcă, iar proprietarul devine task-ul curent de la `block_rq_issue`.

## Ieșirea

Chei noi în fiecare `sample`:

| Cheie | Sens |
|---|---|
| `page_faults`, `minor_page_faults`, `major_page_faults` | fault-uri rezolvate în interval |
| `page_fault_duration_histogram_us` | durata lor, pe limitele `latency_histogram_bounds_us` |
| `rss_bytes`, `rss_anon_bytes`, `rss_file_bytes`, `rss_shmem_bytes` | memoria rezidentă în momentul eșantionului |
| `read_bytes`, `write_bytes`, `read_operations`, `write_operations` | I/O reușit prin syscall-uri, în interval |
| `io_errors` | syscall-uri de I/O eșuate |
| `io_duration_histogram_us` | durata syscall-urilor de I/O reușite |
| `block_io_requests`, `block_io_latency_histogram_us` | cereri de disc trimise de proces și latența lor |
| `io[]` | pe descriptor: `fd`, `type` (`file`, `socket`, `pipe`, `char`, `block`, `dir`, `other`), `ino`, `name`, bytes și operații |

Linia `meta` are `per_fd` și `page_faults`. La fiecare interval apare și câte o linie pentru fiecare disc cu activitate:

```json
{"timestamp":1797080207,"event":"block_device","dev":"254:0","requests":16855,"bytes":56086528,"latency_histogram_us":[0,0,14306,2549,0,0,0,0]}
```

Exemplu real: consumer-ul `io-intensive` unix, rulat dintr-un director de pe disc (cheile vechi sunt scoase din exemplu):

```json
{"event":"sample","pid":1115259,"comm":"io-unix-consume","interval_ms":1001,"syscall_count":8708,
 "page_faults":425,"minor_page_faults":425,"major_page_faults":0,
 "page_fault_duration_histogram_us":[183,241,1,0,0,0,0,0],
 "rss_bytes":3092480,"rss_anon_bytes":921600,"rss_file_bytes":2170880,"rss_shmem_bytes":0,
 "read_bytes":94371,"write_bytes":213245,"read_operations":2861,"write_operations":2870,"io_errors":0,
 "io_duration_histogram_us":[1878,3840,12,1,0,0,0,0],
 "block_io_requests":2860,"block_io_latency_histogram_us":[0,0,2855,5,0,0,0,0],
 "io":[{"fd":14,"type":"file","ino":613460,"name":"updates.log","read_bytes":0,"read_operations":0,"write_bytes":139616,"write_operations":2854},
       {"fd":13,"type":"socket","ino":473118038,"name":"UNIX-STREAM","read_bytes":91328,"read_operations":2854,"write_bytes":0,"write_operations":0},
       {"fd":1,"type":"char","ino":61,"name":"null","read_bytes":0,"read_operations":0,"write_bytes":73728,"write_operations":18},
       {"fd":13,"type":"file","ino":441063,"name":"libc.so.6","read_bytes":2400,"read_operations":3,"write_bytes":0,"write_operations":0}]}
```

Descriptorul 13 apare de două ori: întâi a fost `libc.so.6`, apoi, după închidere, socket-ul.

## Verificare

`scripts/validate-mem-io.py` rulează `pf-touch`, `io-lab` și `dd` sub observer și compară cu ce raportează programele despre ele însele (`getrusage`, `/proc/self/status`, numărul de bytes pe care știu că l-au scris). Toate cele 27 de verificări trec:

| Test | Metrică | Observer | Așteptat |
|---|---|---:|---:|
| `pf-touch` 25600 anon, 2000 fișier, 5000 shmem | `minor_page_faults` | 31034 | 30994 |
| | `major_page_faults` | 2000 | 2000 |
| | suma histogramei de durate | 33034 | 33034 |
| | `rss_anon_bytes` | 105803776 | 105734144 |
| | `rss_file_bytes` | 10559488 | 10305536 |
| | `rss_shmem_bytes` | 20480000 | 20480000 |
| `io-lab` 1000 × 4096 fișier, 500 × 64 pipe + socket | `read_bytes` | 4160643 | 4160000 |
| | `write_bytes` | 4160147 | 4160147 |
| | `read_operations` | 2005 | 2000 |
| | `write_operations` | 2001 | 2001 |
| | `io_errors` | 7 | 7 |
| | `block_io_requests` (100 de `fsync`) | 104 | ≥ 100 |
| | `io[]` fișier `io-lab.tmp`, scris / citit | 4096000 / 4096000 | 4096000 / 4096000 |
| | `io[]` pipe, scris / citit | 32147 / 32000 | 32147 / 32000 |
| | `io[]` socket `UNIX-STREAM`, scris / citit | 32000 / 32000 | 32000 / 32000 |
| `dd bs=4k count=1000` spre `/dev/null` | `write_bytes` | 4096100 | 4096000 |
| | `write_operations` | 1003 | 1000 |
| | `block_io_requests` | 0 | 0 |

Diferențele au explicații:
- **cele ~40 de fault-uri minore în plus** sunt din afara intervalului pe care îl măsoară programul (dinainte de `exec` și de după ce și-a citit contoarele);
- **cei 643 de bytes citiți în plus** (5 operații) sunt citiri de dinainte de `main`, de la încărcarea programului;
- **RSS diferă cu sub 0,1% la anon și 2,5% la file,** pentru că cele două citiri nu sunt în același moment, iar contoarele kernelului sunt aproximative (vezi limitele);
- **cele 147 de bytes în plus pe pipe** sunt raportul pe care `io-lab` îl scrie la stderr, care aici e tot un pipe;
- **`dd` scrie și trei mesaje scurte** pe lângă date.

Alte verificări făcute de mână:
- **Atașare la un proces deja pornit:** RSS e corect din primul eșantion (105,6 MB anon la un `pf-touch` care ținea 25600 de pagini).
- **`--tree`:** un copil pornește cu RSS-ul moștenit de la părinte, iar după `exec` valoarea scade la cea a programului nou.
- **Refolosirea descriptorilor:** același număr de `fd` deschis pe rând pentru fișiere diferite dă rânduri diferite în `io[]`.
- **Atribuirea cererilor de disc:** `bpftrace` pe `block:block_io_start` a arătat pentru un `io-lab` cu 100 de `fsync` 106 cereri trimise de `io-lab` și 204 de `jbd2/vda1-8`; observer-ul a dat 104–115 pentru proces și ~510 pe dispozitiv.
- `scripts/validate-sched.py 2` trece în continuare (38/38); `clang-format --dry-run --Werror` e curat.

## Ce arată pe workload-uri

Tabelul vine din `scripts/summarize.py results` (totaluri pe rulare; RSS e maximul):

| workload | ipc | rol | fault-uri minore | RSS KiB | bytes citiți | citiri | bytes scriși | scrieri |
|---|---|---|--:|--:|--:|--:|--:|--:|
| market-data-long | shm | consumer | 14 | 3124 | 0 | 0 | 83031640 | 20272 |
| market-data-long | shm | producer | 14 | 3176 | 24320939 | 5939 | 85059160 | 20767 |
| market-data-long | unix | consumer | 12 | 3160 | 93439712 | 2919992 | 86660696 | 21158 |
| market-data-long | unix | producer | 15 | 3152 | 24660907 | 6022 | 179159292 | 2925327 |
| market-data-long | net | consumer | 13 | 3164 | 76292847 | 2825662 | 83945048 | 20495 |
| market-data-long | net | producer | 17 | 3148 | 23976875 | 5855 | 160124589 | 2844068 |
| io-intensive | shm | consumer | 12 | 3028 | 0 | 0 | 724043 | 9587 |
| io-intensive | unix | consumer | 13 | 3200 | 295840 | 9246 | 707063 | 9307 |
| io-intensive | net | consumer | 5 | 4812 | 254637 | 9433 | 731293 | 9494 |

- **La `shm` transferul nu apare deloc ca I/O.** Consumer-ul are 0 bytes citiți: mesajele trec prin memoria partajată, fără syscall. Ce scrie sunt doar afișările (blocuri de 4096 de bytes spre stdout). E diferența de fond față de `unix` și `net`.
- **La `unix`, bytes = mesaje × 32.** Consumer-ul citește 93 439 712 bytes în 2 919 992 de operații, adică exact 32 de bytes pe `recvfrom` (mărimea `PacketData`). `io[]` arată că toate vin de pe un singur socket `UNIX-STREAM`.
- **La `net`, un mesaj are 27 de bytes,** nu 32: structura `PacketData` e împachetată (`#pragma pack(1)`) doar în această variantă. (Cifrele din tabel sunt dintr-o rulare atașată după pornire, deci nu acoperă toate mesajele; în rezultatele finale din [REPORT.pdf](../REPORT.pdf) sunt exact 27 de bytes pe `recvfrom`.)
- **Page faults apar doar la pornire.** Atașat după pornire, observer-ul vede 12–17 fault-uri pe toată rularea. În modul spawn, consumer-ul `io-intensive` are 425 de fault-uri în prima secundă (încărcarea programului și a bibliotecilor), apoi 0, 0 și 13 la ieșire. RSS stă la ~3 MB, din care ~2,2 MB pagini de fișier (cod) și ~0,9 MB anonime.
- **`fsync` e explicat de disc.** Rulat dintr-un director de pe disc, consumer-ul `io-intensive` unix face ~3300 de `fsync` pe secundă, de ~290 µs în medie, și trimite câte o cerere de disc pentru fiecare (10 009 cereri la ~10 000 de mesaje). 99,9% din cereri se termină între 100 µs și 1 ms: latența discului e cea care dă coada lungă a histogramei de syscall-uri. Pe dispozitiv apar de ~5 ori mai multe cereri (16 855 față de 3377 într-o secundă): restul sunt ale jurnalului `ext4` și ale altor procese.
- **În `results/`, `io-intensive` are 0 cereri de disc,** pentru că `/workspace` e un director partajat cu gazda, care nu trece prin stratul de block (vezi limitele).

Costul programelor noi, din `--self-stats`: `on_fault_enter` 22–34 ns, `on_fault_exit` 20–60 ns, `on_rss_stat` 20–42 ns, `on_io_start` 110–130 ns, `on_rq_issue` și `on_rq_complete` 170–190 ns pe rulare. Contabilitatea pe descriptor adaugă ~16 ns pe syscall (`dd bs=1`, 2 milioane de syscall-uri: 0,620 s cu `--per-fd 0`, 0,653 s cu `--per-fd 4`).

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| commit-uri separate pentru 4.1, 4.2, 4.3, 4.5 | un singur commit | ating aceleași structuri și aceleași locuri din `observer.bpf.c` și `output.c` |
| `kprobe`/`kretprobe` ca rezervă pentru page faults | atașare manuală; fără `fentry`, metricile de page faults lipsesc | `fentry` merge pe kernelul de aici; rezerva ar fi fost cod netestat |
| major = `VM_FAULT_MAJOR` | și reluările (`FAULT_FLAG_TRIED`) | așa numără kernelul; fără asta fault-urile majore ieșeau mai puține decât în `getrusage` |
| map `rss` HASH după `tgid` | ARRAY după slot | la fel ca restul stării per proces |
| clasa de I/O din `SYS_*` sub `#ifdef` | după nume, din `syscall_names.h` | `SYS_*` din userland sunt numerele de x86_64, greșite pe kernelul arm64 de aici |
| la `close`, intrarea de fd e emisă și ștearsă | inode-ul face parte din cheie; map LRU | fără program suplimentar pe `close`; refolosirea descriptorului e tratată de cheie |
| proprietarul cererii de disc = `current` la `block_rq_issue` | proprietarul se ia la `block_io_start` | la issue poate rula orice task (o întrerupere trimite cererea următoare) |
| validare cu `perf stat` și `biolatency` | cu `getrusage`, `/proc/self/status` și `bpftrace` | `perf` nu merge în acest container |
| „la `shm`, zona partajată apare ca shmem” | apare 0 | zona are o singură pagină, sub precizia contoarelor kernelului |
| `results/` refăcute și comise | refăcute pentru `market-data-long` și `io-intensive`, necomise | `results/` se comite la pasul 6.1 (vezi [PROGRES.md](PROGRES.md)) |

## Limite cunoscute

- **RSS e aproximativ.** Kernelul ține contoarele ca o valoare comună plus diferențe pe fiecare CPU, adunate abia când trec de un prag. Tracepoint-ul și `mm->rss_stat[].count` dau doar valoarea comună. La 100 MB eroarea e sub 1%; o mapare de o pagină (zona `shm` a workload-urilor, 4 kB) poate să nu apară deloc. Suma exactă ar cere tabelul `__per_cpu_offset`, pe care kernelul de aici nu îl exportă (`CONFIG_KALLSYMS_ALL` e oprit).
- **Block I/O apare doar pe un disc real.** `/workspace` e partajat cu gazda și nu ajunge în stratul de block, deci workload-urile rulate de `run.sh` au aici `block_io_requests` 0. Pentru cifrele de mai sus consumer-ul a fost rulat din `/var/tmp`, cu o copie a fișierelor de intrare. Pe VM-ul de curs, `run.sh` va da direct cifrele.
- **Un proces primește doar cererile trimise de el.** Scrierile amânate (writeback) și jurnalul sunt trimise de thread-uri ale kernelului și apar doar în linia `block_device`. Un proces poate primi și cereri de citire pentru propriul binar, când acesta nu e în page cache.
- **`read_bytes` / `write_bytes` sunt la nivel de syscall,** nu de disc: includ socket-uri, pipe-uri și `/dev/null`. `sendfile`, `splice`, `io_uring` și accesul prin `mmap` nu sunt numărate.
- **`io[]` identifică fișierul după inode,** fără dispozitiv: două fișiere cu același număr de inode pe sisteme de fișiere diferite, deschise pe același `fd`, s-ar aduna. Numele e doar ultima componentă a căii, tăiată la 31 de caractere.
- **Map-ul `fd_stats` are 4096 de intrări** pentru toate țintele; peste ele, intrările cele mai vechi sunt înlocuite, iar un descriptor care revine începe de la zero.
- **Programele de page fault și `rss_stat` rulează pentru tot sistemul** și ies imediat pentru procesele neobservate (~25 ns pe rulare).
- **Citirile de dinainte de `main`** (încărcarea programului) sunt numărate în modul spawn: observer-ul vede procesul de la prima instrucțiune.
