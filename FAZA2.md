# Faza 2: statistici de syscall, syscall-uri lente, alerte, stive

Ce s-a adăugat în observer în Faza 2 din [PLAN.md](PLAN.md), cum funcționează, cum a fost verificat și ce arată pe workload-uri. Faza se sprijină pe [FAZA0.md](FAZA0.md) (map-ul `threads`, ring buffer-ul, slot-urile per proces) și pe [FAZA1.md](FAZA1.md) (handler-ele de scheduler, care furnizează dovezile de planificare din interiorul unui syscall).

Puncte din lista de bonus acoperite:

| Punct din lista de bonus | Unde |
|---|---|
| per-syscall breakdown (count, errors, time) | 2.1: `syscalls` în linia `sample` |
| top N slowest syscalls per interval | 2.2: `slowest_syscalls` în linia `sample` |
| latency alerts with evidence (scheduling, stack) | 2.3, 2.4: `latency_alert`, cu `blocked_us` / `runnable_us` / `switches` |
| stack traces for slow syscalls | 2.5: `--stacks`, `scripts/symbolize.py` |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| 2.1–2.5 | map `sc_stats`, tabel de nume generat după arhitectura kernelului, evenimentul `slow_syscall`, câmpurile `sc_*` din `thread_state`, opțiunile noi, `latency_alert`, stive cu build ID, ridicarea automată a pragului, culegerea copilului în modul spawn | `per-syscall table, slowest syscalls with scheduling evidence, latency alerts and user stacks` |
| 2.5 | `scripts/symbolize.py` | `symbolize script for user stacks` |
| — | acest fișier, `CLAUDE.md`, nota despre mediu din `FAZA0.md` | `docs for Phase 2` |

Pașii sunt într-un singur commit de cod, pentru că toți trec prin același punct (`on_sys_exit`) și prin aceeași structură de eveniment.

## Cum rulezi

```console
bazel build //observer
sudo ./bazel-bin/observer/observer PID                               # syscalls (top 8) + slowest_syscalls (top 5, >= 1 ms)
sudo ./bazel-bin/observer/observer --per-syscall 512 PID             # toate syscall-urile
sudo ./bazel-bin/observer/observer --alert-us 10000 --stacks PID     # alerte peste 10 ms, cu stivă
scripts/symbolize.py out.json [--search DIR_SAU_BINAR]...            # stivele, ca nume de funcții
```

| Opțiune | Ce face | Implicit |
|---|---|---|
| `--per-syscall K` | cele K syscall-uri cu cel mai mult timp total, pe proces și interval; 0 oprește tabelul (și numărarea din BPF) | 8 |
| `--top N` | cele mai lente N syscall-uri din interval; 0 oprește lista | 5 |
| `--slow-us US` | pragul pentru lista de mai sus | 1000 |
| `--alert-us US` | o linie `latency_alert` și un avertisment în log pentru fiecare syscall de cel puțin US µs | oprit |
| `--stacks` | stiva user-space la syscall-urile lente și la alerte | oprit |

Linia `meta` conține valorile folosite (`per_syscall`, `top_slow_syscalls`, `slow_syscall_threshold_us`, `alert_threshold_us`, `stacks`).

## Cum funcționează

### 2.1 Tabelul per syscall

- **Map `sc_stats`** (`PERCPU_HASH`, 8192 de intrări): cheia e `{slot, nr}` (procesul și numărul syscall-ului), valoarea e `struct sc_stat` cu `count`, `errors`, `total_ns` (cumulative) și maximul pe interval.
- **`count_syscall()`** (`syscall.bpf.h`), apelat din `on_sys_exit` pentru fiecare syscall încheiat cu intrare cunoscută. Intrarea se creează la prima folosire (`BPF_NOEXIST`), fără nimic mare pe stivă. Un tabel plin se numără în `dropped_events`.
- **Maximul pe interval cu două sloturi.** Un maxim cumulativ nu se poate transforma în valoare pe interval prin scădere. `.bss sc_epoch` e numărul intervalului: BPF scrie în `max_ns[sc_epoch & 1]` și golește slotul când vede o epocă nouă. La eșantionare, user space incrementează atomic `sc_epoch` (syscall-urile noi trec în celălalt slot), apoi citește slotul intervalului încheiat. Nu se șterge nimic din map, deci nu se pierde nicio incrementare.
- **User space** (`syscalls.c`): parcurge map-ul, adună copiile per-CPU, scade valorile de la eșantionul anterior (păstrate per proces într-un tablou indexat după `nr`), sortează după timpul total și afișează primele K. La ieșirea unui proces, intrările lui se șterg din map (`syscalls_forget`).

