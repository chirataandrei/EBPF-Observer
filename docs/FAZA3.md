# Faza 3: grafice, comparație cu alte unelte, overhead

Ce s-a adăugat în Faza 3 din [PLAN.md](PLAN.md): un script de grafice, o comparație cu `strace` / `perf trace` / `bpftrace` și măsurarea costului observer-ului. Faza folosește tot ce există din [FAZA0.md](FAZA0.md), [FAZA1.md](FAZA1.md) și [FAZA2.md](FAZA2.md) (modul spawn, `--tree`, tabelul per syscall) și adaugă în observer doar două opțiuni.

Puncte din lista de bonus acoperite:

| Punct din lista de bonus | Unde |
|---|---|
| a script that plots the `results/*.json` files (histograms, metrics over time) | 3.1: `scripts/plot.py`, `plots/` |
| a comparison with existing tools (`strace -c`, `perf trace`, `bpftrace`) | 3.2: `scripts/compare-tools.py` |
| measure the overhead of the observer itself on the workload | 3.3: `--self-stats`, `--no-sched`, `scripts/overhead.py` |

Cu acestea sunt acoperite toate cele 6 „observer features” din enunț.

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| 3.3 | `--self-stats` (`observer/selfstats.c`, linia `observer_stats`) și `--no-sched` | `observer self statistics and option to leave out the scheduler programs` |
| 3.3 | `scripts/overhead.py`, `results/overhead/overhead.json` | `overhead measurement script and results` |
| 3.2 | `scripts/compare-tools.py` | `comparison with strace, perf trace and bpftrace` |
| 3.1 | `scripts/plot.py`, `plots/*.png` | `plot script for results` |
| — | acest fișier, `CLAUDE.md`, `PROGRES.md` | `docs for Phase 3` |

## Cum rulezi

```console
sudo apt install python3-matplotlib bpftrace       # o singură dată
bazel build //...

scripts/plot.py [results] [-o plots] [--keys cheie1,cheie2,...]
sudo scripts/compare-tools.py market-data-long unix       # consumer-ul sub fiecare unealtă
sudo scripts/compare-tools.py -- dd if=/dev/zero of=/dev/null bs=1 count=100000
sudo scripts/overhead.py [-n RULĂRI] [--levels ...] [WORKLOAD:IPC ...]
scripts/overhead.py --report results/overhead/overhead.json   # doar tabelele unei măsurători vechi

sudo ./bazel-bin/observer/observer --self-stats PID       # linia observer_stats la fiecare interval
sudo ./bazel-bin/observer/observer --no-sched PID         # fără programele de scheduler
```

| Opțiune nouă | Ce face |
|---|---|
| `--self-stats` | la fiecare interval, o linie `observer_stats`: de câte ori a rulat fiecare program BPF și cât a durat, plus timpul de CPU al procesului observer |
| `--no-sched` | nu încarcă `on_switch`, `on_wakeup`, `on_wakeup_new`, `on_migrate`; cheile de scheduler lipsesc din `sample`, iar `blocked_us` / `runnable_us` / `switches` lipsesc din syscall-urile lente și din alerte |

Linia `meta` are două chei noi: `scheduler` (0 cu `--no-sched`) și `self_stats`.

## 3.1 Grafice (`scripts/plot.py`)

Citește toate fișierele `<workload>-<ipc>-<rol>.json` dintr-un director și scrie PNG-uri:

| Fișier | Ce arată |
|---|---|
| `histogram-<workload>.png` | histograma duratelor de syscall: un panou pe rol, o linie pe IPC, axă logaritmică |
| `histogram-share.png` | aceeași histogramă ca procente, toate workload-urile una sub alta |
| `timeseries-<workload>.png` | metrici în timp: un rând pe cheie, o coloană pe rol, o linie pe IPC |
| `syscalls-<workload>.png` | cele mai frecvente syscall-uri pentru fiecare IPC și rol (din `syscalls[]`) |
| `compare-ipc.png` | medii pe secundă pentru fiecare IPC: syscall-uri, CPU %, comutări de context, timp blocat |
| `overhead.png` | încetinirea pe nivel de observare, din fișierul scris de `overhead.py` |

