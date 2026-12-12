# Faza 5: scenarii noi și metrici de aplicație

Ce s-a adăugat în Faza 5 din [PLAN.md](PLAN.md): scenarii în care workload-ul e perturbat din afară, un workload configurabil (`scenarios/`), metrici de aplicație culese cu uprobes și grafice care le pun lângă metricile de kernel. Faza folosește tot ce există deja: metricile de scheduler ([FAZA1.md](FAZA1.md)), syscall-urile lente cu dovezi ([FAZA2.md](FAZA2.md)), graficele ([FAZA3.md](FAZA3.md)), I/O și block I/O ([FAZA4.md](FAZA4.md)).

Puncte din lista de bonus acoperite:

| Punct din lista de bonus | Unde |
|---|---|
| scenarii noi: rafale, consumer lent, încărcare de CPU (`stress-ng`), mai mulți consumatori | 5.1–5.3: `scripts/scenario.sh`, `scenarios/` |
| metrici de aplicație (latența mesajului, adâncimea cozii) corelate cu metricile de kernel | 5.4, 5.5: `observer/app.bpf.h`, `observer/app.c`, `scripts/plot.py` |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| 5.1 | `scripts/scenario.sh`: `baseline`, `cpu-load`, `slow-consumer`; `RUN_NAME` și `CONSUMER_CGROUP` în `run.sh` | `cpu-load and slow-consumer scenarios` |
| 5.2 | workload-ul `scenarios/` (`sc-unix-*`, `sc-shm-*`), adăugat în `run.sh` | `configurable scenario workload` |
| 5.3 | scenariile `burst` și `multi-consumer` | `burst and multi-consumer scenarios` |
| 5.4 | opțiunea `--app`, marcajele din `scenarios/`, `scripts/validate-app.py` | `application-level metrics via uprobes` |
| 5.5 | scenariile `cpu-spike` și `disk-spike`, graficele de scenarii, tabelul de aplicație din `scripts/summarize.py` | `cpu-spike and disk-spike scenarios, scenario charts, application summary table` |
| documentație | acest fișier, `CLAUDE.md`, `PROGRES.md`, graficele noi din `plots/` | `docs for Phase 5` |

## Cum rulezi

```console
bazel build //...
scripts/scenario.sh <scenariu> [ipc] [rol]      # ipc implicit unix, rol implicit both
./run.sh scenarios <shm|unix> [consumer|producer|both]   # workload-ul configurabil, parametri SC_*
SC_APP=1 ./run.sh scenarios unix both           # cu metrici de aplicație
sudo ./bazel-bin/observer/observer --app BINAR [--app BINAR2] PID...
sudo scripts/validate-app.py [DIR_BINARE]       # metricile de aplicație față de răspunsuri cunoscute
scripts/plot.py results                         # și graficele scenario-*.png
scripts/summarize.py results                    # ultimul tabel: marcajele de aplicație
```

Ieșirea unui scenariu este `results/scenario-<scenariu>-<ipc>-<rol>.json`.

| Scenariu | Workload | Ce se întâmplă |
|---|---|---|
| `baseline` | `market-data-long` | nimic în plus; termen de comparație |
| `cpu-load` | `market-data-long` | `stress-ng --cpu $(nproc)` pe toată durata |
| `slow-consumer` | `market-data-long` | consumer-ul e pus într-un cgroup v2 cu `cpu.max` = 20% dintr-un CPU |
| `burst` | `scenarios` | producer-ul trimite 50000 de mesaje, apoi face o pauză de 250 ms; eșantionare la 100 ms |
| `multi-consumer` | `scenarios` | 3 consumatori |
| `cpu-spike` | `scenarios`, ritm constant (~80000 mesaje/s) | `stress-ng --cpu 2×nproc` doar 4 s, la mijlocul rulării; cu `--app` |
| `disk-spike` | `scenarios`, ~450 mesaje/s, consumer cu log și `fsync` la fiecare mesaj | `stress-ng --hdd 4` pe același disc, 4 s la mijlocul rulării; cu `--app` |