**Numele syscall-urilor vin din arhitectura kernelului, nu din `uname -m`.** Genrule-ul `syscall_names_h` rulează `clang -E -dM`, iar `syscall_names.awk` transformă macro-urile `__NR_*` într-un tablou `syscall_names[nr]`, rezolvând și definițiile indirecte (pe arm64, `__NR_fcntl` e `__NR3264_fcntl`). Arhitectura se citește din `vmlinux.h`:
- `struct user_pt_regs` înseamnă arm64, iar tabelul vine din `<asm-generic/unistd.h>` cu opțiunile din `asm/unistd.h` de arm64;
- `orig_ax` înseamnă x86, iar tabelul vine din `<sys/syscall.h>`.

Aceeași detecție dă acum și `-D__TARGET_ARCH_*` pentru compilarea BPF. Motivul e în secțiunea [Mediul de test](#mediul-de-test-kernel-arm64-userland-x86_64): aici `uname -m` spune x86_64, dar kernelul e arm64, iar `clock_nanosleep` (115 pe arm64) apărea ca `getgroups` (115 pe x86_64).

### 2.2 Cele mai lente syscall-uri

- **`.bss event_ns`**: pragul de la care `on_sys_exit` trimite un eveniment `EV_SLOW_SYSCALL` în ring buffer (0 = niciunul). User space îl setează la minimul dintre `--slow-us` (dacă `--top` > 0) și `--alert-us`.
- **Evenimentul** are, pe lângă antetul comun (`pid`, `tid`, `comm`, `cpu`, `ts`): `nr`, `ret`, `duration_ns`, `blocked_ns`, `runnable_ns`, `switches`.
- **User space** (`events.c`, `keep_slow`) ține pentru fiecare proces cele mai lente N din intervalul curent, ordonate descrescător. Lista intră în linia `sample` și se golește după afișare.
- **Pierderi.** Dacă într-un interval apar `dropped_events`, `raise_threshold()` dublează `event_ns` (fără să treacă de pragul de alertă) și scrie un avertisment în log. Contoarele agregate nu depind de ring buffer, deci rămân corecte.

### 2.3 Dovezi de planificare în interiorul unui syscall

Trei câmpuri noi în `struct thread_state`: `sc_blocked_ns`, `sc_runnable_ns`, `sc_switches`. `on_sys_enter` le pune pe zero. Handler-ele de scheduler din Faza 1 le completează cât timp un syscall e în curs (`sc_enter_ns != 0`):
- `switch_out`: `sc_switches++`;
- `switch_in`: perioada off-CPU care tocmai s-a încheiat se împarte la fel ca pentru `off_cpu_*`: partea runnable merge în `sc_runnable_ns`, restul în `sc_blocked_ns`.

La `sys_exit` thread-ul e pe CPU, deci toate perioadele off-CPU din syscall sunt încheiate. Rezultă că `duration = timp pe CPU în kernel + blocked + runnable`. Asta răspunde la întrebarea din `observer/README.md` §6: un syscall lent a așteptat după o resursă (blocked), după un CPU (runnable) sau a lucrat în kernel (restul)?

### 2.4 Alerte de latență

Un eveniment `EV_SLOW_SYSCALL` cu durata ≥ `--alert-us` devine o linie `latency_alert` în ieșire și un `WARN` lizibil în log:

```
13:49:23.512 WARN  PID 664385 TID 664385 (sleeper): clock_nanosleep took 11.259 ms (blocked 10.738 ms, runnable 0.518 ms, 1 switches)
```

### 2.5 Stive user-space

Cu `--stacks`, evenimentul e `struct stack_event`: evenimentul obișnuit plus `bpf_get_stack(ctx, frames, 16 cadre, BPF_F_USER_STACK | BPF_F_USER_BUILD_ID)`, scrise direct în zona rezervată din ring buffer, nu pe stiva BPF. Pentru fiecare cadru, kernelul dă build ID-ul fișierului ELF și offset-ul în fișier, sau doar adresa când nu poate citi build ID-ul. Observer-ul nu citește `/proc/PID/maps`.

`scripts/symbolize.py` caută fișierele ELF cu build ID-urile cerute (implicit `bazel-bin/` și directoarele de biblioteci de sistem, plus `--search`). Apoi transformă offset-ul în adresă virtuală prin header-ele de program și cheamă `addr2line`. Folosește `addr2line` din binutils înaintea `llvm-addr2line`, care aici are nevoie de ~10 s doar ca să pornească.

### Culegerea comenzii în modul spawn

Testul de pierderi (mai jos) a scos la iveală un bug din Faza 0. Dacă evenimentul `process_exit` al comenzii pornite cu `--` se pierdea, comanda rămânea zombie. Un zombie răspunde la `kill(pid, 0)`, deci verificarea de rezervă nu observa ieșirea și observer-ul nu se mai oprea. Acum bucla principală culege copilul cu `waitpid(WNOHANG)` înainte de fiecare eșantion și îl marchează ca ieșit.

## Ieșire

Câmpuri noi în linia `sample`, după cele de scheduler:

| Cheie | Ce e |
|---|---|
| `syscalls[]` | `{name, nr, count, errors, total_us, avg_us, max_us}` pe interval, sortate după `total_us`, primele `--per-syscall` |
| `slowest_syscalls[]` | `{name, tid, ret, duration_us, blocked_us, runnable_us, switches[, stack]}`, cele mai lente `--top` din interval cu durata ≥ prag |

Eveniment nou:

| Linie | Câmpuri |
|---|---|
| `latency_alert` | `ktime_ns, pid, tid, comm, cpu, syscall, nr, ret, duration_us, blocked_us, runnable_us, switches[, stack]` |

`stack` este o listă de `{"build_id": "...", "offset": "0x..."}` sau `{"ip": "0x..."}`.

Exemplu (consumer-ul `io-intensive` unix, prescurtat):

```json
{"timestamp":1797076930,"event":"sample","pid":749668,"comm":"io-unix-consume","interval_ms":1001,"syscall_count":28922,"syscall_errors":0,"...":"...",
 "syscalls":[{"name":"fsync","nr":82,"count":9618,"errors":0,"total_us":385002.5,"avg_us":40.03,"max_us":1041.5},
             {"name":"write","nr":64,"count":9681,"errors":0,"total_us":264794.8,"avg_us":27.35,"max_us":724.8},
             {"name":"recvfrom","nr":207,"count":9618,"errors":0,"total_us":7185.7,"avg_us":0.75,"max_us":30.9},
             {"name":"close","nr":57,"count":2,"errors":0,"total_us":4.8,"avg_us":2.4,"max_us":4.0}],
 "slowest_syscalls":[{"name":"fsync","tid":749668,"ret":0,"duration_us":1041.5,"blocked_us":81.8,"runnable_us":951.9,"switches":1}]}
```

Ce arată: fiecare mesaj costă un `recvfrom` (sub 1 µs), un `write` (27 µs) și un `fsync` (40 µs), deci aproape tot timpul în syscall-uri e scriere pe disc. Singurul `fsync` peste 1 ms a fost lent din cauza CPU-ului, nu a discului: 952 µs runnable, adică a așteptat să fie planificat după ce I/O-ul s-a terminat.

## Verificare

`strace -c` și `perf trace` nu se pot folosi aici. Am verificat pe cazuri cu rezultat cunoscut și prin consistență internă.

| Ce | Cum | Rezultat |
|---|---|---|
| Numere și nume | `observer -- dd if=/dev/zero of=/dev/null bs=1 count=3000` | `read` 3005, `write` 3003 (3000 + citirile/scrierile de la pornire) |
| Suma pe syscall-uri = `syscall_count` | `--per-syscall 512` pe `sleeper 10 3` | 214/214, 97/97, 97/97, 29/29 pe cele 4 eșantioane |
| Maximul pe interval | `sleeper 10`: `max_us` | 11 314–12 379 µs pe interval, nu crește cumulativ |
| Top N | `sleeper 50 2`: `slowest_syscalls` | 5 × `clock_nanosleep`, 50 345–51 575 µs |
| Dovezi: blocat | `sleeper 10` singur pe CPU | `blocked_us` ≈ 10 050, `runnable_us` 2–3 |
| Dovezi: runnable | `nice -n 19 taskset -c 8 sleeper 10`, cu `spin 2` pe CPU 8 | `nanosleep` 19 925 µs = blocked 10 053 + runnable 9 870 |
| Alertă pe disc | `io-intensive` net consumer, `--alert-us 1000` | o singură alertă: `fsync` 2207 µs, blocked 2199 |
| Alertă pe CPU | același test cu `sleeper` sub `taskset` | `sched_setaffinity` 62 690 µs, runnable 62 679 (mutarea pe CPU-ul ocupat) |
| Ridicarea pragului | 6 × `dd bs=1` cu `--slow-us 1`, observer oprit 8 s cu `SIGSTOP` (ring buffer plin) | `WARN events lost: slow syscall threshold raised to 2 us` |
| Stive | program arm64 nativ, static, fără libc, compilat cu frame pointers (`do_sleep` ← `work` ← `_start`, `nanosleep` de 20 ms) | vezi mai jos |

```
$ scripts/symbolize.py o.json --search sl
latency_alert pid 667865 tid 667865 nanosleep 21.257 ms (blocked 21.248 ms, runnable 0.003 ms)
  #0 do_sleep at .../a64/sl.c:9  (sl+0x2a4)
  #1 work at .../a64/sl.c:10  (sl+0x2bc)
  #2 _start at .../a64/sl.c:11  (sl+0x2d8)
  #3 sl+0xffffffffffe00000  (not mapped)
```

Ultimul cadru e capătul lanțului de frame pointers (`_start` nu are un cadru apelant valid), nu o eroare de simbolizare.

Pentru binarele x86_64 de aici, stiva are un singur cadru, `{"ip": "0xeffff7ffb3f0"}`. Kernelul vede codul arm64 generat de Rosetta, nu cadre x86, deci nu există build ID și nici lanț de frame pointers de urmărit. Pe VM-ul de curs, binarele native ar trebui să dea stive complete (Ubuntu ≥ 24.04 compilează libc cu frame pointers).

### Verifier

| Program | Instrucțiuni (Faza 1 → Faza 2) |
|---|---:|
| `on_sys_enter` | 72 → 81 |
| `on_sys_exit` | 114 → 1707 |
| `on_switch` | 422 → 459 |
| `on_wakeup`, `on_wakeup_new`, `on_migrate` | 21, 21, 24 |
| `on_fork` | 5107 → 5128 |
| `on_task_exit` | 2006 → 2014 |
| `on_exec` | 950 → 954 |
| `dump_tasks` | 1006 |

`on_sys_exit` crește mult pentru că include acum crearea intrării din `sc_stats`, completarea evenimentului (inclusiv traducerea PID-urilor în namespace) și `bpf_get_stack`. Pe calea obișnuită (syscall scurt) se execută doar căutarea în `sc_stats` și câteva incrementări.

## Ce arată pe workload-uri

Rezultatele `market-data-long` și `io-intensive` au fost refăcute (`scripts/run-all.sh market-data-long io-intensive`). Mai jos sunt primele syscall-uri după timpul total, pe toată rularea:

| workload | ipc | rol | syscall-uri | principalele (count, timp total) | cel mai lent (blocked / runnable) |
|---|---|---|--:|---|---|
| market-data-long | net | consumer | 2 922 078 | `recvfrom` 2 901 046 (451 ms), `write` 21 029 | `recvfrom` 1862 µs (1843 / 7) |
| market-data-long | net | producer | 2 894 560 | `sendto` 2 867 812 (573 ms), `write` 20 794, `read` 5946 | `read` 1845 µs (1804 / 2) |
| market-data-long | unix | consumer | 2 958 893 | `recvfrom` 2 937 611 (1118 ms), `write` 21 279 | `recvfrom` 3458 µs (3432 / 18) |
| market-data-long | unix | producer | 2 984 407 | `sendto` 2 956 858 (1192 ms), `read` 6131, `write` 21 410 | `read` 3840 µs (2794 / 1024) |
| market-data-long | shm | consumer | 1 093 785 | `futex` 1 072 972 (257 ms, 313 490 erori), `write` 20 807 | — (nimic ≥ 1 ms) |
| market-data-long | shm | producer | 981 597 | `futex` 954 782 (226 ms, 288 669 erori), `write` 20 847, `read` 5962 | — |
| io-intensive | net | consumer | 28 876 | `fsync` 9602 (417 ms), `write` 9665 (283 ms), `recvfrom` 9604 (6 ms) | `fsync` 5171 µs (5132 / 11) |
| io-intensive | unix | consumer | 28 922 | `fsync` 9618 (385 ms), `write` 9681 (265 ms), `recvfrom` 9618 | `fsync` 1042 µs (82 / 952) |
| io-intensive | unix | producer | 9393 | `sendto` 9300 (624 ms) | `sendto` 19 180 µs (19 172 / 3) |
| io-intensive | shm | consumer | 28 817 | `fsync` 9613 (380 ms), `write` 9675 (293 ms), `futex` 9522 (31 ms) | — |
| io-intensive | shm | producer | 18 939 | `futex` 18 847 (813 ms) | `futex` 4663 µs (4643 / 16) |

Observații:
- **La socket-uri (`unix`, `net`), un mesaj înseamnă un syscall:** `recvfrom` la consumer, `sendto` la producer, ~2,9 milioane fiecare. `write` (~21 000) vine din afișarea pe stdout, iar `read` de la producer din citirea fișierului de intrare.
- **La `shm` nu există syscall-uri pentru date, dar există `futex`:** ~1 milion pe proces, de la `pthread_cond_wait` / `pthread_cond_signal` pentru fiecare mesaj. Aproape 30% se întorc cu eroare (cel mai probabil `EAGAIN`: valoarea futex-ului s-a schimbat între verificarea din user space și intrarea în kernel, deci nu mai e nevoie de așteptare). **Toate `syscall_errors` de la `shm` sunt aceste erori de `futex`** (313 490 din 313 490 la consumer): nu e o defecțiune, ci felul în care funcționează variabilele de condiție.
- **`futex` la `shm` e ieftin** (0,24 µs în medie, nimic peste 1 ms), iar `recvfrom` la `unix` costă ~0,4 µs. Timpul total în syscall-uri e de ~4 ori mai mic la `shm`.
- **La `io-intensive`, timpul e dominat de `fsync` + `write` pe fiecare mesaj,** indiferent de IPC. Diferența dintre IPC-uri se vede doar la al treilea syscall (`recvfrom` față de `futex`).
- **Dovezile de planificare separă cele două tipuri de încetinire:**
  - `fsync`-ul de 5,2 ms al consumer-ului `net` a fost blocat (așteptare după disc);
  - `fsync`-ul de 1 ms al consumer-ului `unix` a așteptat 952 µs după un CPU, după ce scrierea se terminase;
  - `sendto`-ul de 19 ms al producer-ului `unix` a fost blocat: buffer-ul socket-ului era plin pentru că consumer-ul era ocupat cu `fsync`. Aceasta e presiunea inversă (backpressure) a IPC-ului, vizibilă direct.
- **`io-intensive` net producer nu are niciun syscall în fișier:** `run.sh` atașează observer-ul după pornire, iar producer-ul `net` își trimisese deja datele. Cu `observer -- ...` (modul spawn) s-ar prinde de la început.

## Mediul de test: kernel arm64, userland x86_64

În Faza 2 am aflat că mediul de lucru e un container x86_64 rulat prin Rosetta pe kernelul **arm64** al VM-ului Docker de pe Mac:
- `uname -m` spune `x86_64`, dar `vmlinux.h` are `struct user_pt_regs`;
- syscall-urile ajung în kernel cu numerele de arm64 (`clock_nanosleep` = 115, `read` = 63);
- de aici vine, cel mai probabil, și ce s-a observat în fazele anterioare: `strace` nu vede syscall-urile (ptrace pe un proces tradus), `perf` din container nu se potrivește cu kernelul, iar `sched_process_exec` apare de două ori (pornirea prin Rosetta).

Consecințe pentru observer, rezolvate în această fază:
- `-D__TARGET_ARCH_*` și tabelul de nume de syscall-uri se aleg acum după kernel (`vmlinux.h`), nu după `uname -m`;
- stivele binarelor traduse nu pot fi urmărite. Mecanismul a fost verificat cu un binar arm64 nativ.

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| Tabelul de nume din `<sys/syscall.h>` al host-ului | din header-ele arhitecturii kernelului, detectată din `vmlinux.h` | userland-ul și kernelul au arhitecturi diferite aici; pe o mașină obișnuită rezultatul e același |
| Cheia `sc_stats` `{tgid, nr}` | `{slot, nr}` | consecvent cu `stats`; slot-urile nu se refolosesc |
| `max_us` (nespecificat pe interval sau cumulativ) | pe interval, cu două sloturi alternate prin `sc_epoch` | toate celelalte valori din `sample` sunt pe interval |
| Validare față de `strace -c` | consistență internă (sumă = `syscall_count`) și programe cu număr cunoscut de syscall-uri | `strace` nu funcționează sub Rosetta (pasul 3.2 rămâne pentru VM-ul de curs) |
| Stive verificate pe consumer-ul `io-intensive` | verificate pe un binar arm64 nativ | binarele x86 rulează traduse, fără cadre x86 vizibile kernelului |
| Ridicarea pragului cu `--ringbuf-kb` ca alternativă | doar ridicarea automată a pragului | a fost suficient; dimensiunea ring buffer-ului rămâne 1 MiB |
| — | `avg_us` în `syscalls[]` | ușurează comparația între IPC-uri |
| — | `waitpid(WNOHANG)` pentru comanda pornită | bug găsit la testul de pierderi |
| Secțiunea în `REPORT.md` | acest fișier | `REPORT.md` nu există încă |

## Limite cunoscute

- **Un syscall care se încheie chiar în timp ce map-ul `sc_stats` e citit poate fi numărat în intervalul următor.** Pe un interval, suma din `syscalls[]` poate diferi de `syscall_count` cu câteva apeluri; pe toată rularea se potrivește.
- **Numerele de syscall ≥ 512 împart ultima intrare** (nu există pe x86_64 sau arm64 azi). Syscall-urile fără nume în header-ele de la build apar ca `syscall_N`.
- **Stivele urmăresc lanțul de frame pointers.** Un wrapper de libc fără frame propriu (frunză) poate face să lipsească funcția care l-a chemat. Stivele arată doar user space-ul (nu și partea din kernel).
- **Pragul ridicat automat nu mai coboară** în timpul rulării.
- **`dropped_events` numără și intrările pierdute pentru că `sc_stats` e plin,** deci și acestea pot ridica pragul de evenimente.
- **Costul suplimentar pe syscall** (o căutare în `sc_stats`) se măsoară în pasul 3.3. `--per-syscall 0` îl elimină.