Cum e făcut:
- **Orice cheie numerică din `sample` poate fi o serie de timp:** `--keys cpu_time_ms,cpu_migrations`. Implicit: `syscall_count`, `cpu_percent`, `context_switches`, `runnable_delay_ms`, `off_cpu_blocked_ms`.
- **Tolerant la schemă:** folosește doar liniile `sample`, ignoră cheile necunoscute și sare peste cheile care lipsesc dintr-un fișier (fișierele vechi, schema 1, nu au chei de scheduler). Un fișier fără nicio activitate e anunțat pe stderr și lăsat deoparte.
- **Un fișier `-both` se folosește doar pentru rolurile care nu au fișier propriu,** ca aceleași date să nu apară de două ori. Rolul se ia din `comm`.
- **Aceeași culoare pentru același IPC în toate graficele** (shm albastru, unix portocaliu, net verde). Paleta a fost verificată pentru daltonism cu un validator de contrast. Bucket-urile de durată, care sunt ordonate, folosesc o singură nuanță, de la deschis la închis.
- **Axa histogramei e logaritmică (`symlog`),** pentru că numărătorile acoperă șase ordine de mărime; zero rămâne pe axă.
- **Punctele sunt desenate mereu,** deci și o rulare cu un singur eșantion apare în grafic.

### Ce arată graficele

![Ponderea bucket-urilor de durată](../plots/histogram-share.png)

Diferența dintre workload-uri se vede dintr-o privire:
- la `market-data-long` aproape toate syscall-urile sunt sub 10 µs, indiferent de IPC;
- la consumer-ul `io-intensive` două treimi sunt în `<100us` (`write` + `fsync` pe fiecare mesaj), la fel pentru toate cele trei IPC-uri;
- la `cpu-intensive` sunt atât de puține syscall-uri, încât câteva apeluri de la pornire schimbă procentele.

![Histograma market-data-long](../plots/histogram-market-data-long.png)

Pe axa logaritmică se vede coada: socket-urile au câteva zeci de apeluri peste 100 µs și câteva peste 1 ms (blocări în `recvfrom` / `sendto`), iar `shm` nu are nimic peste 1 ms.

![Syscall-urile market-data-long](../plots/syscalls-market-data-long.png)

Un mesaj înseamnă un `recvfrom` / `sendto` la socket-uri (~2,9 milioane), iar la `shm` doar `futex` (~1 milion), restul transferului făcându-se fără kernel.

![Comparația între IPC-uri](../plots/compare-ipc.png)

`shm` face mai puține syscall-uri, dar de peste 10 ori mai multe comutări de context decât socket-urile la `market-data-long` (1,2K/s față de ~70/s): fiecare așteptare pe `futex` e o comutare voluntară.

Graficele se regenerează la pasul 6.1, odată cu `results/`. Seriile de timp ale `market-data-long` și `io-intensive` au doar 1–3 puncte, pentru că rulările țin 1–3 s la intervalul implicit de 1 s; `OBSERVER_ARGS="-i 100" ./run.sh ...` dă serii utile.

### Verificare

| Ce | Rezultat |
|---|---|
| `scripts/plot.py results` pe cele 21 de fișiere existente (schema 1 și 2, un fișier gol, fișiere `-both`) | 11 PNG-uri, fără erori sau avertismente; cele două fișiere fără activitate sunt anunțate și sărite |
| director cu un singur fișier cu un singur eșantion | 5 PNG-uri, fără erori |
| director gol sau doar cu fișiere fără activitate | mesaj `nothing to plot`, cod de ieșire 1 |
| `--keys` cu o cheie inexistentă | cheia e sărită, restul se desenează |
| fiecare PNG deschis și verificat vizual | etichete lizibile, fără suprapuneri |

## 3.2 Comparație cu alte unelte (`scripts/compare-tools.py`)

Rulează același program, cu aceeași cantitate fixă de lucru, singur și sub fiecare unealtă. Compară două lucruri: numărul de apeluri pe syscall și cât durează programul.

| Unealtă | Cum e folosită |
|---|---|
| observer | `observer --per-syscall 512 --top 0 -- CMD`, suma pe toate eșantioanele |
| `strace` | `strace -f -c -o OUT CMD` |
| `perf` | `perf trace -s -o OUT -- CMD` |
| `bpftrace` | `count()` pe `raw_syscalls:sys_enter`, filtrat după `comm`; numerele devin nume cu tabelul generat la build (`syscall_names.h`) |