Variabile de mediu ale `scripts/scenario.sh`: `SCENARIO_WORKLOAD` (alt workload pentru primele trei), `STRESS_CPUS`, `CPU_QUOTA`, `SPIKE_AFTER`, `SPIKE_SECONDS`, `STRESS_DISK`, `SC_APP=0` (fără metrici de aplicație), `WORKLOAD_BIN`, `OBSERVER_ARGS`.

Parametrii workload-ului `scenarios` (toți opționali, descriși în `scenarios/shared-libs/scenario.h`):

| Variabilă | Cine o citește | Ce face |
|---|---|---|
| `SC_MESSAGES` | producer | numărul de mesaje (implicit 3000000, cât `market-data-long`) |
| `SC_BURST`, `SC_PAUSE_US` | producer | pauză de `SC_PAUSE_US` după fiecare `SC_BURST` mesaje |
| `SC_CONSUMERS` | producer `unix`, `run.sh` | numărul de consumatori |
| `SC_DELAY_US` | consumer | somn la fiecare mesaj |
| `SC_LOG`, `SC_SYNC_EVERY` | consumer | scrie fiecare actualizare într-un fișier, cu `fsync` la fiecare N |
| `SC_MARK_EVERY` | ambele | apelează marcajele doar la fiecare al N-lea mesaj |

| Opțiune nouă a observer-ului | Ce face |
|---|---|
| `--app BINAR` | pune uprobes pe `work_publish`, `work_start` și `work_finish` din `BINAR`; se poate da de mai multe ori (producer și consumer sunt binare diferite) |

## Cum funcționează

### 5.1 Perturbări din afară

Workload-urile originale nu sunt modificate. `scripts/scenario.sh` pregătește perturbarea, apoi cheamă `run.sh` cu numele fișierului de ieșire în `RUN_NAME`.

- **`cpu-load`**: `stress-ng` pornește cu o secundă înaintea workload-ului și e oprit la final.
- **`slow-consumer`**: scriptul creează `/sys/fs/cgroup/observer-scenario-<pid>`, activează controller-ul `cpu` și scrie `20000 100000` în `cpu.max`. `run.sh` mută consumer-ul în cgroup imediat după pornire (`CONSUMER_CGROUP`). La final cgroup-ul e șters și controller-ul e dezactivat dacă scriptul l-a activat.
- Într-un container, cgroup-ul părinte conține el însuși procese, deci cel nou trebuie făcut `threaded` (altfel mutarea e refuzată cu `EOPNOTSUPP`). Scriptul face asta doar când tipul raportat e `domain invalid`.

### 5.2 Workload-ul `scenarios/`

E o copie a `market-data` (variantele `unix-sock` și `shm`), cu aceeași structură de directoare și cu binare `sc-*`. Diferențe față de original:

- mesajele sunt generate în program (aceleași 10 simboluri, prețuri pseudo-aleatoare), nu citite din `updates.txt`;
- fiecare mesaj are un număr de ordine `seq` (1, 2, 3, ...) lângă marca de timp `CLOCK_MONOTONIC`;
- nu se mai afișează câte o linie pe mesaj, doar un total la final;
- producer-ul `unix` acceptă `SC_CONSUMERS` conexiuni și împarte mesajele pe rând;
- la `shm`, oricâți consumatori iau din același buffer circular; consumer-ul trezește toți cei care așteaptă (`pthread_cond_broadcast`), fiindcă producer-ul și ceilalți consumatori așteaptă pe aceeași condiție.

### 5.4 Metrici de aplicație

Kernelul nu poate ști unde începe și unde se termină un mesaj în memoria partajată sau într-un flux de bytes. Aplicația o spune prin trei funcții goale, `noinline`, pe care un instrument pune sonde (numele sunt cele din `observer/README.md` §12):

```c
void work_publish(uint64_t id);                     /* producer: mesajul id există */
void work_start(uint64_t id, uint64_t publish_ns);  /* consumer: începe mesajul id */
void work_finish(uint64_t id);                      /* consumer: l-a terminat */
```