Cu `WORKLOAD IPC`, producer-ul pornește normal, iar consumer-ul e programul de sub unealtă. O unealtă care lipsește, dă eroare sau nu vede niciun syscall e raportată ca atare și scoasă din tabele.

Durata programului se ia astfel: timpul procesului la rularea simplă; diferența dintre evenimentele de start și de ieșire la observer și `bpftrace`; timpul întregii comenzi minus cel necesar uneltei pentru `true` la `strace` și `perf`.

### Rezultate aici (doar observer și `bpftrace`)

În acest container, `strace` nu vede niciun syscall, iar `perf` nu are binar pentru kernelul de aici (vezi [FAZA2.md](FAZA2.md), „Mediul de test”). Scriptul le raportează așa:

```
- `strace`: not usable here (ran, but saw no syscalls)
- `perf`: not usable here (exit status 2: WARNING: perf not found for kernel 7.0.14)
```

Număr de apeluri (3 rulări, cifrele ultimei rulări):

| Program | syscall | observer | `bpftrace` |
|---|---|--:|--:|
| `dd bs=1 count=100000` | `read` | 100 005 | 100 005 |
| | `write` | 100 003 | 100 003 |
| | total | 200 172 | 200 168 (−4, −0,002%) |
| `market-data-long` unix consumer | `recvfrom` | 3 000 002 | 3 000 002 |
| | `write` | 21 702 | 21 702 |
| | total | 3 021 839 | 3 021 835 (−4, −0,000%) |
| `io-intensive` unix consumer | `write` | 10 066 | 10 066 |
| | `fsync` | 10 001 | 10 001 |
| | `recvfrom` | 10 001 | 10 001 |
| | total | 30 207 | 30 203 (−4, −0,013%) |
| `market-data-long` shm consumer | `futex` | 1 096 243 | 1 381 912 |
| | `write` | 21 702 | 21 702 |
| | total | 1 118 083 | 1 403 748 (+25,6%) |

Ce arată:
- **Pe programele deterministe cifrele sunt identice pe fiecare syscall.** Diferența constantă de 4 vine din ce numără fiecare:
  - observer-ul urmărește procesul din momentul `fork`, deci vede și ce face copilul înainte de `exec` (`rt_sigprocmask`, `getpid`, `set_robust_list`, plus `execve`, care aici apare de două ori din cauza Rosetta): +5;
  - filtrul după `comm` din `bpftrace` prinde procesul abia după `exec`;
  - `bpftrace` numără la intrare, deci vede `exit_group`, care nu se mai întoarce; observer-ul numără syscall-urile încheiate: −1.
- **La `shm` numărul de `futex` diferă între rulări, nu între unelte.** Câte apeluri `futex` face consumer-ul depinde de cât de des găsește buffer-ul gol, adică de sincronizarea cu producer-ul. Toate celelalte syscall-uri sunt identice (`write` 21 702 în ambele). Același lucru se vede în măsurătoarea de overhead, unde numărul de syscall-uri la `shm` variază între 1,3 și 2,0 milioane de la o rulare la alta. Pentru `shm`, comparația de numărători are sens doar pe syscall-urile care nu depind de sincronizare.

Durata programului (mediana din 3 rulări):

| Program | singur | observer | `bpftrace` |
|---|--:|--:|--:|
| `dd bs=1 count=100000` | 0,045 s | 0,075 s (1,66x) | 0,069 s (1,53x) |
| `market-data-long` unix consumer | 1,959 s | 2,326 s (1,19x) | 2,198 s (1,12x) |
| `market-data-long` shm consumer | 1,022 s | 1,557 s (1,52x) | 1,728 s (1,69x) |
| `io-intensive` unix consumer | 1,027 s | 1,065 s (1,04x) | 1,101 s (1,07x) |

Observer-ul și `bpftrace` costă cam la fel, ceea ce e de așteptat: ambele atașează programe BPF pe aceleași tracepoint-uri `raw_syscalls`. Observer-ul face mai mult pe fiecare syscall (durată, histogramă, tabel per syscall, scheduler), iar `bpftrace` doar numără. `dd bs=1` e cazul cel mai defavorabil: programul nu face nimic altceva decât syscall-uri de sub 1 µs.

### Ce rămâne pentru VM-ul de curs

Coloanele `strace` și `perf trace` nu au putut fi măsurate aici, deci nu apar cifre pentru ele. Parserii lor au fost verificați doar pe ieșiri de probă în formatul documentat (tabelul `strace -c`; sumarul `perf trace -s` cu și fără coloana `errors`). Pe VM, aceeași comandă completează tabelele. Diferența așteptată e de mecanism:
- `strace` folosește `ptrace`: procesul e oprit de două ori la fiecare syscall și `strace` e planificat între ele, deci costul e de ordinul microsecundelor pe syscall;
- observer-ul, `perf trace` și `bpftrace` numără în kernel, fără comutare de context pe syscall.

## 3.3 Overhead-ul observer-ului

### `--self-stats`: costul măsurat de kernel

`selfstats.c` cheamă `bpf_enable_stats(BPF_STATS_RUN_TIME)` înainte de încărcarea programelor. Cât timp descriptorul rămâne deschis, kernelul ține pentru fiecare program BPF `run_cnt` și `run_time_ns`. La fiecare eșantion, observer-ul le citește cu `bpf_obj_get_info_by_fd` pentru toate programele lui și afișează diferența față de eșantionul anterior. Timpul de CPU al procesului observer vine din `getrusage(RUSAGE_SELF)`.

```json
{"timestamp":1797077776,"event":"observer_stats","interval_ms":500,
 "programs":[{"name":"on_switch","run_cnt":5726,"run_time_ms":0.429,"avg_ns":75.0},
             {"name":"on_wakeup","run_cnt":2857,"run_time_ms":0.603,"avg_ns":211.0},
             {"name":"on_sys_enter","run_cnt":16959,"run_time_ms":0.892,"avg_ns":52.6},
             {"name":"on_sys_exit","run_cnt":16910,"run_time_ms":1.502,"avg_ns":88.8},
             {"name":"on_fork","run_cnt":49,"run_time_ms":0.015,"avg_ns":309.4},
             {"name":"on_task_exit","run_cnt":51,"run_time_ms":0.019,"avg_ns":378.3}],
 "bpf_time_ms":3.573,"bpf_cpu_percent":0.71,"observer_cpu_ms":0.850,"observer_cpu_percent":0.17}
```

Exemplul e prescurtat (lipsesc patru programe) și vine dintr-o rulare pe `sleeper`, care face doar ~100 de syscall-uri pe secundă. Cele ~17 000 de rulări ale `on_sys_enter` din jumătate de secundă sunt deci aproape toate ale altor procese: **numărătorile sunt pe tot sistemul**, pentru că un program pus pe un tracepoint comun rulează pentru fiecare proces și iese devreme dacă procesul nu e observat. Procentele sunt dintr-un CPU, ca la `cpu_percent`.

### `scripts/overhead.py`: efectul asupra workload-ului

Workload-urile fac o cantitate fixă de lucru, deci costul se vede în cât durează. Fiecare e rulat de 5 ori la fiecare nivel, cu nivelurile intercalate, ca o derivă a mașinii să le afecteze pe toate la fel:

| Nivel | Ce rulează |
|---|---|
| `none` | fără observer |
| `idle` | observer pornit cu setările implicite, dar atașat la alt proces (un `sleep`): ce plătește un proces neobservat |
| `syscall` | doar contoarele de syscall din TODO 1–6: `--no-sched --per-syscall 0 --top 0` |
| `sched` | plus programele de scheduler: `--per-syscall 0 --top 0` |
| `per-syscall` | plus tabelul per syscall: `--top 0` |
| `default` | plus evenimentele de syscall lent: setările implicite |
| `stress` | eveniment cu stivă pentru fiecare syscall de cel puțin 1 µs: `--slow-us 1 --stacks` |

Observer-ul pornește el însuși producer-ul și consumer-ul (modul spawn cu `--tree`), deci sunt observate de la prima instrucțiune. Shell-ul care pornește workload-ul ia două cifre din fiecare rulare:
- **wall:** secunde de la pornirea consumer-ului până la ieșirea lui;
- **cpu:** secunde de CPU (user + sistem) ale producer-ului și consumer-ului împreună.