`publish_ns` este marca de timp din mesaj. `bpf_ktime_get_ns()` folosește același ceas (`CLOCK_MONOTONIC`), deci latența se calculează fără sincronizare de ceasuri.

- **Atașare** (`observer/app.c`): `bpf_program__attach_uprobe_opts` cu `func_name`, pentru orice proces care rulează binarul (`pid = -1`). Un marcaj care lipsește dintr-un binar e sărit; dacă lipsesc toate trei, observer-ul se oprește cu eroare.
- **Filtrare** (`observer/app.bpf.h`): programele rulează în contextul thread-ului care apelează marcajul și ies imediat dacă procesul nu e în `targets`.
- **`work_publish`**: numără apelul și ține minte cel mai mare `id` publicat de proces.
- **`work_start`**: numără, adaugă `now - publish_ns` la latență (sumă și histogramă), notează momentul în `thread_state.work_start_ns` și ține minte cel mai mare `id` început.
- **`work_finish`**: numără și adaugă `now - work_start_ns` la timpul de procesare, pe același thread.
- **`queue_depth`**: cel mai mare `id` publicat de vreun proces observat minus cel mai mare `id` început de consumer. Pozițiile stau într-un map separat (`app`, ARRAY după slot), pentru că sunt valori instantanee, nu contoare. Cheia apare doar după ce au fost văzute ambele capete.
- **Verificarea arhitecturii**: un uprobe scrie un breakpoint al kernelului peste o instrucțiune a binarului. Într-un binar de altă arhitectură, rulat prin emulare, acela nu e un breakpoint, ci cod stricat: programul crapă cu `SIGSEGV` (verificat aici cu `bpftrace` pe un binar x86_64 sub Rosetta). Observer-ul compară `e_machine` din antetul ELF cu arhitectura kernelului (`.rodata kernel_machine`) și refuză un astfel de binar.

Fără `--app`, cele trei programe nu sunt încărcate deloc.

### 5.5 Corelare aplicație–kernel

Cele două scenarii „spike” rulează workload-ul într-un ritm constant și îl perturbă doar câteva secunde la mijloc, deci aceeași rulare conține perioada liniștită, perturbarea și revenirea. `scripts/plot.py` desenează pentru fiecare un grafic cu panouri suprapuse, pe aceeași axă de timp: primul e ce vede aplicația (latența mesajului), celelalte sunt ce vede kernelul în aceleași intervale. Lângă fiecare panou apare coeficientul de corelație (Pearson) cu latența mesajului, calculat eșantion cu eșantion pe valorile desenate (logaritmi pe scările logaritmice).

## Ieșirea

Cu `--app`, linia `meta` primește `"app":[căile binarelor]`, iar fiecare `sample` primește cheile de mai jos (exemple reale din `results/scenario-cpu-spike-unix-both.json`, cu restul cheilor scoase).

Consumer, perioadă liniștită, apoi sub încărcare:

```json
{"timestamp":1797082005,"event":"sample","pid":1321609,"comm":"sc-unix-consume","interval_ms":250,"syscall_count":19999,"cpu_percent":9.8,"runnable_delay_ms":0.748,"messages_published":0,"messages_started":20000,"messages_finished":20000,"message_latency_avg_us":58.2,"message_latency_histogram_us":[0,12,18989,999,0,0,0,0],"processing_time_avg_us":0.2,"processing_time_histogram_us":[19926,68,6,0,0,0,0,0],"queue_depth":27}
{"timestamp":1797082008,"event":"sample","pid":1321609,"comm":"sc-unix-consume","interval_ms":249,"syscall_count":9600,"cpu_percent":6.2,"runnable_delay_ms":98.888,"messages_published":0,"messages_started":9600,"messages_finished":9600,"message_latency_avg_us":1484.8,"message_latency_histogram_us":[0,11,295,5162,4131,1,0,0],"processing_time_avg_us":0.3,"processing_time_histogram_us":[9522,75,3,0,0,0,0,0],"queue_depth":0}
```