O rulare în plus pe workload folosește `--self-stats`; ea nu e cronometrată, pentru că și statisticile costă.

### Rezultate

Container cu 10 CPU-uri, kernel `7.0.14-linuxkit`, 5 rulări pe nivel. Cifrele brute sunt în `results/overhead/overhead.json`.

![Încetinirea pe nivel](../plots/overhead.png)

**`market-data-long` unix** (6,05 milioane de syscall-uri observate, producer + consumer):

| nivel | wall s (mediană ± abatere) | încetinire | cpu s (mediană ± abatere) | cpu în plus | ns în plus / syscall |
|---|--:|--:|--:|--:|--:|
| none | 1,791 ± 0,017 | – | 3,174 ± 0,015 | – | – |
| idle | 2,050 ± 0,094 | +14,5% | 3,872 ± 0,067 | +22,0% | (115) |
| syscall | 2,228 ± 0,085 | +24,4% | 4,084 ± 0,109 | +28,7% | 150 |
| sched | 2,256 ± 0,051 | +26,0% | 4,085 ± 0,095 | +28,7% | 151 |
| per-syscall | 2,267 ± 0,016 | +26,6% | 4,156 ± 0,017 | +30,9% | 162 |
| default | 2,267 ± 0,031 | +26,6% | 4,168 ± 0,042 | +31,3% | 164 |
| stress | 2,279 ± 0,066 | +27,2% | 4,198 ± 0,090 | +32,3% | 169 |

**`market-data-long` shm** (1,3–2,0 milioane de syscall-uri, în funcție de rulare):

| nivel | wall s | încetinire | cpu s | cpu în plus | ns în plus / syscall |
|---|--:|--:|--:|--:|--:|
| none | 1,084 ± 0,032 | – | 1,469 ± 0,012 | – | – |
| idle | 1,561 ± 0,054 | +44,0% | 1,627 ± 0,014 | +10,8% | – |
| syscall | 1,584 ± 0,142 | +46,1% | 1,711 ± 0,078 | +16,5% | 121 |
| sched | 1,485 ± 0,076 | +36,9% | 1,697 ± 0,014 | +15,5% | 112 |
| per-syscall | 1,513 ± 0,087 | +39,6% | 1,700 ± 0,013 | +15,7% | 116 |
| default | 1,543 ± 0,170 | +42,3% | 1,709 ± 0,026 | +16,3% | 123 |
| stress | 2,261 ± 0,054 | +108,5% | 1,859 ± 0,032 | +26,5% | 292 |

**`io-intensive` unix** (41 005 syscall-uri, cu `fsync` la fiecare mesaj):

| nivel | wall s | încetinire | cpu s | cpu în plus |
|---|--:|--:|--:|--:|
| none | 0,871 ± 0,103 | – | 0,173 ± 0,025 | – |
| idle | 0,951 ± 0,154 | +9,2% | 0,179 ± 0,009 | +3,5% |
| syscall | 0,728 ± 0,194 | −16,4% | 0,186 ± 0,009 | +7,5% |
| sched | 0,745 ± 0,123 | −14,5% | 0,184 ± 0,011 | +6,4% |
| per-syscall | 0,708 ± 0,225 | −18,7% | 0,190 ± 0,009 | +9,8% |
| default | 1,008 ± 0,183 | +15,8% | 0,180 ± 0,007 | +4,0% |
| stress | 0,951 ± 0,363 | +9,2% | 0,356 ± 0,008 | +105,8% |

Costul pe program BPF, din rularea cu `--self-stats` (ns pe rulare):

| program | `market-data-long` unix | `market-data-long` shm | `io-intensive` unix |
|---|--:|--:|--:|
| `on_sys_enter` | 33 (6,16 M rulări) | 33 (1,85 M) | 35 (168 K) |
| `on_sys_exit` | 47 (6,16 M) | 51 (1,85 M) | 77 (168 K) |
| `on_switch` | 60 (35 K) | 68 (58 K) | 50 (136 K) |
| `on_wakeup` | 187 (17 K) | 165 (29 K) | 96 (78 K) |
| `on_migrate` | 126 | 134 | 95 |
| `on_fork` / `on_task_exit` / `on_exec` | 217 / 333 / 176 | 254 / 399 / 230 | 348 / 418 / 200 |
| total în programe BPF | 504 ms | 166 ms | 34 ms |
| CPU al procesului observer | 40 ms | 44 ms | 40 ms |