Producer:

```json
{"timestamp":1797082005,"event":"sample","pid":1321550,"comm":"sc-unix-produce","interval_ms":250,"syscall_count":20152,"cpu_percent":8.0,"runnable_delay_ms":0.558,"messages_published":19952,"messages_started":0,"messages_finished":0,"message_latency_avg_us":0.0,"message_latency_histogram_us":[0,0,0,0,0,0,0,0],"processing_time_avg_us":0.0,"processing_time_histogram_us":[0,0,0,0,0,0,0,0]}
```

| Cheie | Ce înseamnă |
|---|---|
| `messages_published`, `messages_started`, `messages_finished` | apeluri ale celor trei marcaje în interval |
| `message_latency_avg_us`, `message_latency_histogram_us` | de la marca de timp a mesajului până la `work_start` |
| `processing_time_avg_us`, `processing_time_histogram_us` | de la `work_start` la `work_finish`, pe același thread |
| `queue_depth` | câte mesaje e în urmă consumer-ul față de ultimul publicat, în momentul eșantionului |

Histogramele au limitele din `latency_histogram_bounds_us`, ca toate celelalte. Mediile le completează, pentru că un bucket acoperă o decadă.

## Verificare

`scripts/validate-app.py` rulează `scenarios` sub observer de la prima instrucțiune (`observer --tree --app ... -- sh -c 'producer & consumer...'`), cu parametri care fac răspunsul cunoscut dinainte. Toate cele 28 de verificări trec; o parte din tabel:

| test | metric | observer | expected | ok |
|---|---|---:|---:|:-:|
| unix, 200000 messages | messages_published | 200000 | 200000 | yes |
| unix, 200000 messages | messages_started | 200000 | 200000 | yes |
| unix, 200000 messages | messages_finished | 200000 | 200000 | yes |
| shm, 200000 messages | messages_started | 200000 | 200000 | yes |
| unix, 200000 messages, SC_MARK_EVERY=10 | messages_published | 20000 | 20000 | yes |
| shm, 3000 messages, SC_DELAY_US=1000 | processing_time_avg_us | 1166.9 | 1000..1500 | yes |
| shm, 3000 messages, SC_DELAY_US=1000 | processing times of 1 ms .. 10 ms | 3000 | 2940..3000 | yes |
| shm, 3000 messages, SC_DELAY_US=1000 | queue_depth, median of the samples | 101 | 95..101 | yes |
| shm, 3000 messages, SC_DELAY_US=1000 | message latency / processing time, median of the samples | 101.5 | 98..104 | yes |
| unix, 300000 messages, 3 consumers | messages_started, consumer 1 | 100000 | 100000 | yes |
| unix, 300000 messages, 3 consumers | messages_started, consumer 2 | 100000 | 100000 | yes |
| unix, 300000 messages, 3 consumers | messages_started, consumer 3 | 100000 | 100000 | yes |

Testul cu `SC_DELAY_US=1000` pe `shm` leagă trei mărimi între ele: buffer-ul are 100 de locuri, deci coada stă la 101 (100 în buffer, unul în mâna producer-ului), iar un mesaj așteaptă procesarea celor 101 dinaintea lui: latența măsurată este de 101,5 ori timpul de procesare.

Alte verificări:

- **Refuzul binarelor emulate:** `observer --app bazel-bin/scenarios/sc-unix-consumer` dă aici `built for x86_64, but the kernel is arm64; a probe would crash code that runs under emulation` și iese cu 1. Un fișier care nu e ELF e refuzat la fel.
- **Fără regresii:** `scripts/validate-sched.py` trece în continuare (38 de verificări).
- **Scenariile `burst`:** fiecare rafală apare ca un interval cu 50001 syscall-uri la producer (`sendto` pentru fiecare mesaj plus un `clock_nanosleep`), urmat de intervale cu 0.
- **Costul unui marcaj** (buclă cu 5 milioane de apeluri, binar arm64 nativ): 0,8 ns fără sondă, 178 ns cu sondă. Din acestea, programele BPF iau 22 ns (`on_work_publish`), 49 ns (`on_work_start`) și 44 ns (`on_work_finish`), după `--self-stats`; restul e excepția de breakpoint.
- **Efectul asupra workload-ului** (`sc-unix`, 3 milioane de mesaje, binare native, mediana a 5 rulări): 1,29 s fără observer, 2,41 s cu observer, 3,93 s cu `--app` (trei marcaje pe mesaj), 2,91 s cu `--app` și `SC_MARK_EVERY=64`.

## Ce arată pe workload-uri

Cifrele sunt din rulările de aici (10 CPU-uri), din fișierele `results/scenario-*`.

### Încărcare de CPU și consumer lent (`plots/scenario-load.png`)

`market-data-long`, medii pe secundă de timp observat:

| scenariu | ipc | proces | syscall-uri/s | CPU % | involuntare/s | runnable ms/s | blocat ms/s |
|---|---|---|--:|--:|--:|--:|--:|
| baseline | unix | producer | 971K | 74,2 | 77 | 0,8 | 10 |
| baseline | unix | consumer | 968K | 74,0 | 1 | 1,4 | 11 |
| cpu-load | unix | producer | 328K | 42,1 | 64286 | 296 | 256 |
| cpu-load | unix | consumer | 327K | 38,8 | 401 | 371 | 214 |
| slow-consumer | unix | producer | 270K | 19,9 | 12 | 0,6 | 800 |
| slow-consumer | unix | consumer | 269K | 19,9 | 10 | 797 | 4 |
| baseline | shm | producer | 357K | 43,2 | 8 | 17 | 74 |
| baseline | shm | consumer | 453K | 42,7 | 0 | 14 | 81 |
| cpu-load | shm | producer | 150K | 34,7 | 104038 | 458 | 181 |
| cpu-load | shm | consumer | 193K | 32,1 | 18962 | 334 | 330 |
| slow-consumer | shm | producer | 164K | 16,4 | 27 | 2 | 655 |
| slow-consumer | shm | consumer | 206K | 16,3 | 8 | 648 | 11 |

- **Sub `stress-ng`** debitul scade la o treime (`unix`) sau la mai puțin de jumătate (`shm`). Timpul pierdut apare ca întârziere runnable (de la ~1 ms/s la 300–450 ms/s) și ca preempțiuni: producer-ul `unix` are 64000 de comutări involuntare pe secundă, față de 77.
- **Cu `cpu.max` la 20%** consumer-ul folosește exact 19,9% CPU. Kernelul îi ia CPU-ul cât e încă runnable, deci restul timpului apare la el ca întârziere runnable (797 ms/s), aproape fără comutări involuntare în plus.
- **Producer-ul nu e limitat, dar merge în ritmul consumer-ului:** 19,9% CPU și 800 ms/s blocat. Lista `slowest_syscalls` arată unde: `sendto` de 84 ms, din care 84 ms blocat (`unix`), respectiv `futex` de 82 ms (`shm`). E exact partea din perioada de 100 ms în care consumer-ul e oprit.
- Cele două cauze de încetinire se deosebesc deci din metrici: la lipsă de CPU ambele procese au întârziere runnable; la un consumer limitat, unul e runnable și celălalt blocat.

### Rafale (`plots/timeseries-scenario-burst.png`)

- La 100 ms, rafalele apar ca dinți în `syscall_count` și `cpu_percent`; între ele procesele sunt blocate integral (~100 ms din 100).
- **`unix`**: o rafală de 50000 de mesaje înseamnă 50000 de `sendto` și 50000 de `recvfrom`, dar aproape nicio comutare de context (94 de comutări voluntare la producer în toată rularea, cam două pe rafală).
- **`shm`**: aceeași rafală costă doar ~13000 de `futex` de fiecare parte, dar ~85 de comutări voluntare la producer și ~180 la consumer pe rafală: sincronizarea prin mutex și condiție adoarme și trezește des procesele.