### Ce arată

- **Costul e pe syscall și e în jur de 150–165 ns** (intrare + ieșire). Pentru un workload care face 3 milioane de syscall-uri de 0,4 µs pe secundă, asta înseamnă +27% timp de rulare și +31% CPU. E cazul cel mai defavorabil dintre workload-urile temei.
- **Cea mai mare parte a costului nu e codul observer-ului, ci activarea tracepoint-urilor `raw_syscalls`.** Nivelul `idle` (observer atașat la *alt* proces) costă deja +22% CPU la `market-data-long` unix, adică ~115 ns pe syscall. Cu un tracepoint de syscall activ, fiecare syscall din sistem iese de pe calea rapidă și trece prin cea de trasare, după care programul BPF rulează și iese la primul `lookup` ratat. Observarea propriu-zisă adaugă doar ~35–50 ns peste `idle`. Consecință: **observer-ul încetinește toate procesele din sistem care fac multe syscall-uri, nu doar ținta.**
- **Programele BPF în sine sunt ieftine:** 33 ns `on_sys_enter` și 47 ns `on_sys_exit`, adică 80 ns din cei ~164 ns măsurați pe syscall. Restul e calea de trasare a kernelului. Cele două cifre vin din surse independente (statisticile kernelului și timpul de CPU al workload-ului) și se potrivesc: 504 ms în programe BPF față de ~990 ms de CPU în plus.
- **Nivelurile adaugă puțin peste contoarele de bază:**
  - programele de scheduler nu se văd în cifre (`syscall` → `sched`: 150 → 151 ns), pentru că rulează la comutări, nu la syscall-uri: 35 000 de rulări de 60 ns față de 6 milioane de syscall-uri;
  - tabelul per syscall costă ~11 ns pe syscall (o căutare în `sc_stats`);
  - evenimentele de syscall lent nu costă nimic cât timp puține syscall-uri trec de prag.
- **La `shm` timpul de rulare crește mai mult decât CPU-ul (+40% față de +16%).** Syscall-ul afectat e `futex`, deci fiecare predare a buffer-ului între producer și consumer durează mai mult și procesele stau mai mult blocate unul după altul. Costul nu mai e doar munca în plus, ci și schimbarea ritmului dintre cele două procese. Abaterea mare (până la ±0,17 s) arată același lucru.
- **La `io-intensive` diferența de timp e sub zgomot.** Durata e dată de `fsync` (0,87 ± 0,10 s fără observer), iar nivelurile ies și mai rapide, și mai lente decât `none`: cu 5 rulări, mediana nu separă efectul de variația discului. Cifra utilă e CPU-ul: +4–10%, adică ~10 ms la 41 000 de syscall-uri. Pentru un workload limitat de I/O, observer-ul practic nu se simte.
- **`stress` arată ce costă evenimentele:** la `io-intensive`, unde fiecare `write` și `fsync` trece de 1 µs, CPU-ul se dublează (+106%, ~4,5 µs pe syscall: rezervare în ring buffer, traducerea PID-urilor, `bpf_get_stack`). La `shm` timpul de rulare se dublează. La `market-data-long` unix efectul e mic, pentru că majoritatea syscall-urilor durează sub 1 µs. Nici măcar aici nu s-au pierdut evenimente (`dropped_events` 0 la toate nivelurile). De aceea pragul implicit e 1 ms.
- **Procesul observer consumă ~40 ms de CPU pe rulare,** aproape tot la pornire (încărcarea și verificarea programelor). În regim, un eșantion (citirea map-urilor și scrierea liniei JSON) costă sub 1 ms.
- **`on_switch` rulează la toate comutările din sistem** (136 000 în rularea `io-intensive`, din care doar o parte ale țintelor), dar la 50–70 ns pe rulare totalul rămâne de câteva milisecunde.

### Verificare

| Ce | Cum | Rezultat |
|---|---|---|
| `run_cnt` e cel al kernelului | `bpftool prog show name on_sys_exit` în timpul unei rulări cu `--self-stats` | 72 453 la ~2,2 s, între totalurile observer-ului la 2 s (65 623) și la 3 s (94 597) |
| `--no-sched` nu încarcă programele | `bpftool prog show` în timpul rulării | doar `on_sys_enter`, `on_sys_exit`, `on_fork`, `on_task_exit`, `on_exec` |
| `--no-sched` nu afișează valori false | linia `sample` și `slowest_syscalls` | fără chei de scheduler, fără `blocked_us` / `runnable_us` / `switches` |
| numărul de rulări e plauzibil | `on_sys_exit`: 6 159 317 rulări la 6 050 489 syscall-uri observate | diferența (~109 000) sunt syscall-urile celorlalte procese |
| cele două măsurători se potrivesc | timp în programe BPF față de CPU în plus al workload-ului | 504 ms din ~990 ms; restul e calea de trasare, vizibilă separat la `idle` |
| nimic stricat în rest | `scripts/validate-sched.py 2` | 38/38 verificări trec |
| build și format | `bazel build //...`, `clang-format --dry-run --Werror` | fără avertismente |

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| `scripts/compare-tools.sh`, `scripts/overhead.sh` | `compare-tools.py`, `overhead.py` | au de parsat JSON și tabelele `strace` / `perf` și de calculat mediane; restul scripturilor de analiză sunt tot Python |
| numărători sub 1% între observer, `strace -c` și `bpftrace` | verificat doar față de `bpftrace` (diferență de 4 apeluri) | `strace` și `perf` nu funcționează în acest container; rămân pentru VM-ul de curs |
| același criteriu pentru orice workload | la `shm` se compară doar syscall-urile deterministe | numărul de `futex` depinde de sincronizare și diferă între rulări |
| niveluri: syscall, + scheduler, + per-syscall, + evenimente | plus `idle` și `stress` | `idle` separă costul tracepoint-ului de cel al observării; `stress` arată costul evenimentelor |
| workload-uri: `market-data-long` unix și `io-intensive` | plus `market-data-long` shm | e singurul la care contează `futex` și comutările |
| — | `--no-sched` | fără ea nu se putea măsura nivelul „doar syscall” |
| — | `observer_cpu_ms` în `observer_stats` | costul procesului observer, nu doar al programelor BPF |
| — | `syscalls-<workload>.png`, `overhead.png` | folosesc date care există deja |
| secțiunea în `REPORT.md` | acest fișier | `REPORT.md` se scrie la final |

## Limite cunoscute

- **Măsurătorile sunt făcute în container, nu pe VM-ul de curs.** În timpul lor rula și o buclă de fundal rămasă dintr-o sesiune mai veche (vezi [PROGRES.md](PROGRES.md)), care pornește ~100 de procese pe secundă. Cifrele relative între niveluri rămân valabile, pentru că rulările sunt intercalate; valorile absolute trebuie refăcute pe VM.
- **5 rulări nu ajung pentru `io-intensive`:** variația discului e mai mare decât efectul. `scripts/overhead.py -n 15 io-intensive:unix` ar strânge intervalul.
- **`--self-stats` costă și el:** cu statisticile activate, kernelul citește ceasul de două ori la fiecare rulare a fiecărui program BPF din sistem, nu doar ale observer-ului. De aceea rularea cu `--self-stats` nu e cronometrată.
- **Numărătorile din `observer_stats` sunt pe tot sistemul,** nu doar pentru procesele observate.
- **`--no-sched` nu oprește `on_task_exit`,** care e necesar pentru ciclul de viață al thread-urilor.
- **Filtrul după `comm` din `bpftrace`** prinde orice proces cu același nume și taie numele la 15 caractere. `bpftrace -c` nu poate primi argumente cu spații.
- **Durata programului se măsoară diferit de la o unealtă la alta** (`fork`→`wait`, `exec`→`exit`, timp total minus pornire). La programe de zeci de milisecunde diferențele de metodă contează; la workload-urile de 1–2 s, nu.
- **Graficele depind de numele fișierelor** (`<workload>-<ipc>-<rol>.json`); alte fișiere din director sunt sărite cu un mesaj.