### Mai mulți consumatori (`plots/scenario-multi-consumer.png`)

- **`unix`, 3 consumatori:** fiecare primește exact o treime din mesaje (965K de `recvfrom` fiecare, în perioada observată). Fiecare e mai rapid decât partea lui de flux, deci golește socket-ul și adoarme: 100000–127000 de comutări voluntare în 4 s, față de ~370 pe secundă la consumer-ul singur din `baseline`.
- **`shm`, 3 consumatori** (rulare nativă cu `--app`, 1 milion de mesaje): mesajele se împart 34% / 31% / 34%, fără nicio regulă de împărțire în cod. Latența medie a mesajului scade de la 91 µs la ~20 µs, iar timpul total de CPU crește de la 1,67 s la 2,01 s. Numărul de apeluri `futex` scade (producer: de la 1,19 milioane la 365000); nu am o explicație verificată pentru asta.

### Vârf de încărcare de CPU (`plots/scenario-cpu-spike.png`)

| ipc | perioadă | mesaje/s | latență medie | runnable consumer | runnable producer |
|---|---|--:|--:|--:|--:|
| unix | liniștită | 79500 | 49 µs | 3 ms/s | 2 ms/s |
| unix | cu `stress-ng` | 51600 | 638 µs | 283 ms/s | 362 ms/s |
| shm | liniștită | 83500 | 45 µs | 3 ms/s | 3 ms/s |
| shm | cu `stress-ng` | 55100 | 483 µs | 260 ms/s | 321 ms/s |

- Latența mesajului crește de 10–13 ori exact în intervalele în care crește întârzierea runnable a consumer-ului: corelația dintre cele două este 0,96 (`unix`) și 0,97 (`shm`).
- Timpul de procesare rămâne 0,2–0,3 µs: mesajele nu sunt procesate mai încet, ci așteaptă mai mult până când consumer-ul primește un CPU.
- Debitul scade cu o treime pentru că și producer-ul se trezește cu întârziere după fiecare pauză.

### Vârf de încărcare pe disc (`plots/scenario-disk-spike.png`)

- În perioadele liniștite, timpul de procesare este durata `fsync` (0,3–0,9 ms), iar cererile de disc ale consumer-ului durează sub 1 ms.
- Cât scrie `stress-ng` pe același disc, `fsync` durează 50–300 ms, cererile de disc ajung la zeci și sute de ms, iar consumer-ul procesează ~20 de mesaje/s în loc de ~490.
- Coada se umple până la limita mecanismului de IPC: 101 mesaje la `shm` (buffer-ul circular), 278 la `unix` (buffer-ul socket-ului). Latența mesajului ajunge la 1–4 s.
- Timpul de procesare și durata `fsync` urmăresc latența cu corelație 0,89–0,92; consumer-ul are sub 1% CPU și e blocat ~990 ms/s. Cauza e deci discul, nu CPU-ul, și se vede fără a citi codul aplicației.

## Abateri de la PLAN.md

| În plan | Ce s-a făcut | De ce |
|---|---|---|
| consumer-ul pornit direct în cgroup | `run.sh` îl mută imediat după pornire | consumer-ul rămâne neprivilegiat; câteva ms nelimitate nu contează la o rulare de 10 s |
| copie a `market-data` care citește `updates.txt` | mesaje generate în program, fără afișare pe mesaj | durata se alege din `SC_MESSAGES`, fără fișier de intrare |
| parametrii `SC_BURST`, `SC_PAUSE_US`, `SC_DELAY_US`, `SC_CONSUMERS` | în plus `SC_MESSAGES`, `SC_LOG`, `SC_SYNC_EVERY`, `SC_MARK_EVERY` | necesare pentru scenariul de disc și pentru costul marcajelor |
| cheia `messages` | `messages_published`, `messages_started`, `messages_finished` | producer-ul și consumer-ul numără lucruri diferite |
| `queue_depth` = publicate − începute | din ID-uri: ultimul publicat − ultimul început | rămâne corect când marcajele sunt apelate doar la fiecare al N-lea mesaj |
| doar histograme | și mediile `*_avg_us` | un bucket acoperă o decadă; graficele în timp au nevoie de o valoare |
| `--app BINAR` | se poate repeta; binarele de altă arhitectură sunt refuzate | producer și consumer sunt binare diferite; un uprobe strică un binar emulat |
| marcajele la fiecare al N-lea mesaj | implicit la fiecare mesaj; `SC_MARK_EVERY` le rărește | numărătorile ies exacte; fără sondă un apel costă sub 1 ns |
| 5.5: doar grafice | două scenarii noi (`cpu-spike`, `disk-spike`) plus grafice | corelarea se vede clar doar când perturbarea apare și dispare în aceeași rulare |
| `results/` cu scenariile comise | generate, necomise | `results/` se comite la pasul 6.1 (vezi [PROGRES.md](PROGRES.md)) |

## Limite cunoscute

- **Aici uprobes merg doar pe binare arm64 native.** Binarele făcute de Bazel sunt x86_64 și rulează prin Rosetta, deci `--app` le refuză. Verificarea s-a făcut pe copii native ale `scenarios/`, compilate de mână și date prin `WORKLOAD_BIN`:

  ```console
  apt install gcc-aarch64-linux-gnu
  mkdir -p /var/tmp/sc-native
  for v in unix:unix-sock shm:shm; do for r in producer consumer; do
    aarch64-linux-gnu-gcc -O2 -static -pthread -o /var/tmp/sc-native/sc-${v%%:*}-$r scenarios/${v##*:}/$r.c
  done; done
  WORKLOAD_BIN=/var/tmp/sc-native scripts/scenario.sh cpu-spike unix
  sudo scripts/validate-app.py /var/tmp/sc-native
  ```

  Pe VM-ul de curs binarele Bazel sunt native și `SC_APP=1 ./run.sh scenarios unix both` ar trebui să meargă direct; rămâne de verificat la pasul 6.3.
- **Prezența sondelor costă și când marcajele nu sunt apelate.** `sc-unix` cu `--app` și niciun marcaj apelat durează 2,90 s față de 2,40 s (3 milioane de mesaje). Un singur proces care face 3 milioane de syscall-uri sau doar calcule nu e încetinit de sonde, deci costul nu e în calea syscall-urilor. Cauza nu e stabilită.
- **`queue_depth` cere ID-uri crescătoare și producer-ul observat.** E aproximativ (cele două poziții nu sunt citite în același moment). Cu mai mulți consumatori arată cât e fiecare în urma ultimului mesaj publicat, nu coada lui proprie.
- **Latența mesajului pornește de la marca de timp pusă de producer,** deci include și așteptarea unui loc liber în buffer sau în socket. Cere ca marca să fie `CLOCK_MONOTONIC` de pe aceeași mașină; o marcă din viitor e ignorată.
- **Timpul de procesare e pe thread:** `work_start` și `work_finish` trebuie apelate de același thread, fără imbricare.
- **Limitarea prin `cpu.max` apare ca întârziere runnable,** nu ca timp blocat: thread-ul rămâne runnable cât e oprit de kernel.
- **Momentul vârfului nu e scris în rezultate.** `SPIKE_AFTER` se numără de la pornirea scriptului; în grafice vârful se recunoaște după metrici.
- **„Media” latenței cererilor de disc din grafic e estimată** din histograma pe decade (mijlocul geometric al fiecărui bucket).
- **`disk-spike` are nevoie de un disc real:** logul stă implicit în `/var/tmp`. Pe un director partajat cu gazda nu apar cereri de disc.
- **Scenariile au fost măsurate o singură dată,** pe o mașină pe care mai rula o buclă rămasă dintr-o sesiune veche (vezi [PROGRES.md](PROGRES.md)). Cifrele arată ordinul de mărime al efectelor, nu valori de referință.
