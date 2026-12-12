# Raport: eBPF Market Data Observer

**Autori:** Chirata Andrei, Nicolescu David

Raportul are trei părți: cum au fost obținute datele, analiza cerută de enunț (secțiunea 3) și câte o secțiune pentru fiecare funcționalitate din lista de bonus (secțiunile 4–9), cu ce face, cum a fost măsurată, un exemplu de ieșire și ce arată. Limitele cunoscute sunt în secțiunea 10, iar cum am lucrat, inclusiv cum am folosit un LLM, în secțiunea 12.

Exemplele JSON sunt rupte pe mai multe rânduri ca să poată fi citite; în fișiere, fiecare obiect e pe o singură linie.

## Cuprins

1. [Rezumat](#1-rezumat)
2. [Cum au fost obținute datele](#2-cum-au-fost-obținute-datele)
3. [Analiza](#3-analiza)
   - [3.1 Care mecanism IPC face cele mai multe syscall-uri? De ce?](#31-care-mecanism-ipc-face-cele-mai-multe-syscall-uri-de-ce)
   - [3.2 De ce se comportă `shm` altfel decât socket-urile?](#32-de-ce-se-comportă-shm-altfel-decât-socket-urile)
   - [3.3 Cum se schimbă histograma între `cpu-intensive` și `io-intensive`?](#33-cum-se-schimbă-histograma-între-cpu-intensive-și-io-intensive)
4. [Observer-ul: opțiuni, procese, evenimente](#4-observer-ul-opțiuni-procese-evenimente)
5. [Metrici de scheduler](#5-metrici-de-scheduler)
6. [Statistici de syscall, alerte, stive](#6-statistici-de-syscall-alerte-stive)
7. [Memorie și I/O](#7-memorie-și-io)
8. [Grafice, comparație cu alte unelte, overhead](#8-grafice-comparație-cu-alte-unelte-overhead)
9. [Scenarii și metrici de aplicație](#9-scenarii-și-metrici-de-aplicație)
10. [Limite cunoscute](#10-limite-cunoscute)
11. [Cum se reproduce]( #11-cum-se-reproduce)
12. [Cum am lucrat](#12-cum-am-lucrat)

## 1. Rezumat

Observer-ul (`observer/`, C + eBPF + `libbpf`) se atașează la unul sau mai multe procese și scrie, la fiecare interval, câte o linie JSON pe proces cu ce face acel proces din punctul de vedere al kernelului. Partea obligatorie (TODO 1–6) e descrisă în [TODO1-6.md](docs/TODO1-6.md), iar arhitectura în [ARHITECTURA.md](docs/ARHITECTURA.md). Cheile cerute de enunț au rămas neschimbate în ieșire.

Răspunsurile la cele trei întrebări, pe scurt:

- **Socket-urile fac cele mai multe syscall-uri, iar `unix` și `net` fac la fel de multe:** un `sendto` și un `recvfrom` pentru fiecare mesaj (3 000 001 mesaje → 3 021 840 de syscall-uri la consumer, pe ambele). `shm` face de ~2,7 ori mai puține, toate `futex`. Numărul ține însă de cum folosește programul mecanismul, nu de mecanism: la `cpu-intensive`, `unix` trimite totul în 10 apeluri `writev`, iar `net` face 10 000 de `sendto`.
- **La `shm` datele nu trec prin kernel.** Kernelul e chemat doar pentru sincronizare (`futex`), când un proces trebuie să adoarmă sau să-l trezească pe celălalt. De aceea numărul de syscall-uri depinde de potrivirea dintre ritmul celor două procese (diferă de la o rulare la alta), o treime din apeluri se întorc cu eroare, comutările de context sunt de 10–14 ori mai multe, iar bytes citiți prin syscall-uri sunt practic zero.
- **La `cpu-intensive` histograma e aproape goală și aproape toată în `<10us`; la `io-intensive` două treimi din apeluri trec în `<100us`** (pe disc real: o treime în `<1ms`), pentru că fiecare mesaj costă un `write` și un `fsync`. La primul, timpul se duce în user space (procesul stă pe CPU toată viața lui și petrece ~7 ms în syscall-uri); la al doilea, în syscall-uri (630 ms din cele 670 ms de viață, cea mai mare parte blocat).

Toată lista de bonus din enunț e acoperită:

| Punct din lista de bonus | Secțiune |
|---|---|
| CPU time și utilizare; context switches și migrări; runnable delay; off-CPU (runnable / blocat) | [5](#5-metrici-de-scheduler) |
| page faults (minor / major); RSS; I/O pe fișier, socket sau pipe; latența block I/O | [7](#7-memorie-și-io) |
| thread lifecycle (`thread_start`, `thread_exit`) | [4.4](#44-ring-buffer-și-ciclul-de-viață-al-thread-urilor) |
| defalcare per syscall; top N cele mai lente; stive user-space | [6](#6-statistici-de-syscall-alerte-stive) |
| mai multe procese / arbore de procese | [4.3](#43-mai-multe-procese-arbore-de-procese-modul-spawn) |
| logging pe niveluri și fișier de log; opțiuni de linie de comandă | [4.1](#41-opțiuni-de-linie-de-comandă), [4.2](#42-logging-pe-niveluri) |
| evenimente individuale prin ring buffer | [4.4](#44-ring-buffer-și-ciclul-de-viață-al-thread-urilor) |
| alerte de latență cu dovezi | [6.3](#63-dovezi-de-planificare-și-alerte-de-latență) |
| overhead-ul observer-ului | [8.3](#83-overhead-ul-observer-ului) |
| script de grafice | [8.1](#81-grafice) |
| scenarii noi: rafale, consumer lent, încărcare de CPU, mai mulți consumatori | [9.1](#91-scenarii) |
| metrici de aplicație corelate cu cele de kernel | [9.2](#92-metrici-de-aplicație), [9.3](#93-corelarea-cu-metricile-de-kernel) |
| comparație cu `strace -c`, `perf trace`, `bpftrace` | [8.2](#82-comparație-cu-alte-unelte) |

## 2. Cum au fost obținute datele

### Rulările

| Ce | Comandă | Fișiere |
|---|---|---|
| fiecare workload × IPC × rol | `scripts/run-all.sh` | `results/<workload>-<ipc>-<rol>.json` (24) |
| producer și consumer în același fișier | `./run.sh market-data-long unix both`, `./run.sh cpu-intensive shm both` | `results/*-both.json` (2) |
| scenarii (secțiunea 9) | `scripts/scenario.sh <scenariu> <unix\|shm>` | `results/scenario-*.json` (14) |
| `io-intensive` pe disc real (secțiunile 3.3 și 7) | consumer-ul pornit de mână din `/var/tmp` | `results/disk/*.json` (3) |
| overhead (secțiunea 8.3) | `scripts/overhead.py` | `results/overhead/overhead.json` |

Tabelele din raport vin din `scripts/summarize.py results`, iar graficele din `scripts/plot.py results` (directorul `plots/`).

`run.sh` pornește producer-ul, apoi consumer-ul, cu ieșirea standard în `/dev/null`, și atașează observer-ul la procesul ales. **Procesul observat pornește oprit** (`SIGSTOP` înainte de `exec`) și e lăsat să ruleze abia după ce observer-ul s-a atașat. Fiecare fișier acoperă deci procesul de la prima instrucțiune până la ieșire, iar totalurile de mai jos sunt pe toată viața procesului, inclusiv cele ~138 de syscall-uri de pornire și oprire (încărcarea programului și a bibliotecilor). Fără asta, `market-data` (100 de mesaje, ~10 ms) se termina înainte ca observer-ul să apuce să se atașeze. Toate fișierele au `unmatched_exits`, `start_failures` și `dropped_events` zero.

### Workload-urile

| Workload | Ce face | Mărime |
|---|---|---|
| `market-data` | producer-ul trimite actualizări `SIMBOL PREȚ`, consumer-ul le pune într-un hashmap | 100 de mesaje |
| `market-data-long` | același cod, cu un fișier de intrare generat (`gen-updates.sh`); adăugat de noi, pentru că 100 de mesaje dau un singur eșantion | 3 000 001 mesaje în rulările din `results/` (vezi mai jos) |
| `cpu-intensive` | producer-ul calculează valori (Collatz), consumer-ul calculează din nou pe fiecare | 10 000 de valori × 3000 de pași (`unix`, `net`); 50 000 × 5000 (`shm`) |
| `io-intensive` | ca `market-data`, dar consumer-ul scrie fiecare actualizare într-un fișier și face `fsync` | 10 000 de mesaje |

**`market-data-long` a avut în aceste rulări 3 000 001 mesaje, nu 3 000 000.** Generatorul fișierului de intrare adăuga la sfârșit o linie goală, pe care producer-ul o trimite ca pe orice alt mesaj. Generatorul a fost corectat după ce rezultatele erau făcute și scrie acum exact 3 000 000 de linii, deci o rulare nouă are cu un mesaj (un `sendto` și un `recvfrom`) mai puțin decât cifrele de aici.

Workload-urile din enunț nu au fost modificate. La `cpu-intensive`, varianta `shm` are în cod de ~8 ori mai multă muncă decât celelalte două, deci duratele lor nu se compară între ele.

### Mediul

Măsurătorile sunt făcute într-un container Docker cu 10 CPU-uri, kernel `7.0.14-linuxkit`. Două particularități ale lui contează la citirea cifrelor:

- **Kernelul e arm64, iar programele sunt x86_64, traduse de Rosetta.** Observer-ul își ia arhitectura din BTF-ul kernelului, deci numele syscall-urilor sunt cele corecte. `strace` și `perf` nu funcționează însă aici (secțiunea 8.2), iar fiecare `exec` apare de două ori în evenimente (`process_exec`, două `execve`).
- **Directorul de lucru e partajat cu gazda și nu trece prin stratul de block al kernelului.** Un `write` într-un fișier de aici e o cerere sincronă către gazdă (zeci de µs), iar `fsync` nu produce cereri de disc. De aceea `io-intensive` a fost rulat și dintr-un director de pe discul mașinii virtuale (`results/disk/`).

Cifrele absolute (durate, rate) sunt ale acestui mediu. Concluziile de mai jos se sprijină pe numărători (câte apeluri, de care fel, câte comutări), care nu depind de el.

## 3. Analiza

### 3.1 Care mecanism IPC face cele mai multe syscall-uri? De ce?

Syscall-uri pe toată viața procesului (`syscall_count` adunat pe eșantioane), consumer / producer:

| workload | `shm` | `unix` | `net` |
|---|--:|--:|--:|
| `market-data` (100 de mesaje) | 139 / 147 | 238 / 250 | 238 / 249 |
| `market-data-long` (3 000 001 mesaje) | 1 134 207 / 1 036 507 | 3 021 840 / 3 028 071 | 3 021 840 / 3 028 070 |
| `cpu-intensive` (10 000 de valori; 50 000 la `shm`) | 137 / 138 | 145 / 152 | 10 136 / 10 140 |
| `io-intensive` (10 000 de mesaje) | 30 121 / 20 036 | 30 208 / 10 239 | 30 209 / 10 238 |

Din ce sunt făcute cifrele, după tabelul per syscall (`syscalls[]`, secțiunea 6.1):

| workload, IPC, rol | principalele syscall-uri |
|---|---|
| `market-data-long` `unix` consumer | `recvfrom` 3 000 002, `write` 21 702 |
| `market-data-long` `net` consumer | `recvfrom` 3 000 002, `write` 21 702 |
| `market-data-long` `shm` consumer | `futex` 1 112 366 (346 627 cu eroare), `write` 21 702 |
| `market-data-long` `unix` / `net` producer | `sendto` 3 000 001, `write` 21 702, `read` 6226 |
| `market-data-long` `shm` producer | `futex` 1 008 440 (291 130 cu eroare), `write` 21 702, `read` 6226 |
| `cpu-intensive` `net` consumer / producer | `recvfrom` 10 001 / `sendto` 10 000 |
| `cpu-intensive` `unix` consumer / producer | `readv` 10 / `writev` 10 |
| `io-intensive` `unix` consumer | `write` 10 066, `fsync` 10 001, `recvfrom` 10 001 |
| `io-intensive` `shm` consumer | `write` 10 066, `fsync` 10 001, `futex` 9912 |
| `io-intensive` `unix` / `net` producer | `sendto` 10 000 |
| `io-intensive` `shm` producer | `futex` 19 800 |

![Syscall-urile market-data-long](plots/syscalls-market-data-long.png)

**Socket-urile fac cele mai multe syscall-uri, iar `unix` și `net` sunt la egalitate.**

- **La socket-uri, un mesaj costă un syscall de fiecare parte.** Producer-ul face un `sendto` pentru fiecare mesaj, consumer-ul un `recvfrom`: 3 000 001 și 3 000 002 la 3 000 001 mesaje (apelul în plus al consumer-ului e cel care întoarce 0, la închiderea conexiunii). Kernelul e singurul drum între cele două procese, deci fiecare mesaj trebuie să intre în el o dată la trimitere și o dată la primire.
- **`unix` și `net` fac același număr de apeluri** (3 021 840 la consumer, identic), pentru că codul e același: `send_all` / `recv_all` pe câte un mesaj. Tipul socket-ului schimbă cât costă un apel, nu câte sunt. Diferența se vede în bytes: 96 003 139 citiți pe `unix` față de 81 003 134 pe `net`, adică exact 32 și 27 de bytes pe mesaj (structura `PacketData` e împachetată cu `#pragma pack` doar în varianta `net`).
- **`shm` face de ~2,7 ori mai puține** (1,13 milioane față de 3,02 milioane la consumer) și niciunul nu transportă date: sunt apeluri `futex`, făcute doar când un proces trebuie să aștepte sau să-l trezească pe celălalt (secțiunea 3.2). La `market-data`, unde buffer-ul de 100 de locuri încape toate cele 100 de mesaje, `shm` nu face **niciun** syscall pentru transfer: 139 de apeluri față de 238, din care 101 sunt `recvfrom`.
- **Restul apelurilor sunt aceleași la toate trei:** ~138 la pornire și oprire, 21 702 `write` (afișarea „Consumed N”, în blocuri de 4096 de bytes, pentru că ieșirea standard nu e un terminal) și, la producer, 6226 de `read` din fișierul de intrare.

**Numărul de syscall-uri ține de cum folosește programul mecanismul, nu de mecanism.** Două cazuri din tabel o arată:

- **`cpu-intensive`: `net` face 10 136, iar `unix` doar 145.** Varianta `net` trimite fiecare valoare separat (10 000 de `sendto` de câte 4 bytes), pe când varianta `unix` le trimite pe toate la final, cu `writev` pe câte 1024 de valori (10 apeluri). Același socket, de 1000 de ori mai puține syscall-uri, prin gruparea mesajelor. `shm` nu face niciunul: consumer-ul verifică în buclă dacă a apărut o valoare nouă, fără să adoarmă vreodată (secțiunea 3.2).
- **`io-intensive`: producer-ul `shm` face de două ori mai multe syscall-uri decât cei cu socket** (20 036 față de 10 239). Consumer-ul e lent (un `fsync` pe mesaj), deci buffer-ul partajat e mereu plin: pentru fiecare mesaj producer-ul adoarme până se eliberează un loc (`futex` de așteptare) și apoi își trezește consumer-ul (`futex` de trezire). La socket, același producer face un singur `sendto` pe mesaj și doarme în el când buffer-ul socket-ului e plin. Deci `shm` e ieftin în syscall-uri doar cât timp procesele nu trebuie să se aștepte unul pe altul.

![Syscall-urile cpu-intensive](plots/syscalls-cpu-intensive.png)

În grafic se vede primul caz: la `net`, 10 000 de `recvfrom` și `sendto`; la `unix`, 10 `readv` și 10 `writev`; la `shm`, doar apelurile de la încărcarea programului.

La consumer-ul `io-intensive`, IPC-ul aproape nu mai contează: 20 067 din cele ~30 200 de apeluri sunt `write` și `fsync`, la fel pentru toate cele trei variante.

### 3.2 De ce se comportă `shm` altfel decât socket-urile?

Pentru că la `shm` datele nu trec prin kernel. Producer-ul scrie mesajul direct într-o zonă de memorie mapată în ambele procese (`shm_open` + `mmap`), iar consumer-ul îl citește de acolo. Kernelul e chemat doar pentru sincronizare: buffer-ul circular e păzit de un `pthread_mutex` și de o variabilă de condiție, iar acestea ajung la `futex` numai când un proces chiar trebuie să adoarmă (buffer gol sau plin, mutex ocupat) sau să-l trezească pe celălalt. De aici vin toate diferențele pe care le vede observer-ul (`market-data-long`, consumer, din `results/`):

| metrică | `shm` | `unix` | `net` |
|---|--:|--:|--:|
| syscall-uri | 1 134 207 | 3 021 840 | 3 021 840 |
| syscall-ul dominant | `futex` 1 112 366 | `recvfrom` 3 000 002 | `recvfrom` 3 000 002 |
| `syscall_errors` | 346 631 | 4 | 4 |
| bytes citiți (`read_bytes`) | 3107 | 96 003 139 | 81 003 134 |
| timp în syscall-ul dominant | 266 ms | 1052 ms | 460 ms |
| timp de CPU (`cpu_time_ms`) | 853 ms | 2006 ms | 1443 ms |
| durata procesului | 0,88 s | 2,01 s | 1,44 s |
| comutări voluntare | 1577 | 152 | 114 |
| timp blocat (`off_cpu_blocked_ms`) | 62 ms | 34 ms | 34 ms |

- **Transferul nu apare deloc ca I/O.** Consumer-ul `shm` are 3107 bytes citiți, toți de la încărcarea programului; la socket-uri sunt 96 MB, respectiv 81 MB. Tabelul pe descriptor (`io[]`, secțiunea 7.4) nu conține niciun socket la `shm`.
- **Numărul de syscall-uri nu mai e legat de numărul de mesaje.** La socket-uri e fix: un apel pe mesaj, identic la fiecare rulare. La `shm` sunt 0,37 apeluri `futex` pe mesaj în această rulare, iar cifra depinde de cât de des găsește consumer-ul buffer-ul gol, adică de potrivirea de ritm dintre cele două procese. În rulările pentru overhead (secțiunea 8.3), aceleași două procese au făcut împreună între 1,24 și 2,03 milioane de syscall-uri.
- **O treime din apeluri se întorc cu eroare, iar asta nu e o defecțiune.** 346 627 din cele 346 631 de `syscall_errors` sunt `futex`: valoarea s-a schimbat între verificarea din user space și intrarea în kernel, deci nu mai e nimic de așteptat și apelul se întoarce imediat (`EAGAIN`). La socket-uri sunt 4 erori pe toată rularea, toate de la pornire.
- **Mai puține syscall-uri, dar de 10–14 ori mai multe comutări de context.** Un `recvfrom` găsește de obicei date și se întoarce fără să adoarmă (152 de comutări voluntare la 3 milioane de apeluri). La `shm`, un `futex` de așteptare înseamnă că procesul chiar adoarme: 1577 de comutări, toate scurte (în histograma off-CPU, 1554 din cele 1579 de perioade durează sub 100 µs).
- **Mai puțin timp de CPU și o rulare mai scurtă:** 853 ms față de 2006 ms (`unix`) și 1443 ms (`net`). Munca economisită e cea a kernelului: copierea fiecărui mesaj în și din buffer-ul socket-ului.
- **Între socket-uri, `net` a fost aici mai ieftin pe apel decât `unix`** (0,15 µs față de 0,35 µs pe `recvfrom`), invers decât ne-am fi așteptat. Nu am verificat cauza în kernel. Cel mai probabil TCP lipește mesajele mici în segmente mari, din care `recvfrom` doar copiază, pe când un socket `unix` alocă și eliberează câte un buffer pentru fiecare `sendto`.

**Cazul extrem e `cpu-intensive` cu `shm`:** consumer-ul nu doarme niciodată. Verifică în buclă, sub mutex, dacă producer-ul a mai pus o valoare; mutex-ul e aproape mereu liber, deci se ia și se eliberează în user space. Rezultatul: 137 syscall-uri în 52 de secunde, toate la pornire și la oprire, 99% CPU și zero comutări voluntare în timpul lucrului. Văzut doar prin syscall-uri, procesul pare că nu face nimic; metricile de scheduler (secțiunea 5) arată că ține un CPU ocupat tot timpul. Prin comparație, consumer-ul `unix` stă blocat într-un singur `readv` de 4,88 s cât calculează producer-ul (51% CPU pe toată rularea, 445 ms/s blocat).

![cpu-intensive în timp](plots/timeseries-cpu-intensive.png)

Linia albastră (`shm`) stă la 100% CPU, cu zero syscall-uri, pe toată durata. Consumer-ul `unix` (portocaliu) e blocat ~1000 ms pe secundă în primele secunde, cât calculează producer-ul, apoi trece și el la 100% CPU.

### 3.3 Cum se schimbă histograma între `cpu-intensive` și `io-intensive`?

Histograma duratelor (`syscall_duration_histogram`, adunată pe toată rularea), consumer:

| workload | IPC | `<10us` | `<100us` | `<1ms` | `<10ms` | `>=10ms` | total |
|---|---|--:|--:|--:|--:|--:|--:|
| `cpu-intensive` | `shm` | 125 | 10 | 2 | 0 | 0 | 137 |
| `cpu-intensive` | `unix` | 133 | 8 | 3 | 0 | 1 | 145 |
| `cpu-intensive` | `net` | 10 111 | 21 | 3 | 1 | 0 | 10 136 |
| `io-intensive` | `shm` | 10 046 | 19 897 | 173 | 5 | 0 | 30 121 |
| `io-intensive` | `unix` | 10 190 | 19 940 | 76 | 2 | 0 | 30 208 |
| `io-intensive` | `net` | 10 195 | 19 988 | 23 | 3 | 0 | 30 209 |
| `io-intensive`, pe disc | `unix` | 20 174 | 28 | 9925 | 81 | 0 | 30 208 |

![Ponderea bucket-urilor de durată](plots/histogram-share.png)

![Histograma io-intensive](plots/histogram-io-intensive.png)

Aceeași histogramă pentru `io-intensive`, în număr de apeluri, pe axă logaritmică. La consumer, cele trei IPC-uri se suprapun. La producer se văd cele două forme de așteptare descrise mai jos: `sendto`-urile blocate ale `unix` în `>=10ms` și `futex`-urile `shm` în `<100us`.

- **`cpu-intensive`: puține apeluri, aproape toate sub 10 µs.** La `shm` și `unix` histograma conține practic doar pornirea programului (~140 de apeluri). La `net` se adaugă 10 001 `recvfrom` de 0,5 µs în medie: datele sunt deja în socket când le cere consumer-ul, deci apelul nu așteaptă. Singurele intrări din coadă sunt așteptările după celălalt proces: un `readv` de 4,88 s la consumer-ul `unix` (bucket-ul `>=10ms`), care stă blocat cât calculează producer-ul toate valorile.
- **`io-intensive`: de 3 ori mai multe apeluri decât mesaje, iar două treimi se mută în `<100us`.** Pentru fiecare mesaj consumer-ul face un apel de primire (`recvfrom` sau `futex`, sub 10 µs), un `write` (24 µs în medie la `unix`) și un `fsync` (37 µs). Cele două apeluri de scriere dau exact cele 66% din `<100us`. Forma e aceeași la toate cele trei IPC-uri: histograma e dată de scrierea pe disc, nu de transport.
- **Unde se duce timpul e diferența de fond.** Consumer-ul `cpu-intensive` `net` trăiește 6,1 s, toate pe CPU, din care ~7 ms în syscall-uri. Consumer-ul `io-intensive` `unix` trăiește 0,67 s, din care 0,17 s pe CPU și 0,63 s în syscall-uri, cu ~20 000 de comutări voluntare: câte una pentru fiecare `write` și fiecare `fsync`, în care procesul doarme până răspunde stocarea.
- **Pe un disc real coada se mută cu încă o decadă.** În `results/`, `write` și `fsync` au durate apropiate, pentru că directorul de lucru e partajat cu gazda (secțiunea 2). Rulat de pe discul mașinii virtuale (`results/disk/`), `write` durează 1,7 µs (doar copiază în page cache), iar `fsync` 288 µs în medie. Histograma devine două treimi în `<10us` (`recvfrom` și `write`) și o treime în `<1ms` (cele 10 001 `fsync`), iar rularea durează 2,95 s în loc de 0,67 s, din care 2,73 s blocat. Fiecare `fsync` apare și ca o cerere de disc a procesului (secțiunea 7.5).

**Producer-ul arată presiunea inversă (backpressure).** La `io-intensive` `unix`, producer-ul are 48 de apeluri în `>=10ms`: 47 sunt `sendto`-uri blocate până la 26 ms (al 48-lea e `accept`), pentru că buffer-ul socket-ului e plin cât timp consumer-ul e ocupat cu `fsync`. La `net`, buffer-ul TCP e destul de mare pentru toate cele 10 000 de mesaje, așa că producer-ul le trimite pe toate în ~17 ms și are un singur apel lung, `accept`. La `shm`, aceeași așteptare apare ca `futex`: 9627 de apeluri în `<100us`, cam unul pe mesaj, cât îi ia consumer-ului să elibereze un loc în buffer.

`accept`-ul de ~0,5 s care apare la fiecare producer cu socket (bucket-ul `>=10ms`) e așteptarea după consumer: `run.sh` îl pornește la o jumătate de secundă după producer.

## 4. Observer-ul: opțiuni, procese, evenimente

Fundația pe care stau celelalte funcționalități. Acoperă cinci puncte din lista de bonus: opțiuni de linie de comandă, logging pe niveluri, mai multe procese sau un arbore de procese, evenimente individuale prin ring buffer și ciclul de viață al thread-urilor. Detaliile de implementare sunt în [FAZA0.md](docs/FAZA0.md).

**Drumul unei cifre, pe scurt.** Procesele observate nu sunt modificate. Programele BPF rulează în kernel, la evenimentele produse de ele, și adună contoare în map-uri; observer-ul le citește la fiecare interval, scade eșantionul anterior și scrie o linie JSON. Evenimentele individuale (un thread nou, un syscall lent) vin separat, printr-un ring buffer.

| Eveniment din kernel | Ce măsoară programul BPF pus pe el | Secțiune |
|---|---|---|
| `raw_syscalls:sys_enter`, `sys_exit` | număr de syscall-uri, erori, durate, histogramă; bytes și operații de I/O | 3, 6, 7 |
| `sched_switch`, `sched_wakeup`, `sched_migrate_task` | timp de CPU, comutări, așteptare pentru un CPU, timp off-CPU | 5 |
| `sched_process_fork`, `exec`, `exit` | thread-uri și procese noi, arborele de procese | 4.3, 4.4 |
| `handle_mm_fault`, `kmem:rss_stat` | page faults și durata lor, RSS | 7 |
| `block_io_start`, `block_rq_issue`, `block_rq_complete` | cererile de disc și latența lor | 7.5 |
| uprobes pe `work_publish`, `work_start`, `work_finish` | latența mesajului, timpul de procesare, lungimea cozii | 9.2 |

### 4.1 Opțiuni de linie de comandă

**Ce face.**

```console
sudo ./bazel-bin/observer/observer [opțiuni] PID [PID...]
sudo ./bazel-bin/observer/observer [opțiuni] [PID...] -- COMANDĂ [ARG...]
```

| Opțiune | Ce face | Implicit |
|---|---|---|
| `-i, --interval MS` | intervalul de eșantionare | 1000 |
| `-d, --duration SEC` | se oprește după SEC secunde | până ies toate procesele sau până la Ctrl-C |
| `-o, --output FILE` | JSON în FILE în loc de stdout | stdout |
| `-t, --tree` | observă și copiii proceselor, existenți și viitori | nu |
| `-l, --log-file FILE` | diagnosticele în FILE în loc de stderr | stderr |
| `-v`, `-vv`, `-q` | mai multe diagnostice (DEBUG; cu mesajele libbpf și ale verifier-ului), respectiv doar erori | INFO |
| `-- COMANDĂ` | pornește COMANDĂ și o observă de la prima instrucțiune | |
| `--per-syscall K`, `--top N`, `--slow-us US`, `--alert-us US`, `--stacks` | detalii de syscall (secțiunea 6) | 8, 5, 1000, oprit, oprit |
| `--per-fd K` | I/O pe descriptor (secțiunea 7.4) | 4 |
| `--app BINAR` | metrici de aplicație (secțiunea 9.2) | oprit |
| `--self-stats`, `--no-sched` | costul observer-ului (secțiunea 8.3) | oprit |

Bucla de eșantionare nu doarme o secundă între citiri: fiecare eșantion are un termen fix pe `CLOCK_MONOTONIC`, deci timpul de citire a map-urilor nu se adună de la un interval la altul. Fiecare linie `sample` are `interval_ms`, durata măsurată a intervalului. Observer-ul se oprește singur când toate procesele observate au ieșit.

**Cum a fost măsurat.** `observer -i 200 -d 3 -o x.json PID` pe un proces care doarme: 15 linii `sample` cu `interval_ms` între 198 și 203, iar observer-ul se oprește singur după 3,3 s (3 s plus atașarea). Un PID inexistent dă `no process with PID ...` și cod de ieșire 1.

**Exemplu.** Prima linie a oricărui fișier descrie rularea (`results/market-data-long-unix-both.json`):

```json
{"timestamp":1797083211,"event":"meta","schema_version":2,"interval_ms":1000,"arch":"x86_64",
 "kernel":"7.0.14-linuxkit","syscall_histogram_bounds_us":[10,100,1000,10000],
 "latency_histogram_bounds_us":[1,10,100,1000,10000,100000,1000000],"per_syscall":8,"per_fd":4,
 "top_slow_syscalls":5,"slow_syscall_threshold_us":1000,"alert_threshold_us":0,"stacks":0,
 "scheduler":1,"self_stats":0,"page_faults":1,"app":[],
 "targets":[{"pid":1427140,"comm":"bash"},{"pid":1427141,"comm":"bash"}]}
```

**Ce arată.** Un fișier de rezultate se poate interpreta singur: are limitele histogramelor, setările și procesele observate. Procesele apar aici ca `bash` pentru că `run.sh` le pornește oprite, înainte de `exec` (secțiunea 2); liniile `sample` au numele real.

### 4.2 Logging pe niveluri

**Ce face.** Pe stdout (sau în `-o`) ajunge doar JSON. Diagnosticele trec prin `log.c`, cu nivelurile ERROR, WARN, INFO și DEBUG și cu ora la milisecundă; cu `--log-file` merg într-un fișier separat. Mesajele libbpf ajung în același log, iar la `-vv` observer-ul cere kernelului și statisticile verifier-ului.

**Exemplu** (ce scrie observer-ul pe stderr la `./run.sh market-data-long unix both`, plus două linii din `-vv`):

```text
15:46:51.617 INFO  observing PID 1427140 (bash), global tgid 82788, slot 0
15:46:51.618 INFO  observing PID 1427141 (bash), global tgid 82789, slot 1
15:46:51.622 INFO  sampling every 1000 ms; Ctrl-C to stop
15:46:54.342 INFO  PID 1427141 (mdl-unix-consum) exited
15:46:54.342 INFO  PID 1427140 (mdl-unix-produc) exited
15:46:54.625 INFO  all observed processes have exited
16:04:01.606 DEBUG libbpf: prog 'on_switch': -- BEGIN PROG LOAD LOG --
processed 459 insns (limit 1000000) max_states_per_insn 4 total_states 30 peak_states 30 mark_read 0
```

**Ce arată.** Logul leagă PID-ul din container de cel global (PID 1427140 aici e tgid 82788 pentru kernel) și arată slotul de statistici al fiecărui proces. Cu `-vv` se vede cât de mari sunt programele pentru verifier:

| program | instrucțiuni verificate | | program | instrucțiuni verificate |
|---|--:|---|---|--:|
| `on_sys_enter` | 87 | | `on_fork` | 5354 |
| `on_sys_exit` | 3858 | | `on_task_exit` | 2014 |
| `on_switch` | 459 | | `on_exec` | 1090 |
| `on_wakeup`, `on_wakeup_new` | 21 | | `dump_tasks` | 1066 |
| `on_migrate` | 24 | | `on_rq_complete` | 1168 |
| `on_fault_enter` / `on_fault_exit` | 18 / 132 | | `on_io_start` / `on_rq_issue` | 26 / 28 |
| `on_rss_stat` | 33 | | | |

Limita verifier-ului e de 1 000 000 de instrucțiuni, deci toate programele sunt departe de ea. Cele de pe calea fierbinte (`on_sys_enter`, `on_switch`) sunt mici; `on_sys_exit` e mare pentru că tot acolo se completează tabelul per syscall, I/O-ul și evenimentul de syscall lent.

### 4.3 Mai multe procese, arbore de procese, modul spawn

**Ce face.**

- **Mai multe PID-uri.** Filtrul nu mai e o constantă, ci o căutare în map-ul `targets` (tgid global → slot). Fiecare proces are slotul lui de statistici și linia lui `sample`.
- **Traducerea PID-urilor.** PID-urile din linia de comandă sunt cele din namespace-ul observer-ului, iar programele BPF văd ID-uri globale. Un program `iter/task`, rulat la cerere, parcurge task-urile și dă pentru fiecare ambele ID-uri, părintele și starea de pornire. Observer-ul merge astfel și într-un container.
- **`--tree`.** Când un proces observat face `fork`, copilul e înregistrat ca țintă înainte să ruleze și apare o linie `process_start`; descendenții existenți sunt adăugați la pornire.
- **`-- COMANDĂ` (modul spawn).** Observer-ul pornește el comanda și o înregistrează ca țintă încă din `fork`, deci o vede de la prima instrucțiune.

**Cum a fost măsurat.**

| Ce | Cum | Rezultat |
|---|---|---|
| două procese în același fișier | `./run.sh market-data-long unix both` | câte o linie `sample` pe proces la fiecare interval; `sendto` 3 000 001 la producer, `recvfrom` 3 000 002 la consumer |
| PID-uri într-un namespace propriu | toate rulările sunt făcute în container | PID-urile din JSON sunt cele din `ps`; logul arată tgid-ul global |
| modul spawn, număr cunoscut de apeluri | `observer -- dd if=/dev/zero of=/dev/null bs=1 count=N` | N = 1000 și 5000: `read` 1005 și 5005, `write` 1003 și 5003 (N plus apelurile de la pornire), `unmatched_exits` 0 |
| `--tree` | `observer -t -- bash -c 'sleep 1 & sleep 0.5; for i in 1 2; do sleep 0.7 & done; wait'` | 5 procese (`bash` și 4 × `sleep`), fiecare cu `process_start`, linii `sample` proprii și `process_exit` |

**Exemplu** (`results/market-data-long-unix-both.json`, al doilea interval, cu cheile din enunț și câteva dintre cele noi):

```json
{"timestamp":1797083213,"event":"sample","pid":1427140,"comm":"mdl-unix-produc",
 "interval_ms":1001,"syscall_count":1434568,"syscall_errors":0,"unmatched_exits":0,
 "start_failures":0,"syscall_duration_histogram":[1434385,177,6,0,0],"cpu_time_ms":1451.789,
 "cpu_percent":99.4,"context_switches":151}
{"timestamp":1797083213,"event":"sample","pid":1427141,"comm":"mdl-unix-consum",
 "interval_ms":1001,"syscall_count":1431646,"syscall_errors":0,"unmatched_exits":0,
 "start_failures":0,"syscall_duration_histogram":[1431343,299,4,0,0],"cpu_time_ms":1457.577,
 "cpu_percent":99.3,"context_switches":229}
```

**Ce arată.** Pe socket `unix`, producer-ul și consumer-ul fac practic același număr de syscall-uri pe secundă (1 434 568 și 1 431 646): fiecare `sendto` are un `recvfrom` pereche. Observate împreună, se vede și că merg în același ritm, amândouă la 99% CPU, deci niciunul nu îl așteaptă pe celălalt.

### 4.4 Ring buffer și ciclul de viață al thread-urilor

**Ce face.** Un map `BPF_MAP_TYPE_RINGBUF` de 1 MiB duce spre user space evenimente individuale, pe lângă contoarele citite la interval. Programele `tp_btf` pe `sched_process_fork`, `sched_process_exit` și `sched_process_exec` emit `thread_start`, `thread_exit` (cu `lifetime_ms`), `process_start`, `process_exec` și `process_exit`; tot prin ring buffer vin syscall-urile lente și alertele (secțiunea 6). Între eșantioane, bucla principală stă în `ring_buffer__poll()`. Un eveniment care nu mai încape se numără în `dropped_events`; contoarele agregate nu depind de ring buffer, deci rămân corecte.

**Cum a fost măsurat.** `testloads/threads 5 4 100` pornește 5 thread-uri pe secundă, fiecare trăiește 100 ms, timp de 4 secunde:

| Ce | Așteptat | Observat |
|---|--:|--:|
| evenimente `thread_start` | 20 | 20 |
| evenimente `thread_exit` | 20 + thread-ul principal | 21 |
| `thread_start` pe secundă | 5 | 5, 5, 5, 5 |
| `lifetime_ms` al thread-urilor scurte | ≈ 100 | 100,2 – 108,4 (media 102,8) |
| `dropped_events` | 0 | 0 |

**Exemplu.**

```json
{"timestamp":1797084231,"event":"thread_start","ktime_ns":78014349563637,"pid":1453924,
 "tid":1453925,"comm":"threads","cpu":0,"parent_tid":1453924}
{"timestamp":1797084231,"event":"thread_exit","ktime_ns":78014457896679,"pid":1453924,
 "tid":1453928,"comm":"threads","cpu":7,"lifetime_ms":108.24}
{"timestamp":1797084235,"event":"process_exit","ktime_ns":78018376545805,"pid":1453924,
 "tid":1453924,"comm":"threads","cpu":4}
```

**Ce arată.** Fiecare thread apare cu momentul pornirii, părintele și durata de viață. Durata depășește cu puțin cele 100 ms cerute: e timpul de creare a thread-ului și de trezire după `nanosleep`. `process_exit` e și semnalul după care observer-ul se oprește singur.

## 5. Metrici de scheduler

Acoperă cinci puncte din lista de bonus: timp și utilizare de CPU, comutări de context, migrări, întârziere runnable și timp off-CPU împărțit în runnable și blocat. Implementarea e în `observer/sched.bpf.h`; detaliile sunt în [FAZA1.md](docs/FAZA1.md).

### Ce face

Nu cere nicio opțiune: cheile apar în fiecare linie `sample` (lipsesc doar cu `--no-sched`). Toate sunt pe interval, cu excepția lui `cpu_time_ms`.

| Cheie | Ce e |
|---|---|
| `cpu_time_ms` | timp de CPU cumulativ al procesului (toate thread-urile), de la pornirea lui, nu de la atașare |
| `cpu_percent` | timp de CPU în interval / durata intervalului × 100; trece de 100 la mai multe thread-uri |
| `context_switches`, `voluntary_context_switches`, `involuntary_context_switches` | ieșiri de pe CPU: thread-ul a cedat (somn, lock, I/O) sau a fost preemptat |
| `cpu_migrations` | mutări ale unui thread pe alt CPU |
| `runnable_delay_ms`, `runnable_delay_histogram_us` | timp gata de rulare, dar fără CPU |
| `off_cpu_time_ms`, `off_cpu_histogram_us` | timp între ieșirea de pe CPU și revenire |
| `off_cpu_blocked_ms`, `off_cpu_runnable_ms` | off-CPU împărțit: așteptare după un eveniment sau o resursă, respectiv după un CPU |

Histogramele de latență folosesc limitele din `meta.latency_histogram_bounds_us`: `<1us`, `<10us`, `<100us`, `<1ms`, `<10ms`, `<100ms`, `<1s`, `>=1s`.

### Cum funcționează

- **Patru programe `tp_btf`:** `sched_switch`, `sched_wakeup`, `sched_wakeup_new`, `sched_migrate_task`. Ele nu rulează în contextul thread-ului despre care sunt, deci cheia e tid-ul task-ului primit ca argument, nu thread-ul curent.
- **Trei timestamp-uri pe thread** (`oncpu_ns`, `offcpu_ns`, `runnable_ns`). La ieșirea de pe CPU se creditează felia; comutarea e voluntară dacă thread-ul a cerut să doarmă și nu a fost preemptat (regula kernelului pentru `nvcsw` / `nivcsw`). La revenire se creditează perioada off-CPU, iar partea de după trezire (`sched_wakeup`) e partea runnable.
- **Intervalele în curs sunt adăugate de user space la fiecare eșantion.** Kernelul creditează o felie abia când se termină; fără corecție, un thread care se învârte 5 s fără să fie comutat ar arăta 0%, 0%, 0%, 0%, apoi 500%.
- **Starea de pornire vine din iteratorul de task-uri:** dacă thread-ul e pe CPU sau runnable și cât timp de CPU are deja (`se.sum_exec_runtime`).

### Cum a fost măsurat

`perf stat` nu funcționează în mediul de aici, așa că referința e contabilitatea proprie a kernelului: programele de test `testloads/spin` și `testloads/sleeper` citesc la final, pentru fiecare thread al lor, `/proc/thread-self/schedstat` și `/proc/thread-self/sched` și afișează totalul. Doar testul citește `/proc`, observer-ul nu. `scripts/validate-sched.py` rulează fiecare test sub observer de la prima instrucțiune și compară totalurile, forma așteptată pe intervale și identitatea `(timp CPU + off-CPU) / interval = numărul de thread-uri`.

Rezultatul de acum (observer / kernel), pe rulări de 4 secunde:

| test | timp CPU (ms) | voluntare | involuntare | migrări | runnable (ms) |
|---|--:|--:|--:|--:|--:|
| `spin`, 1 thread | 4010,95 / 4007,26 | 10 / 10 | 20 / 20 | 2 / 2 | 0,65 / 0,62 |
| `spin`, 2 thread-uri | 8009,76 / 8005,71 | 60 / 60 | 17 / 17 | 4 / 4 | 0,80 / 0,65 |
| `spin`, 2 thread-uri pe un CPU | 4019,51 / 4016,27 | 18 / 18 | 1344 / 1344 | 2 / 2 | 4006,55 / 4006,49 |
| `sleeper` 10 ms | 24,18 / 23,89 | 372 / 372 | 46 / 46 | 30 / 30 | 4,94 / 2,19 |
| `sleeper` 10 ms + 2 ms de lucru | 625,22 / 624,83 | 311 / 311 | 17 / 17 | 19 / 19 | 3,01 / 0,98 |

Toate cele 38 de verificări trec: cele 25 de mai sus, forma pe intervale (100% și 200% CPU la `spin`, ~1000 ms/s runnable pentru două thread-uri pe un CPU, ~90 de comutări voluntare pe secundă la `sleeper`) și identitatea timp CPU + off-CPU.

**Numărătorile sunt identice, iar timpul de CPU diferă cu cel mult 4 ms pe rulare. Singura diferență de fond e explicată: `runnable_delay` la `sleeper`.** Acolo observer-ul raportează cu 2–3 ms mai mult decât kernelul, adică ~7 µs la fiecare trezire. Diferența nu e a observer-ului. Un script `bpftrace` separat, pe aceleași tracepoint-uri, arată că la 349 din 366 de treziri kernelul adaugă exact 0 la `run_delay`, deși între `sched_wakeup` și intrarea pe CPU trec 2–16 µs: când trezirea face CPU-ul să replanifice imediat (un CPU liber), kernelul refolosește ceasul citit la trezire și nu mai vede intervalul. Observer-ul măsoară timpul real dintre cele două evenimente. De aceea validarea acceptă, la `runnable_delay` și la timpul de CPU, o diferență de cel mult 0,1 ms pentru fiecare trezire sau preempțiune; unde thread-urile chiar stau la coadă (două pe un CPU), cele două cifre coincid (4006,55 față de 4006,49 ms).

### Exemplu

Două thread-uri `spin` fixate pe același CPU (`observer -- taskset -c 9 testloads/spin 2 3`), al doilea eșantion, doar cheile de scheduler:

```json
{"event":"sample","comm":"spin","interval_ms":1002,"syscall_count":0,"cpu_time_ms":2008.297,
 "cpu_percent":100.0,"context_switches":337,"voluntary_context_switches":0,
 "involuntary_context_switches":337,"cpu_migrations":0,"runnable_delay_ms":1001.787,
 "runnable_delay_histogram_us":[0,2,0,0,335,0,0,0],"off_cpu_time_ms":2003.555,
 "off_cpu_blocked_ms":1001.768,"off_cpu_runnable_ms":1001.787,
 "off_cpu_histogram_us":[0,2,0,0,335,0,0,0]}
```

Cele două thread-uri își împart un CPU (100% în total). Fiecare e preemptat la ~3 ms (337 de comutări involuntare pe secundă, toate așteptările în bucket-ul `<10ms`) și stă jumătate din timp runnable. Cele ~1000 ms „blocate” sunt ale thread-ului principal, care așteaptă în `pthread_join`.

`sleeper 10` (doarme 10 ms în buclă):

```json
{"event":"sample","comm":"sleeper","interval_ms":999,"syscall_count":92,"cpu_time_ms":13.766,
 "cpu_percent":0.4,"context_switches":92,"voluntary_context_switches":92,
 "involuntary_context_switches":0,"cpu_migrations":4,"runnable_delay_ms":0.69,
 "runnable_delay_histogram_us":[0,65,27,0,0,0,0,0],"off_cpu_time_ms":994.835,
 "off_cpu_blocked_ms":994.145,"off_cpu_runnable_ms":0.69,
 "off_cpu_histogram_us":[0,0,0,0,0,92,0,0]}
```

Un `nanosleep` = un syscall `>=10ms` = o comutare voluntară = o perioadă off-CPU în bucket-ul `<100ms`. După fiecare trezire, thread-ul așteaptă un CPU câteva microsecunde.

### Ce arată pe workload-uri

Din `scripts/summarize.py results`, medii pe secundă de timp observat (`cpu_time_ms` e totalul la ieșire):

| workload | IPC | rol | `cpu_time_ms` | CPU % | voluntare/s | involuntare/s | migrări/s | runnable ms/s | blocat ms/s |
| --- | --- | --- | --: | --: | --: | --: | --: | --: | --: |
| `cpu-intensive` | `net` | consumer | 6122 | 87.4 | 2 | 2 | 0.0 | 0.0 | 4 |
| `cpu-intensive` | `net` | producer | 5568 | 79.5 | 2 | 1 | 0.0 | 0.0 | 77 |
| `cpu-intensive` | `shm` | consumer | 51546 | 99.1 | 0 | 1 | 0.0 | 0.0 | 0 |
| `cpu-intensive` | `shm` | producer | 46490 | 98.9 | 0 | 4 | 0.0 | 0.1 | 1 |
| `cpu-intensive` | `unix` | consumer | 5626 | 51.1 | 1 | 2 | 0.0 | 0.0 | 445 |
| `cpu-intensive` | `unix` | producer | 4863 | 81.0 | 2 | 4 | 0.3 | 0.0 | 93 |
| `io-intensive` | `net` | consumer | 160 | 15.8 | 19994 | 4 | 11.0 | 34.5 | 454 |
| `io-intensive` | `net` | producer | 17 | 1.6 | 16 | 116 | 4.0 | 0.8 | 543 |
| `io-intensive` | `shm` | consumer | 205 | 20.4 | 19995 | 0 | 89.9 | 40.8 | 610 |
| `io-intensive` | `shm` | producer | 40 | 1.9 | 4942 | 0 | 14.4 | 10.6 | 594 |
| `io-intensive` | `unix` | consumer | 170 | 16.9 | 19995 | 12 | 5.0 | 34.7 | 497 |
| `io-intensive` | `unix` | producer | 21 | 1.0 | 31 | 0 | 2.0 | 0.2 | 659 |
| `market-data-long` | `net` | consumer | 1443 | 72.0 | 57 | 4 | 0.0 | 0.1 | 17 |
| `market-data-long` | `net` | producer | 1713 | 57.0 | 70 | 70 | 2.7 | 0.3 | 185 |
| `market-data-long` | `shm` | consumer | 853 | 84.9 | 1572 | 1 | 3.0 | 2.9 | 62 |
| `market-data-long` | `shm` | producer | 914 | 45.6 | 675 | 17 | 4.0 | 4.0 | 274 |
| `market-data-long` | `unix` | consumer | 2006 | 66.7 | 51 | 3 | 0.3 | 0.2 | 11 |
| `market-data-long` | `unix` | producer | 2225 | 74.1 | 73 | 84 | 5.0 | 1.6 | 191 |

- **`cpu-intensive` cu `shm` stă pe CPU tot timpul (99%), fără syscall-uri și fără comutări voluntare.** E așteptare activă: consumer-ul verifică în buclă dacă a apărut o valoare nouă. Văzut doar prin syscall-uri, procesul ar părea inactiv.
- **`cpu-intensive` cu `unix`: consumer-ul e 51% pe CPU și 445 ms/s blocat.** Stă într-un singur `readv` cât calculează producer-ul, apoi calculează el. Cu ~14 syscall-uri pe secundă, aproape jumătate din timp e petrecut într-unul singur.
- **`market-data-long` cu `shm` are de peste 10 ori mai multe comutări voluntare decât socket-urile** (1577 față de 152 și 114 la consumer, pe toată rularea), deși face mai puține syscall-uri. Când buffer-ul e gol sau plin, un proces doarme în `futex` și e trezit de celălalt. Perioadele sunt scurte: 1554 din cele 1579 de perioade off-CPU ale consumer-ului durează sub 100 µs.
- **Consumer-ul `io-intensive` face ~20 000 de comutări voluntare pe secundă, câte două pe mesaj** (una în `write`, una în `fsync`), stă 450–610 ms/s blocat și folosește doar 16–20% dintr-un CPU.
- **`runnable_delay` e mic peste tot** (sub 5 ms/s; 35–41 ms/s la consumer-ul `io-intensive`, adică ~2 µs pentru fiecare din cele 20 000 de treziri). Mașina are CPU-uri libere, deci nimeni nu așteaptă după procesor. Scenariile din secțiunea 9 arată cazul opus.
- **Timpul blocat al producer-ilor cu socket include `accept`-ul de ~0,5 s** de dinaintea conectării consumer-ului (secțiunea 2).

## 6. Statistici de syscall, alerte, stive

Acoperă patru puncte din lista de bonus: defalcarea per syscall, cele mai lente N syscall-uri din fiecare interval, alertele de latență cu dovezi și stivele user-space. Implementarea e în `observer/syscall.bpf.h`, `syscalls.c` și `events.c`; detaliile sunt în [FAZA2.md](docs/FAZA2.md).

### 6.1 Defalcare per syscall

**Ce face.** Fiecare linie `sample` are un tabel `syscalls[]` cu `name`, `nr`, `count`, `errors`, `total_us`, `avg_us` și `max_us` pe interval, sortat după timpul total. `--per-syscall K` alege câte rânduri (implicit 8; 0 oprește și numărarea din kernel).

**Cum funcționează.** Un map `PERCPU_HASH` cu cheia `{slot, număr de syscall}` ține contoare cumulative; user space face diferența față de eșantionul anterior. Maximul nu se poate obține prin scădere, așa că are două sloturi, alternate de un contor de epocă pe care user space îl incrementează la fiecare eșantion. **Numele vin din arhitectura kernelului, nu din `uname -m`:** tabelul număr → nume e generat la build din header-ele arhitecturii citite din BTF (`syscall_names.awk`). Aici contează: userland-ul e x86_64, kernelul e arm64, iar `clock_nanosleep` (115 pe arm64) apărea inițial ca `getgroups` (115 pe x86_64).

**Cum a fost măsurat.**

| Ce | Cum | Rezultat |
|---|---|---|
| numere și nume corecte | `observer --per-syscall 512 -- dd if=/dev/zero of=/dev/null bs=1 count=3000` | `read` 3005 și `write` 3003 (3000 plus apelurile de la pornire), cu numele corecte pe arm64 |
| suma pe syscall-uri = `syscall_count` | aceeași rulare, `--per-syscall 512` | 28 de rânduri, suma 6176 = `syscall_count` 6176 |
| aceleași numărători ca `bpftrace` | `scripts/compare-tools.py` (secțiunea 8.2) | identice pe fiecare syscall |

**Exemplu** (`results/io-intensive-unix-consumer.json`):

```json
{"event":"sample","pid":1425145,"comm":"io-unix-consume","interval_ms":1001,"syscall_count":30208,
  "syscall_errors":4,
 "syscalls":[{"name":"fsync","nr":82,"count":10001,"errors":0,"total_us":374555.7,"avg_us":37.45,
   "max_us":918.7},
             {"name":"write","nr":64,"count":10066,"errors":0,"total_us":245241.2,"avg_us":24.36,
               "max_us":1472.1},
             {"name":"recvfrom","nr":207,"count":10001,"errors":0,"total_us":8394.9,"avg_us":0.84,
               "max_us":937.3},
             {"name":"openat","nr":56,"count":10,"errors":0,"total_us":1533.2,"avg_us":153.32,
               "max_us":1196.6},
             {"name":"execve","nr":221,"count":2,"errors":0,"total_us":653.8,"avg_us":326.9,
               "max_us":541.7}],
 "slowest_syscalls":[{"name":"write","tid":1425145,"ret":50,"duration_us":1472.1,"blocked_us":1463.9,
   "runnable_us":0.3,"switches":1},
                     {"name":"openat","tid":1425145,"ret":19,"duration_us":1196.6,"blocked_us":1166.8,
                       "runnable_us":3.9,"switches":1}]}
```

**Ce arată.** Fiecare mesaj costă un `recvfrom` (0,84 µs), un `write` (24 µs) și un `fsync` (37 µs): 98% din timpul petrecut în syscall-uri e scriere în fișier, iar transportul prin socket e neglijabil. Pe această defalcare se sprijină toată secțiunea 3: fără ea, `syscall_count` spune doar că sunt 30 208 apeluri, nu și care.

### 6.2 Cele mai lente N syscall-uri

**Ce face.** `slowest_syscalls[]` conține cele mai lente `--top N` syscall-uri din interval (implicit 5) cu durata de cel puțin `--slow-us` (implicit 1000 µs): nume, thread, valoarea întoarsă, durata și dovezile de planificare de mai jos.

**Cum funcționează.** La `sys_exit`, un syscall peste prag trimite un eveniment în ring buffer; user space păstrează pentru fiecare proces cele mai lente N din intervalul curent. Dacă se pierd evenimente (`dropped_events`), pragul se dublează automat și apare un avertisment în log; contoarele agregate nu depind de ring buffer.

**Cum a fost măsurat.** `testloads/sleeper 50 2` (doarme 50 ms în buclă): lista are 5 × `clock_nanosleep`, între 50,9 și 52,4 ms. Ridicarea pragului a fost verificată în Faza 2 cu `--slow-us 1` pe șase `dd bs=1` și observer-ul oprit 8 s cu `SIGSTOP`, ca ring buffer-ul să se umple: `WARN events lost: slow syscall threshold raised to 2 us`. La toate rulările din `results/`, `dropped_events` e 0.

**Exemplu și ce arată.** Producer-ul `io-intensive` `unix` (`results/io-intensive-unix-producer.json`):

```json
"slowest_syscalls":[{"name":"accept","tid":1425635,"ret":19,"duration_us":534470.2,
  "blocked_us":534436.4,"runnable_us":8.8,"switches":1},
                    {"name":"sendto","tid":1425635,"ret":32,"duration_us":26425.3,"blocked_us":26415.1,
                      "runnable_us":2.2,"switches":1},
                    {"name":"sendto","tid":1425635,"ret":32,"duration_us":20720.4,"blocked_us":20685.7,
                      "runnable_us":26.4,"switches":1}]
```

Media unui `sendto` e 79 µs, dar lista arată de unde vine: 47 de apeluri blocate între 10 și 26 ms fiecare, cât buffer-ul socket-ului e plin. O medie sau o histogramă pe decade nu arată asta.

### 6.3 Dovezi de planificare și alerte de latență

**Ce face.** Fiecare syscall lent vine cu trei cifre: `blocked_us` (cât a dormit thread-ul în syscall așteptând un eveniment sau o resursă), `runnable_us` (cât a așteptat un CPU după ce a fost trezit) și `switches` (de câte ori a ieșit de pe CPU). Restul până la `duration_us` e timp de lucru în kernel. Cu `--alert-us US`, fiecare syscall de cel puțin US µs produce pe loc o linie `latency_alert` în ieșire și un avertisment lizibil în log.

**Cum funcționează.** Programele de scheduler din secțiunea 5 completează trei câmpuri din starea thread-ului cât timp un syscall e în curs; `sys_enter` le pune pe zero, iar `sys_exit` le copiază în eveniment.

**Cum a fost măsurat.**

| Ce | Cum | Rezultat |
|---|---|---|
| syscall blocat | `sleeper 10` singur pe un CPU | `clock_nanosleep` ≈ 10 050 µs blocat, 2–3 µs runnable |
| syscall întârziat de CPU | `nice -n 19 taskset -c 8 sleeper 10`, cu `spin 2` pe același CPU | `clock_nanosleep` 19 925 µs = 10 053 blocat + 9870 runnable |
| alertă pe disc | consumer-ul `io-intensive` `unix` de pe disc, `--alert-us 3000` | 7 alerte la 10 001 `fsync`, toate `fsync` între 3,0 și 4,1 ms; media unui `fsync` e 0,29 ms |

Primele două rânduri sunt din Faza 2; al treilea e refăcut acum.

**Exemplu.**

```text
16:03:47.699 WARN  PID 1453867 TID 1453867 (io-unix-consume): fsync took 4.139 ms (blocked 4.127 ms, runnable 0.003 ms, 2 switches)
16:03:48.425 WARN  PID 1453867 TID 1453867 (io-unix-consume): fsync took 3.218 ms (blocked 0.136 ms, runnable 3.072 ms, 2 switches)
```

```json
{"timestamp":1797084227,"event":"latency_alert","ktime_ns":78010943799094,"pid":1453867,
 "tid":1453867,"comm":"io-unix-consume","cpu":0,"syscall":"fsync","nr":82,"ret":0,
 "duration_us":4139.3,"blocked_us":4127.3,"runnable_us":2.5,"switches":2}
{"timestamp":1797084228,"event":"latency_alert","ktime_ns":78011671010428,"pid":1453867,
 "tid":1453867,"comm":"io-unix-consume","cpu":0,"syscall":"fsync","nr":82,"ret":0,
 "duration_us":3218.1,"blocked_us":135.9,"runnable_us":3072.0,"switches":2}
```

**Ce arată.** Dovezile separă cele două feluri de încetinire, care altfel arată la fel (un syscall lung). Primul `fsync` din exemplu a stat blocat 4,13 ms din 4,14: a așteptat discul. Al doilea a fost blocat doar 0,14 ms și a stat 3,07 ms runnable: discul a răspuns repede, dar thread-ul a așteptat un procesor. În scenariul `slow-consumer` (secțiunea 9.1), aceeași listă arată un `sendto` de 85 ms blocat integral la producer: exact partea din perioada de 100 ms în care consumer-ul e oprit de cgroup.

### 6.4 Stive user-space

**Ce face.** Cu `--stacks`, syscall-urile lente și alertele au și stiva user-space: o listă de `{"build_id", "offset"}` (sau `{"ip"}` când kernelul nu poate citi build ID-ul). `scripts/symbolize.py` o transformă în nume de funcții și linii de cod.

**Cum funcționează.** `bpf_get_stack()` cu `BPF_F_USER_STACK | BPF_F_USER_BUILD_ID` scrie cadrele direct în zona rezervată din ring buffer. Kernelul dă pentru fiecare cadru build ID-ul fișierului ELF și offset-ul în fișier, deci observer-ul nu citește `/proc/PID/maps`. `symbolize.py` caută fișierele după build ID și cheamă `addr2line`.

**Cum a fost măsurat.** Scenariul `disk-spike` (secțiunea 9.3) cu `--stacks --alert-us 50000`, pe binarele arm64 native ale `scenarios/`:

```text
latency_alert pid 1455252 tid 1455252 fsync 88.174 ms (blocked 88.112 ms, runnable 0.006 ms)
  #0 fsync at ??:?  (sc-unix-consumer+0x14f4c)
  #1 main at ??:?  (sc-unix-consumer+0xb50)
  #2 __libc_start_call_main at libc-start.o:?  (sc-unix-consumer+0x1128)
  #3 __libc_start_main_impl at ??:?  (sc-unix-consumer+0x14cc)
  #4 _start at ??:?  (sc-unix-consumer+0xe30)
latency_alert pid 1455251 tid 1455251 sendto 3648.462 ms (blocked 3648.456 ms, runnable 0.002 ms)
  #0 send at ??:?  (sc-unix-producer+0x14b2c)
  #1 main at ??:?  (sc-unix-producer+0xa18)
  #2 __libc_start_call_main at libc-start.o:?  (sc-unix-producer+0xfa8)
  #3 __libc_start_main_impl at ??:?  (sc-unix-producer+0x134c)
  #4 _start at ??:?  (sc-unix-producer+0xcb0)
```

**Ce arată.** Stiva spune *de unde* din program a fost făcut apelul lent: alerta de 88 ms e `fsync`-ul din bucla de procesare a consumer-ului, iar în același timp producer-ul stă 3,6 s într-un `send`. Cele două stive arată cine așteaptă după cine. Fișierul și linia lipsesc (`??:?`) pentru că binarele native au fost compilate fără informații de depanare; numele funcțiilor vin din tabela de simboluri. Pentru binarele x86_64 rulate prin Rosetta stiva are un singur cadru, `{"ip": "0x..."}`: kernelul vede codul arm64 generat de traducător, nu cadre x86.

## 7. Memorie și I/O

Acoperă patru puncte din lista de bonus: page faults, RSS, activitatea de I/O pe fișier, socket sau pipe și latența block I/O. Implementarea e în `observer/mem.bpf.h`, `io.bpf.h`, `io.c` și `fds.c`; detaliile sunt în [FAZA4.md](docs/FAZA4.md). Toate sunt mereu pornite; `--per-fd K` alege doar mărimea tabelului pe descriptor.

### 7.1 Page faults

**Ce face.** `page_faults`, `minor_page_faults`, `major_page_faults` și `page_fault_duration_histogram_us` pe interval.

**Cum funcționează.** `fentry` / `fexit` pe `handle_mm_fault`. La ieșire, programul numără ca funcția `mm_account_fault` din kernel: o încercare terminată cu `VM_FAULT_RETRY` sau cu eroare nu se numără; fault-ul e major dacă rezultatul are `VM_FAULT_MAJOR` sau dacă e o reluare. Cele două programe se atașează separat de restul: pe un kernel pe care funcția nu poate fi urmărită, observer-ul pornește fără aceste chei și spune asta în log și în `meta`.

### 7.2 RSS

**Ce face.** `rss_bytes` și defalcarea `rss_anon_bytes`, `rss_file_bytes`, `rss_shmem_bytes`, în momentul eșantionului.

**Cum funcționează.** Tracepoint-ul `kmem/rss_stat` dă noua valoare a unui contor la fiecare schimbare. Valoarea de pornire nu poate veni de acolo (un proces care nu mai alocă nu mai produce evenimente), așa că se citește din `mm->rss_stat[]` în iteratorul de task-uri, la `fork` și la `exec`. E o valoare instantanee, deci are map-ul ei, nu stă între contoare.

### 7.3 Bytes și operații

**Ce face.** `read_bytes`, `write_bytes`, `read_operations`, `write_operations`, `io_errors` și `io_duration_histogram_us`, pentru toate syscall-urile de citire și scriere (`read`, `pread64`, `readv`, `recvfrom`, `recvmsg`, ... și perechile lor de scriere).

**Cum funcționează.** La `sys_exit`, valoarea întoarsă de un syscall de I/O reușit e numărul de bytes. Care syscall-uri sunt de I/O se spune programului printr-un map completat de user space **după nume**, din tabelul generat la build; programul BPF nu conține niciun număr de syscall, deci merge la fel pe arm64 și pe x86_64.

### 7.4 I/O pe descriptor

**Ce face.** Tabelul `io[]` din fiecare `sample`: cei `--per-fd K` descriptori cu cei mai mulți bytes din interval, cu `fd`, `type` (`file`, `socket`, `pipe`, `char`, ...), `ino`, `name`, bytes și operații.

**Cum funcționează.** `sys_enter` reține primul argument (descriptorul); la ieșire, programul ajunge la fișier prin tabela de descriptori a procesului și ia din inode numărul și tipul, iar ca nume ultima componentă a căii sau protocolul socket-ului. Cheia e `{slot, fd, inode}`, deci un descriptor închis și refolosit pentru alt fișier începe un rând nou.

### 7.5 Latența block I/O

**Ce face.** `block_io_requests` și `block_io_latency_histogram_us` pe proces și, la fiecare interval, câte o linie `block_device` pentru fiecare disc cu cereri terminate.

**Cum funcționează.** Trei programe `tp_btf`: `block_io_start` (cererea își primește proprietarul, în contextul task-ului care a trimis-o), `block_rq_issue` (cererea pleacă spre driver) și `block_rq_complete` (latența = issue → complete).

### Cum a fost măsurat

`scripts/validate-mem-io.py` rulează sub observer două programe cu comportament cunoscut și `dd`, apoi compară cu ce raportează programele despre ele însele (`getrusage`, `/proc/self/status`, numărul de bytes pe care știu că l-au scris):

- `testloads/pf-touch` atinge un număr dat de pagini anonime, de pagini dintr-un fișier scos din page cache (fault-uri majore) și de pagini partajate;
- `testloads/io-lab` scrie și citește cantități cunoscute printr-un fișier, un pipe și un `socketpair` și face 7 citiri care eșuează.

Toate cele 27 de verificări trec. Cele mai importante:

| test | metrică | observer | așteptat |
|---|---|--:|--:|
| `pf-touch`: 25 600 de pagini anonime, 2000 de fișier, 5000 partajate | `minor_page_faults` | 31 039 | 30 999 (`getrusage`) |
| | `major_page_faults` | 2000 | 2000 |
| | suma histogramei de durată | 33 039 | 33 039 |
| | `rss_anon_bytes` | 105 807 872 | 105 738 240 |
| | `rss_shmem_bytes` | 20 480 000 | 20 480 000 |
| `io-lab`: 1000 × 4096 pe fișier, 500 × 64 pe pipe și socket | `write_bytes` | 4 160 147 | 4 160 147 |
| | `read_bytes` | 4 160 643 | 4 160 000 |
| | `io_errors` | 7 | 7 |
| | `block_io_requests` (100 de `fsync`) | 104 | ≥ 100 |
| | `io[]`: fișierul `io-lab.tmp`, bytes scriși / citiți | 4 096 000 / 4 096 000 | 4 096 000 / 4 096 000 |
| | `io[]`: pipe, bytes citiți | 32 000 | 32 000 |
| | `io[]`: socket `UNIX-STREAM`, bytes scriși / citiți | 32 000 / 32 000 | 32 000 / 32 000 |
| `dd bs=4k count=1000` spre `/dev/null` | `write_bytes` | 4 096 100 | 4 096 000 |

Micile diferențe în plus (40 de fault-uri, 643 de bytes citiți, 100 de bytes scriși) sunt încărcarea programului și mesajele lui de la final, pe care testul nu le numără, dar observer-ul le vede.

### Exemplu

Consumer-ul `io-intensive` `unix`, rulat de pe discul mașinii virtuale (`results/disk/io-intensive-unix-consumer.json`, cu restul cheilor scoase):

```json
{"event":"sample","pid":1453704,"comm":"io-unix-consume","interval_ms":1000,"read_bytes":113376,
 "write_bytes":269363,"read_operations":3543,"write_operations":3566,"io_errors":0,
 "io_duration_histogram_us":[3034,4072,3,0,0,0,0,0],"block_io_requests":3544,
 "block_io_latency_histogram_us":[0,0,3541,3,0,0,0,0],
 "io":[{"fd":17,"type":"file","ino":618094,"name":"updates.log","read_bytes":0,"read_operations":0,
   "write_bytes":175105,"write_operations":3542},
       {"fd":16,"type":"socket","ino":563318420,"name":"UNIX-STREAM","read_bytes":113344,
         "read_operations":3542,"write_bytes":0,"write_operations":0},
       {"fd":1,"type":"char","ino":61,"name":"null","read_bytes":0,"read_operations":0,
         "write_bytes":94208,"write_operations":23}]}
```

Linia `block_device` din același interval:

```json
{"timestamp":1797084219,"event":"block_device","dev":"254:0","requests":17680,"bytes":59166720,
 "latency_histogram_us":[0,0,15016,2664,0,0,0,0]}
```

În intervalul acesta consumer-ul a primit 3542 de mesaje de pe socket-ul `UNIX-STREAM`, a scris 3542 de linii în `updates.log` și a trimis 3544 de cereri de disc, aproape toate terminate în 10–100 µs. Pe disc s-au terminat în același timp 17 680 de cereri.

### Ce arată pe workload-uri

Totaluri pe rulare, din `scripts/summarize.py results` (RSS: cel mai mare eșantion):

| workload | IPC | rol | fault-uri minore | majore | RSS KiB | shmem KiB | bytes citiți | citiri | bytes scriși | scrieri | erori | cereri de disc |
| --- | --- | --- | --: | --: | --: | --: | --: | --: | --: | --: | --: | --: |
| `cpu-intensive` | `net` | consumer | 324 | 0 | 3072 | 0 | 43107 | 10010 | 35 | 1 | 0 | 1 |
| `cpu-intensive` | `net` | producer | 315 | 0 | 3008 | 0 | 3107 | 9 | 40071 | 10001 | 0 | 0 |
| `cpu-intensive` | `shm` | consumer | 232 | 0 | 4664 | 196 | 3107 | 9 | 35 | 1 | 0 | 1 |
| `cpu-intensive` | `shm` | producer | 369 | 0 | 3024 | 196 | 3107 | 9 | 35 | 1 | 0 | 0 |
| `cpu-intensive` | `unix` | consumer | 419 | 0 | 3200 | 0 | 43107 | 19 | 35 | 1 | 0 | 1 |
| `cpu-intensive` | `unix` | producer | 420 | 0 | 3216 | 0 | 3107 | 9 | 40071 | 11 | 0 | 0 |
| `io-intensive` | `net` | consumer | 347 | 0 | 3204 | 0 | 273107 | 10011 | 769560 | 10066 | 0 | 2 |
| `io-intensive` | `net` | producer | 336 | 1 | 3152 | 0 | 99548 | 34 | 538926 | 10066 | 0 | 1 |
| `io-intensive` | `shm` | consumer | 349 | 0 | 3148 | 0 | 3107 | 9 | 751932 | 10066 | 0 | 2 |
| `io-intensive` | `shm` | producer | 346 | 0 | 3180 | 4 | 99548 | 34 | 268894 | 66 | 0 | 1 |
| `io-intensive` | `unix` | consumer | 344 | 0 | 3132 | 0 | 323107 | 10010 | 757049 | 10066 | 0 | 2 |
| `io-intensive` | `unix` | producer | 338 | 1 | 3160 | 0 | 99548 | 34 | 588930 | 10066 | 0 | 1 |
| `market-data-long` | `net` | consumer | 339 | 0 | 3168 | 0 | 81003134 | 3000011 | 88888920 | 21702 | 0 | 1 |
| `market-data-long` | `net` | producer | 333 | 0 | 3152 | 0 | 25479118 | 6230 | 169888983 | 3021703 | 0 | 0 |
| `market-data-long` | `shm` | consumer | 345 | 0 | 3128 | 0 | 3107 | 9 | 88888920 | 21702 | 0 | 1 |
| `market-data-long` | `shm` | producer | 347 | 0 | 3180 | 4 | 25479118 | 6230 | 88888920 | 21702 | 0 | 0 |
| `market-data-long` | `unix` | consumer | 233 | 0 | 4728 | 0 | 96003139 | 3000011 | 88888920 | 21702 | 0 | 1 |
| `market-data-long` | `unix` | producer | 334 | 0 | 3156 | 0 | 25479118 | 6230 | 184888988 | 3021703 | 0 | 0 |

- **La `shm`, transferul nu apare deloc ca I/O.** Consumer-ul are 3107 bytes citiți, toți de la încărcarea programului. Ce scrie sunt doar afișările: 21 702 blocuri de 4096 de bytes spre `/dev/null`.
- **La socket-uri, bytes = mesaje × mărimea structurii:** 96 003 139 la `unix` (32 de bytes pe mesaj) și 81 003 134 la `net` (27 de bytes, structură împachetată). `io[]` arată că vin de pe un singur socket, `UNIX-STREAM`, respectiv `TCP`.
- **Zona partajată se vede în RSS când e destul de mare:** 196 KiB de `shmem` la `cpu-intensive` (50 000 de valori de 4 bytes). La `market-data-long` e o singură pagină: apare ca 4 KiB la producer și deloc la consumer (limita de RSS din secțiunea 10).
- **Page faults apar doar la pornire:** 230–420 de fault-uri minore pe proces și cel mult unul major, de la încărcarea programului și a bibliotecilor. Niciun workload nu alocă memorie în timpul lucrului; RSS rămâne la 3–5 MB.
- **`fsync` e explicat de disc.** Rulat de pe disc (`results/disk/`), consumer-ul are 10 005 cereri de disc la 10 001 `fsync`, din care 9997 terminate în 10–100 µs. Un `fsync` durează totuși 288 µs în medie: discul primește de ~5 ori mai multe cereri decât trimite procesul (linia `block_device`), cel mai probabil scrierile jurnalului sistemului de fișiere, făcute de thread-uri ale kernelului, iar `fsync` le așteaptă și pe acelea.
- **În `results/`, `io-intensive` are 1–2 cereri de disc,** pentru că directorul de lucru nu trece prin stratul de block (secțiunea 2).

## 8. Grafice, comparație cu alte unelte, overhead

Acoperă trei puncte din lista de bonus. Detaliile sunt în [FAZA3.md](docs/FAZA3.md).

### 8.1 Grafice

**Ce face.** `scripts/plot.py [results] [-o plots] [--keys cheie1,cheie2,...]` citește fișierele `<workload>-<ipc>-<rol>.json` și scrie PNG-uri:

| Fișier | Ce arată |
|---|---|
| `histogram-<workload>.png` | histograma duratelor de syscall: un panou pe rol, o linie pe IPC, axă logaritmică |
| `histogram-share.png` | aceeași histogramă ca procente, toate workload-urile una sub alta |
| `timeseries-<workload>.png` | metrici în timp: un rând pe cheie, o coloană pe rol, o linie pe IPC |
| `syscalls-<workload>.png` | cele mai frecvente syscall-uri pentru fiecare IPC și rol |
| `compare-ipc.png` | medii pe secundă pentru fiecare IPC: syscall-uri, CPU, comutări de context, timp blocat |
| `scenario-*.png`, `timeseries-scenario-burst.png` | scenariile din secțiunea 9 |
| `overhead.png` | încetinirea pe nivel de observare (secțiunea 8.3) |

Orice cheie numerică din `sample` poate fi o serie de timp (`--keys`). Scriptul folosește doar liniile `sample`, ignoră cheile necunoscute și sare peste fișierele fără activitate, deci merge și pe fișiere din scheme mai vechi. Același IPC are aceeași culoare în toate graficele.

**Cum a fost măsurat.** `scripts/plot.py results` pe cele 40 de fișiere din `results/` scrie 20 PNG-uri, fără erori. Cele puse în raport au fost deschise și verificate: etichete lizibile, fără suprapuneri, valori care se potrivesc cu tabelele.

**Exemplu și ce arată.**

![Comparația între IPC-uri](plots/compare-ipc.png)

Valorile sunt medii pe secundă de timp observat, deci nu se compară direct cu totalurile din secțiunea 3: la `market-data-long`, `shm` face de ~2,7 ori mai puține syscall-uri în total, dar termină și de peste două ori mai repede, deci rata lui e apropiată de a socket-urilor. Se văd bine trei lucruri: comutările de context ale `shm` (1,6K/s față de ~55/s la consumer), `io-intensive` identic la cele trei IPC-uri (30K syscall-uri și 20K comutări pe secundă, pentru că domină scrierea pe disc) și consumer-ul `cpu-intensive` `unix`, blocat 445 ms/s.

![Histograma market-data-long](plots/histogram-market-data-long.png)

Pe axa logaritmică se vede coada pe care procentele o ascund: câteva sute de apeluri de 10–100 µs și câteva zeci peste 100 µs, din 3 milioane.

### 8.2 Comparație cu alte unelte

**Ce face.** `scripts/compare-tools.py WORKLOAD IPC` (sau `-- COMANDĂ`) rulează același program, cu aceeași cantitate fixă de lucru, singur și sub fiecare unealtă, și compară numărul de apeluri pe syscall și durata programului.

| Unealtă | Cum e folosită |
|---|---|
| observer | `observer --per-syscall 512 --top 0 -- CMD`, suma pe eșantioane |
| `strace` | `strace -f -c -o OUT CMD` |
| `perf` | `perf trace -s -o OUT -- CMD` |
| `bpftrace` | `count()` pe `raw_syscalls:sys_enter`, filtrat după `comm`; numerele devin nume cu tabelul generat la build |

**Cum a fost măsurat.** Trei rulări pe program. În containerul de aici, `strace` nu vede niciun syscall (procesele sunt traduse de Rosetta), iar `perf` nu are binar pentru kernelul de aici; scriptul le raportează ca atare și le scoate din tabele:

```text
- `strace`: not usable here (ran, but saw no syscalls)
- `perf`: not usable here (exit status 2: WARNING: perf not found for kernel 7.0.14)
```

Coloanele lor rămân de completat pe mașina virtuală a cursului, cu aceeași comandă. Parserii pentru ieșirile lor au fost verificați doar pe ieșiri de probă în formatul documentat.

**Rezultate** (observer față de `bpftrace`):

| program | syscall | observer | `bpftrace` |
|---|---|--:|--:|
| `dd if=/dev/zero of=/dev/null bs=1 count=100000` | `read` | 100 005 | 100 005 |
| | `write` | 100 003 | 100 003 |
| | total | 200 172 | 200 167 |
| consumer `market-data-long` `unix` | `recvfrom` | 3 000 002 | 3 000 002 |
| | `write` | 21 702 | 21 702 |
| | total | 3 021 840 | 3 021 835 |
| consumer `io-intensive` `unix` | `write` | 10 066 | 10 066 |
| | `fsync` | 10 001 | 10 001 |
| | `recvfrom` | 10 001 | 10 001 |
| | total | 30 208 | 30 203 |
| consumer `market-data-long` `shm` | `futex` | 1 024 986 | 1 230 624 |
| | `write` | 21 702 | 21 702 |
| | total | 1 046 827 | 1 252 460 |

Durata programului (mediana din 3 rulări, min–max între paranteze):

| program | singur | sub observer | sub `bpftrace` |
|---|--:|--:|--:|
| `dd bs=1 count=100000` | 0,043 s | 0,077 s (1,80×) | 0,081 s (1,88×) |
| consumer `market-data-long` `unix` | 1,646 s (1,62–1,79) | 2,155 s (1,31×) | 2,103 s (1,28×) |
| consumer `market-data-long` `shm` | 0,987 s (0,83–1,08) | 1,007 s (1,02×) | 1,025 s (1,04×) |
| consumer `io-intensive` `unix` | 0,633 s (0,62–0,67) | 0,669 s (1,06×) | 0,650 s (1,03×) |

**Ce arată.**

- **Pe programele deterministe, numărătorile sunt identice pe fiecare syscall.** Diferența constantă de câteva apeluri la total vine din ce numără fiecare unealtă: observer-ul urmărește procesul din `fork`, deci vede și ce face copilul înainte de `exec`; filtrul după `comm` din `bpftrace` îl prinde abia după; `bpftrace` numără la intrare, deci vede și `exit_group`, care nu se mai întoarce.
- **La `shm`, numărul de `futex` diferă între rulări, nu între unelte** (secțiunea 3.2); `write`, care nu depinde de sincronizare, e identic.
- **Observer-ul și `bpftrace` costă cam la fel,** pentru că ambele pun programe BPF pe aceleași tracepoint-uri `raw_syscalls`. Diferența așteptată față de `strace` e de mecanism: `strace` folosește `ptrace`, care oprește procesul de două ori la fiecare syscall, pe când celelalte numără în kernel, fără comutare de context.

### 8.3 Overhead-ul observer-ului

**Ce face.** Două măsurători independente:

- **`--self-stats`**: la fiecare interval, o linie `observer_stats` cu numărul de rulări și timpul fiecărui program BPF (contabilitatea kernelului, `bpf_enable_stats(BPF_STATS_RUN_TIME)`) și cu timpul de CPU al procesului observer (`getrusage`).
- **`scripts/overhead.py`**: cât durează workload-ul cu și fără observer. Workload-urile fac o cantitate fixă de lucru, deci costul se vede în durată. Fiecare e rulat de 5 ori la fiecare nivel, cu nivelurile intercalate, ca o derivă a mașinii să le afecteze la fel:

| Nivel | Ce rulează |
|---|---|
| `none` | fără observer |
| `idle` | observer cu setările implicite, atașat la **alt** proces: ce plătește un proces neobservat |
| `syscall` | doar contoarele din TODO 1–6 (`--no-sched --per-syscall 0 --top 0`) |
| `sched` | plus programele de scheduler |
| `per-syscall` | plus tabelul per syscall |
| `default` | setările implicite (plus evenimentele de syscall lent) |
| `stress` | eveniment cu stivă pentru fiecare syscall de cel puțin 1 µs (`--slow-us 1 --stacks`) |

Observer-ul pornește el producer-ul și consumer-ul (modul spawn cu `--tree`). Se iau timpul de la pornirea consumer-ului până la ieșirea lui (wall) și timpul de CPU al celor două procese împreună.

**Exemplu** (`observer --self-stats -i 500 -- testloads/sleeper 10 2`, prescurtat):

```json
{"timestamp":1797084239,"event":"observer_stats","interval_ms":498,"programs":[
  {"name":"on_switch","run_cnt":2383,"run_time_ms":0.219,"avg_ns":92.0},
  {"name":"on_wakeup","run_cnt":1192,"run_time_ms":0.357,"avg_ns":299.9},
  {"name":"on_sys_enter","run_cnt":6906,"run_time_ms":0.24,"avg_ns":34.8},
  {"name":"on_sys_exit","run_cnt":6895,"run_time_ms":1.451,"avg_ns":210.4},
  ...],
 "bpf_time_ms":3.187,"bpf_cpu_percent":0.64,"observer_cpu_ms":1.347,"observer_cpu_percent":0.27}
```

Numărătorile sunt pe tot sistemul: un program pus pe un tracepoint comun rulează pentru fiecare proces și iese devreme dacă procesul nu e observat.

**Rezultate** (`results/overhead/overhead.json`, mediană ± abatere din 5 rulări):

![Încetinirea pe nivel](plots/overhead.png)

**`market-data-long` `unix`** (6,05 milioane de syscall-uri observate, producer + consumer):

| nivel | wall s | încetinire | cpu s | cpu în plus | ns în plus / syscall |
|---|--:|--:|--:|--:|--:|
| none | 1,734 ± 0,072 | – | 3,171 ± 0,023 | – | – |
| idle | 1,977 ± 0,069 | +14,0% | 3,847 ± 0,064 | +21,3% | (112) |
| syscall | 2,291 ± 0,114 | +32,1% | 4,220 ± 0,116 | +33,1% | 173 |
| sched | 2,214 ± 0,108 | +27,7% | 4,266 ± 0,073 | +34,5% | 181 |
| per-syscall | 2,293 ± 0,074 | +32,2% | 4,275 ± 0,065 | +34,8% | 182 |
| default | 2,179 ± 0,080 | +25,7% | 4,246 ± 0,031 | +33,9% | 178 |
| stress | 2,363 ± 0,083 | +36,2% | 4,333 ± 0,078 | +36,6% | 192 |

**`market-data-long` `shm`** (între 1,24 și 2,03 milioane de syscall-uri, în funcție de rulare):

| nivel | wall s | încetinire | cpu s | cpu în plus |
|---|--:|--:|--:|--:|
| none | 1,171 ± 0,208 | – | 1,565 ± 0,069 | – |
| idle | 1,219 ± 0,085 | +4,1% | 1,732 ± 0,052 | +10,7% |
| syscall | 0,937 ± 0,074 | −20,0% | 1,580 ± 0,067 | +1,0% |
| sched | 1,266 ± 0,077 | +8,2% | 1,792 ± 0,033 | +14,5% |
| per-syscall | 0,990 ± 0,088 | −15,4% | 1,727 ± 0,054 | +10,4% |
| default | 1,174 ± 0,174 | +0,3% | 1,719 ± 0,081 | +9,8% |
| stress | 1,309 ± 0,107 | +11,8% | 1,863 ± 0,038 | +19,0% |

**`io-intensive` `unix`** (41 006 syscall-uri, cu `write` și `fsync` la fiecare mesaj):

| nivel | wall s | încetinire | cpu s | cpu în plus |
|---|--:|--:|--:|--:|
| none | 0,625 ± 0,015 | – | 0,169 ± 0,009 | – |
| idle | 0,644 ± 0,007 | +3,1% | 0,190 ± 0,008 | +12,4% |
| syscall | 0,642 ± 0,016 | +2,7% | 0,196 ± 0,007 | +16,0% |
| sched | 0,659 ± 0,060 | +5,5% | 0,197 ± 0,011 | +16,6% |
| per-syscall | 0,663 ± 0,022 | +6,1% | 0,206 ± 0,007 | +21,9% |
| default | 0,673 ± 0,019 | +7,7% | 0,193 ± 0,006 | +14,2% |
| stress | 0,827 ± 0,065 | +32,3% | 0,351 ± 0,009 | +107,7% |

La niciun nivel nu s-au pierdut evenimente (`dropped_events` 0). Costul pe program BPF, din rularea cu `--self-stats` (ns pe rulare; în paranteză, numărul de rulări):

| program | `market-data-long` `unix` | `market-data-long` `shm` | `io-intensive` `unix` |
|---|--:|--:|--:|
| `on_sys_enter` | 33 (6,56 M) | 33 (1,58 M) | 27 (389 K) |
| `on_sys_exit` | 80 (6,56 M) | 46 (1,58 M) | 53 (389 K) |
| `on_switch` | 65 (39 K) | 41 (380 K) | 54 (127 K) |
| `on_wakeup` | 137 (20 K) | 32 (201 K) | 88 (74 K) |
| `on_fault_enter` / `on_fault_exit` | 31 / 25 | 27 / 25 | 39 / 31 |
| `on_rss_stat` | 28 | 24 | 37 |
| `on_rq_issue` / `on_rq_complete` | 332 / 730 | – | 541 / 694 |
| total în programe BPF | 750 ms | 149 ms | 48 ms |
| CPU al procesului observer | 49 ms | 49 ms | 52 ms |

**Ce arată.**

- **Costul e pe syscall: ~175–190 ns (intrare + ieșire).** Pentru un workload care face 3 milioane de syscall-uri de sub o microsecundă, asta înseamnă +26–36% timp de rulare și +33–37% CPU. E cazul cel mai defavorabil dintre workload-urile temei.
- **Cea mai mare parte a costului nu e codul observer-ului, ci activarea tracepoint-urilor `raw_syscalls`.** Nivelul `idle` (observer atașat la *alt* proces) costă deja +21% CPU, adică ~112 ns pe syscall: cu un tracepoint de syscall activ, fiecare syscall din sistem trece prin calea de trasare, iar programul BPF rulează și iese la prima căutare ratată. Observarea propriu-zisă adaugă ~60–70 ns. Consecință: **observer-ul încetinește toate procesele din sistem care fac multe syscall-uri, nu doar ținta.**
- **Cele două măsurători se potrivesc.** Programele BPF iau 33 ns la intrare și 80 ns la ieșire, adică 113 ns din cei ~178 ns măsurați pe syscall din timpul de CPU al workload-ului; în total, 750 ms în programe BPF față de ~1075 ms de CPU în plus. Restul e calea de trasare a kernelului.
- **Nivelurile nu se disting între ele.** Diferențele dintre `syscall`, `sched`, `per-syscall` și `default` (173–182 ns) sunt sub abaterea dintre rulări. Programele de scheduler rulează la comutări, nu la syscall-uri: 39 000 de rulări de 65 ns față de 6,5 milioane de syscall-uri. Nivelul `syscall` nu mai e doar TODO 1–6: contabilitatea de I/O (bytes, descriptor) e mereu pornită și se vede în `on_sys_exit`, care costă 80 ns pe `recvfrom` / `sendto` și 46 ns pe `futex`, care nu e I/O.
- **La `shm`, efectul asupra duratei e sub zgomot.** Fără observer, durata variază deja cu ±0,21 s de la o rulare la alta, iar nivelurile ies și mai rapide, și mai lente decât `none`: durata depinde de potrivirea de ritm dintre cele două procese (numărul de `futex` variază între 1,24 și 2,03 milioane), care se schimbă mai mult decât o poate schimba observer-ul. Cifra utilă e CPU-ul: +10–15%.
- **La `io-intensive`, observer-ul aproape nu se simte:** +8% durată și +14% CPU cu setările implicite, adică ~24 ms la 41 000 de syscall-uri. Durata e dată de stocare, nu de CPU.
- **`stress` arată ce costă evenimentele.** La `io-intensive`, unde fiecare `write` și `fsync` trece de 1 µs, CPU-ul se dublează (+108%, ~4,4 µs pe syscall: rezervare în ring buffer, traducerea PID-urilor, `bpf_get_stack`). La `market-data-long` `unix` efectul e mic, pentru că majoritatea apelurilor durează sub 1 µs. De aceea pragul implicit pentru evenimente e 1 ms.
- **Procesul observer consumă ~50 ms de CPU pe rulare,** aproape tot la pornire (încărcarea și verificarea programelor). Un eșantion (citirea map-urilor și scrierea liniei JSON) costă sub 1 ms.
- **Programele de memorie și de disc sunt ieftine pentru că rulează rar:** 25–40 ns la un page fault sau la o schimbare de RSS; 330–730 ns la o cerere de disc, dar sunt câteva sute pe rulare.

## 9. Scenarii și metrici de aplicație

Acoperă două puncte din lista de bonus: scenarii noi (rafale, consumer lent, încărcare de CPU, mai mulți consumatori) și metrici de aplicație corelate cu cele de kernel. Detaliile sunt în [FAZA5.md](docs/FAZA5.md).

### 9.1 Scenarii

**Ce face.** `scripts/scenario.sh <scenariu> [ipc] [rol]` pregătește o perturbare, rulează workload-ul prin `run.sh` și scrie `results/scenario-<scenariu>-<ipc>-<rol>.json`. Workload-urile din enunț nu sunt modificate: perturbarea vine din afară, iar scenariile care au nevoie de alt ritm folosesc `scenarios/`, o copie configurabilă a `market-data` (parametri `SC_*` din mediu: număr de mesaje, rafale și pauze, întârziere pe mesaj, log cu `fsync`, mai mulți consumatori).

| Scenariu | Workload | Ce se întâmplă |
|---|---|---|
| `baseline` | `market-data-long` | nimic în plus; termen de comparație |
| `cpu-load` | `market-data-long` | `stress-ng --cpu` pe toate CPU-urile, pe toată durata |
| `slow-consumer` | `market-data-long` | consumer-ul e pus într-un cgroup v2 cu `cpu.max` = 20% dintr-un CPU |
| `burst` | `scenarios` | producer-ul trimite 50 000 de mesaje, apoi face o pauză de 250 ms; eșantionare la 100 ms |
| `multi-consumer` | `scenarios` | 3 consumatori |
| `cpu-spike` | `scenarios`, ~80 000 de mesaje/s | `stress-ng --cpu` cu de două ori mai mulți workeri decât CPU-uri, doar 4 s, la mijlocul rulării; cu `--app` |
| `disk-spike` | `scenarios`, ~460 de mesaje/s, consumer cu log și `fsync` pe fiecare mesaj | `stress-ng --hdd 4` pe același disc, 4 s la mijlocul rulării; cu `--app` |

**Cum a fost măsurat.** Fiecare scenariu a fost rulat o dată pentru `unix` și o dată pentru `shm`, cu producer-ul și consumer-ul în același fișier. Cifrele de mai jos sunt totaluri pe viața fiecărui proces, din aceste fișiere.

**Încărcare de CPU și consumer lent** (`market-data-long`, 3 milioane de mesaje):

| scenariu | IPC | proces | durată | timp CPU | comutări involuntare | runnable | blocat |
|---|---|---|--:|--:|--:|--:|--:|
| `baseline` | `unix` | producer | 2,74 s | 2,20 s | 194 | 3 ms | 0,56 s |
| | | consumer | 2,22 s | 2,19 s | 26 | 5 ms | 0,57 s |
| `cpu-load` | `unix` | producer | 11,99 s | 3,62 s | 346 822 | 4,32 s | 4,08 s |
| | | consumer | 11,44 s | 3,42 s | 3321 | 4,25 s | 4,35 s |
| `slow-consumer` | `unix` | producer | 13,99 s | 2,71 s | 423 | 6 ms | 11,31 s |
| | | consumer | 13,48 s | 2,71 s | 141 | 10,73 s | 0,58 s |
| `baseline` | `shm` | producer | 1,39 s | 0,84 s | 531 | 9 ms | 0,57 s |
| | | consumer | 0,87 s | 0,82 s | 0 | 6 ms | 0,59 s |
| `cpu-load` | `shm` | producer | 5,21 s | 2,02 s | 648 637 | 2,13 s | 1,12 s |
| | | consumer | 4,67 s | 1,93 s | 118 413 | 1,41 s | 1,93 s |
| `slow-consumer` | `shm` | producer | 5,95 s | 1,09 s | 170 | 8 ms | 4,89 s |
| | | consumer | 5,44 s | 1,10 s | 57 | 4,31 s | 0,59 s |

Timpul blocat include la fiecare proces ~0,55 s de la pornire (consumer-ul pornește oprit, producer-ul îl așteaptă).

![Scenariile de încărcare](plots/scenario-load.png)

- **Sub `stress-ng`, rularea durează de ~5 ori mai mult** (2,2 → 11,4 s la `unix`, 0,9 → 4,7 s la `shm`), deși procesele fac exact aceleași syscall-uri. Timpul pierdut apare ca întârziere runnable (de la 5 ms la 4,3 s) și ca preempțiuni: producer-ul `unix` are 346 822 de comutări involuntare, față de 194.
- **Cu `cpu.max` la 20%, consumer-ul folosește exact 20% dintr-un CPU** (2,71 s din 13,48 s). Kernelul îi ia procesorul cât e încă runnable, deci restul timpului apare la el ca întârziere runnable (10,7 s), aproape fără comutări involuntare în plus.
- **Producer-ul nu e limitat, dar merge în ritmul consumer-ului:** stă blocat 11,3 s din 14. Lista `slowest_syscalls` arată unde: `sendto` de 85 ms, blocat integral (`unix`), respectiv `futex` de 86 ms (`shm`). E partea din perioada de 100 ms a cgroup-ului în care consumer-ul e oprit.
- **Cele două cauze de încetinire se deosebesc din metrici:** la lipsă de CPU, ambele procese au întârziere runnable; la un consumer limitat, unul e runnable și celălalt blocat.

**Rafale** (2 milioane de mesaje în 40 de rafale):

![Rafale, eșantionate la 100 ms](plots/timeseries-scenario-burst.png)

- La 100 ms, rafalele apar ca dinți în `syscall_count` și `cpu_percent`; între ele, ambele procese sunt blocate integral. Cele mai lente syscall-uri sunt pauza însăși (`clock_nanosleep` de 255 ms la producer) și așteptarea ei (`recvfrom`, respectiv `futex`, de 255 ms la consumer).
- **`unix`:** 2 000 000 de `sendto` și 2 000 001 `recvfrom`, dar aproape nicio comutare de context: 61 de comutări voluntare la producer și 104 la consumer în toată rularea, adică 2–3 pe rafală.
- **`shm`:** aceleași mesaje costă doar ~520 000 de `futex` de fiecare parte, dar 3790 de comutări voluntare la producer și 6711 la consumer (~95 și ~170 pe rafală): sincronizarea prin mutex și condiție adoarme și trezește des procesele.

**Mai mulți consumatori** (3 milioane de mesaje, 3 consumatori):

![Trei consumatori](plots/scenario-multi-consumer.png)

- **`unix`:** producer-ul împarte mesajele pe rând, deci fiecare consumer face exact 1 000 001 `recvfrom`. Fiecare e mai rapid decât treimea lui de flux, așa că își golește socket-ul și adoarme: ~235 000 de comutări voluntare pe consumer, față de 1285 la consumer-ul singur din `baseline`. Producer-ul e acum gâtuirea: 3,63 s de CPU din 4,16 s, pe când fiecare consumer are 1,23 s.
- **`shm`:** cei trei iau din același buffer circular și fac un număr inegal de `futex` (507 771, 504 786 și 414 198), fără nicio regulă de împărțire în cod. Fiecare trezire e un `pthread_cond_broadcast`, deci se trezesc toți: 32 000–35 000 de comutări voluntare pe consumer în 1,4 s.

### 9.2 Metrici de aplicație

**Ce face.** Kernelul nu poate ști unde începe și unde se termină un mesaj într-o zonă de memorie partajată sau într-un flux de bytes. Aplicația o spune prin trei funcții goale, pe care observer-ul pune uprobes când primește `--app BINAR` (numele sunt cele din `observer/README.md`):

```c
void work_publish(uint64_t id);                     /* producer: mesajul id există */
void work_start(uint64_t id, uint64_t publish_ns);  /* consumer: începe mesajul id */
void work_finish(uint64_t id);                      /* consumer: l-a terminat */
```

| Cheie | Ce înseamnă |
|---|---|
| `messages_published`, `messages_started`, `messages_finished` | apeluri ale celor trei marcaje în interval |
| `message_latency_avg_us`, `message_latency_histogram_us` | de la marca de timp pusă de producer în mesaj până la `work_start` |
| `processing_time_avg_us`, `processing_time_histogram_us` | de la `work_start` la `work_finish`, pe același thread |
| `queue_depth` | cu câte mesaje e în urmă consumer-ul față de ultimul publicat, în momentul eșantionului |

**Cum funcționează.** `publish_ns` e `CLOCK_MONOTONIC`, același ceas cu `bpf_ktime_get_ns()`, deci latența se calculează fără sincronizare de ceasuri. `queue_depth` vine din ID-uri (ultimul publicat minus ultimul început), ținute într-un map separat, ca valori instantanee. Un uprobe scrie un breakpoint al kernelului peste o instrucțiune a binarului; într-un binar de altă arhitectură, rulat prin emulare, asta strică programul. Observer-ul compară arhitectura din antetul ELF cu a kernelului și refuză un astfel de binar.

**Cum a fost măsurat.** `scripts/validate-app.py` rulează `scenarios` sub observer de la prima instrucțiune, cu parametri care fac răspunsul cunoscut dinainte. În containerul de aici s-au folosit copii arm64 native ale binarelor (`/var/tmp/sc-native`), pentru că cele făcute de Bazel sunt x86_64.

Toate cele 28 de verificări trec:

| test | metrică | observer | așteptat |
|---|---|--:|--:|
| `unix`, 200 000 de mesaje | publicate / începute / terminate / latențe | 200 000 fiecare | 200 000 |
| `shm`, 200 000 de mesaje | publicate / începute / terminate / latențe | 200 000 fiecare | 200 000 |
| `unix`, 200 000 de mesaje, marcaj la fiecare al 10-lea | publicate / începute / terminate | 20 000 fiecare | 20 000 |
| `shm`, 3000 de mesaje, `SC_DELAY_US=1000` | `processing_time_avg_us` | 1197,6 | 1000 – 1500 |
| | timpi de procesare între 1 și 10 ms | 3000 | 2940 – 3000 |
| | `queue_depth`, mediana eșantioanelor | 101 | 95 – 101 |
| | latența mesajului / timpul de procesare | 101,7 | 98 – 104 |
| `unix`, 300 000 de mesaje, 3 consumatori | `messages_started` pe consumer | 100 000 / 100 000 / 100 000 | 100 000 |

Testul cu `SC_DELAY_US=1000` pe `shm` leagă trei mărimi între ele: buffer-ul are 100 de locuri, deci coada stă la 101 (100 în buffer, unul în mâna producer-ului), iar un mesaj așteaptă procesarea celor 101 dinaintea lui, deci latența e de ~101 ori timpul de procesare.

Costul unui marcaj, măsurat în Faza 5 pe un binar nativ: 0,8 ns fără sondă și 178 ns cu sondă, din care 22–49 ns programul BPF, restul excepția de breakpoint.

**Exemplu** (`results/scenario-cpu-spike-unix-both.json`, consumer-ul într-un interval liniștit și într-unul sub încărcare, cu restul cheilor scoase):

```json
{"event":"sample","comm":"sc-unix-consume","interval_ms":250,"cpu_percent":9.2,
 "runnable_delay_ms":0.562,"messages_started":19507,"messages_finished":19507,
 "message_latency_avg_us":39.3,"message_latency_histogram_us":[0,0,19248,259,0,0,0,0],
 "processing_time_avg_us":0.2,"processing_time_histogram_us":[19412,93,2,0,0,0,0,0],
 "queue_depth":19}
{"event":"sample","comm":"sc-unix-consume","interval_ms":250,"cpu_percent":11.6,
 "runnable_delay_ms":96.877,"messages_started":14278,"messages_finished":14278,
 "message_latency_avg_us":1056.4,"message_latency_histogram_us":[0,1,976,10807,2214,280,0,0],
 "processing_time_avg_us":0.3,"processing_time_histogram_us":[14213,56,8,1,0,0,0,0],
 "queue_depth":36}
```

**Ce arată.** În intervalul liniștit, consumer-ul primește 19 507 de mesaje, aproape toate în 10–100 µs (media 39,3 µs). Sub încărcare primește 14 278, latența medie ajunge la 1056 µs, iar timpul de procesare rămâne 0,2–0,3 µs: mesajele nu sunt procesate mai încet, ci așteaptă mai mult până când consumer-ul primește un procesor (`runnable_delay_ms` trece de la 0,562 la 97 ms dintr-un interval de 250 ms).

### 9.3 Corelarea cu metricile de kernel

**Ce face.** Scenariile `cpu-spike` și `disk-spike` rulează workload-ul într-un ritm constant și îl perturbă doar 4 secunde la mijloc, deci aceeași rulare conține perioada liniștită, perturbarea și revenirea. `scripts/plot.py` desenează pentru fiecare un grafic cu panouri pe aceeași axă de timp: sus ce vede aplicația (latența mesajului), dedesubt ce vede kernelul în aceleași intervale. Lângă fiecare panou apare coeficientul de corelație (Pearson) cu latența mesajului, calculat eșantion cu eșantion.

**Vârf de încărcare de CPU** (1 milion de mesaje, eșantioane de 250 ms; „sub încărcare” = intervalele în care consumer-ul are peste 20 ms de întârziere runnable):

![Vârf de CPU](plots/scenario-cpu-spike.png)

| IPC | perioadă | mesaje/s | latență medie | timp de procesare | runnable consumer |
|---|---|--:|--:|--:|--:|
| `unix` | liniștită | 74 800 | 55 µs | 0,3 µs | 6 ms/s |
| `unix` | sub încărcare | 62 300 | 623 µs | 0,3 µs | 332 ms/s |
| `shm` | liniștită | 78 200 | 127 µs | 0,3 µs | 5 ms/s |
| `shm` | sub încărcare | 73 700 | 583 µs | 0,3 µs | 411 ms/s |

- **Latența mesajului crește de 5–11 ori exact în intervalele în care crește întârzierea runnable a consumer-ului;** corelația dintre cele două e 0,98 la `unix` și 0,86 la `shm`.
- **Timpul de procesare nu se schimbă,** deci cauza nu e în codul consumer-ului: mesajele așteaptă un procesor, nu sunt lucrate mai încet.
- La `shm`, media perioadei liniștite e trasă în sus de primul interval: producer-ul pornește cu o jumătate de secundă înaintea consumer-ului și umple buffer-ul, iar acele mesaje au deja vârsta așteptării.

**Vârf de încărcare pe disc** (7000 de mesaje, log pe discul mașinii virtuale):

![Vârf de disc](plots/scenario-disk-spike.png)

| perioadă (`unix`) | mesaje / 250 ms | latența mesajului | timp de procesare ≈ `fsync` | `queue_depth` | cereri de disc |
|---|--:|--:|--:|--:|---|
| liniștită | ~115 | 0,7–1,0 ms | 0,3–0,5 ms | 0–4 | aproape toate între 10 și 100 µs |
| cu `stress-ng --hdd` | 1–8 | crește până la 2,4 s | 40–175 ms | până la 279 | între 1 și 100 ms |
| revenire | 85–230 | scade în ~1,5 s | 0,6–2,9 ms | scade la 0 | ca la început |

- **În perioadele liniștite, timpul de procesare e durata `fsync`** (0,3–0,5 ms), iar fiecare mesaj produce o cerere de disc care se termină în sub 100 µs.
- **Cât scrie `stress-ng` pe același disc, `fsync` durează 40–180 ms,** cererile de disc ale consumer-ului trec în bucket-urile de 1–100 ms, iar consumer-ul procesează 1–8 mesaje într-un sfert de secundă în loc de ~115.
- **Coada se umple până la limita mecanismului de IPC:** 279 de mesaje la `unix` (buffer-ul socket-ului) și 101 la `shm` (buffer-ul circular). De acolo producer-ul e blocat (un `sendto` de 2,1 s la `unix`), iar latența mesajului crește liniar cu vârsta cozii: până la 2,4 s la `unix` și 4,0 s la `shm`.
- **Consumer-ul are sub 1% CPU și e blocat ~990 ms/s,** iar întârzierea runnable rămâne la câțiva ms/s. Cauza e deci discul, nu procesorul, și se vede din metrici, fără a citi codul aplicației. Corelația latenței mesajului cu durata `fsync` e 0,91 (`unix`) și 0,93 (`shm`), iar cu latența cererilor de disc 0,86 și 0,92.

## 10. Limite cunoscute

**Mediul de măsurare**

- **Toate cifrele vin din containerul descris în secțiunea 2** (x86_64 prin Rosetta, pe un kernel arm64), nu de pe mașina virtuală a cursului. `scripts/validate.sh` reface acolo verificările dintr-o singură comandă, iar `scripts/run-all.sh` reface rezultatele.
- **`strace` și `perf` nu funcționează aici,** deci comparația din secțiunea 8.2 are cifre doar pentru `bpftrace`.
- **Sondele de aplicație (`--app`) și stivele (`--stacks`) au fost verificate doar pe binare arm64 native,** compilate separat. Pe binarele x86_64 traduse, un uprobe strică programul (observer-ul refuză astfel de binare), iar stiva are un singur cadru.
- **Cererile de disc apar doar pentru fișiere de pe discul mașinii virtuale.** În `results/`, `io-intensive` are `block_io_requests` aproape zero, pentru că directorul de lucru e partajat cu gazda; cifrele de disc sunt în `results/disk/`.
- **Fiecare `exec` apare de două ori** (`process_exec`, două `execve`), tot din cauza traducerii.

**Rulările**

- **Timpul în care procesul observat așteaptă oprit apare ca timp blocat** în primul lui eșantion (~50 ms; ~550 ms pentru consumer la rolul `both`), iar în linia `meta` procesele apar cu numele `bash`, cel de dinainte de `exec`. Liniile `sample` au numele corect.
- **Rulările sunt scurte:** `market-data-long` și `io-intensive` țin 1–3 s, deci au 1–3 eșantioane la intervalul implicit de o secundă. Totalurile sunt exacte; pentru serii de timp utile se rulează cu `OBSERVER_ARGS="-i 100"`.
- **Fiecare combinație a fost rulată o singură dată** (în afară de overhead, cu 5 rulări). La `shm`, numărul de `futex` diferă de la o rulare la alta.
- **Ultimul eșantion al unui proces acoperă doar o parte din interval,** așa că mediile „pe secundă” din tabele ies puțin mai mici decât în timpul lucrului efectiv.

**Observer-ul**

- **Maximum 256 de procese pe rulare.** Sloturile de statistici nu se refolosesc.
- **Observer-ul încetinește toate procesele din sistem care fac multe syscall-uri,** nu doar ținta: tracepoint-urile `raw_syscalls` sunt globale (secțiunea 8.3).
- **Histogramele conțin doar perioadele încheiate.** Un somn de 5 s apare în `off_cpu_time_ms` la fiecare eșantion, dar în `off_cpu_histogram_us` o singură dată, la final.
- **Un syscall care se încheie chiar în timpul citirii tabelului per syscall poate fi numărat în intervalul următor.** Pe toată rularea, suma din `syscalls[]` e egală cu `syscall_count`.
- **Pragul de syscall lent ridicat automat (la pierderi de evenimente) nu mai coboară** în timpul rulării.
- **Stivele urmăresc lanțul de frame pointers** și arată doar partea din user space.
- **RSS e aproximativ:** kernelul ține contoarele ca o valoare comună plus diferențe pe CPU, iar observer-ul vede doar valoarea comună. La 100 MB eroarea e sub 1%; o mapare de o pagină poate să nu apară deloc.
- **`read_bytes` / `write_bytes` sunt la nivel de syscall,** deci includ socket-uri, pipe-uri și `/dev/null`. `sendfile`, `splice`, `io_uring` și accesul prin `mmap` nu sunt numărate.
- **Un proces primește doar cererile de disc trimise de el.** Scrierile amânate și jurnalul sistemului de fișiere sunt trimise de thread-uri ale kernelului și apar doar în linia `block_device`.
- **`queue_depth` e aproximativ** (cele două poziții nu se citesc în același moment) și cere ID-uri crescătoare și producer-ul observat.
- **Prezența sondelor `--app` încetinește workload-ul `scenarios` și când marcajele nu sunt apelate;** cauza nu e stabilită ([FAZA5.md](docs/FAZA5.md), „Limite cunoscute”).

Limitele de detaliu ale fiecărei funcționalități sunt în secțiunea „Limite cunoscute” din `docs/FAZA0.md`–`docs/FAZA5.md`.

## 11. Cum se reproduce

```console
sudo apt install -y build-essential clang llvm libbpf-dev bpftool      # enunț
sudo apt install -y python3-matplotlib bpftrace stress-ng clang-format  # grafice, comparație, scenarii
bazel build //...

scripts/validate.sh                    # verificare cap-coadă; nu atinge results/
scripts/run-all.sh                     # cele 24 de fișiere de bază
./run.sh market-data-long unix both
./run.sh cpu-intensive shm both
for ipc in unix shm; do
    for s in baseline cpu-load slow-consumer burst multi-consumer cpu-spike disk-spike; do
        scripts/scenario.sh $s $ipc
    done
done
sudo scripts/overhead.py               # results/overhead/overhead.json
scripts/summarize.py results           # tabelele
scripts/plot.py results                # plots/*.png
sudo scripts/compare-tools.py market-data-long unix
```

În containerul de aici, `cpu-spike` și `disk-spike` au fost rulate cu `WORKLOAD_BIN=/var/tmp/sc-native` (binare arm64 native ale `scenarios/`; comanda de compilare e în [FAZA5.md](docs/FAZA5.md)), iar fișierele din `results/disk/` au fost făcute de mână, dintr-o copie a workload-ului pe discul mașinii virtuale:

```console
mkdir -p /var/tmp/io-disk/unix-sock && cp io-intensive/updates__10k.txt /var/tmp/io-disk/
cd /var/tmp/io-disk/unix-sock
$BIN/io-intensive/io-unix-producer >/dev/null &
sudo $BIN/observer/observer -o results/disk/io-intensive-unix-consumer.json -- $BIN/io-intensive/io-unix-consumer
```

Pe o mașină pe care directorul de lucru e pe un disc obișnuit și binarele sunt native, niciunul dintre aceste ocolișuri nu e necesar.

| Document | Ce conține |
|---|---|
| [TODO1-6.md](docs/TODO1-6.md) | partea obligatorie: TODO 1–6 și filtrarea în namespace de PID |
| [ARHITECTURA.md](docs/ARHITECTURA.md) | arhitectura: build, programe BPF, map-uri, module, `run.sh` |
| [FAZA0.md](docs/FAZA0.md) – [FAZA6.md](docs/FAZA6.md) | fiecare fază a bonusului: implementare, verificări, abateri de la plan, limite |
| [PLAN.md](docs/PLAN.md), [PROGRES.md](docs/PROGRES.md) | planul bonusului și stadiul lui |

## 12. Cum am lucrat

### 12.1 Firul lucrului

Am pornit de la partea obligatorie: TODO 1–6, descrise în [TODO1-6.md](docs/TODO1-6.md). Abia după aceea ne-am uitat la bonus.

Lista de bonus e lungă, așa că am făcut întâi un plan ([PLAN.md](docs/PLAN.md)) și l-am împărțit în faze. Ordinea a ieșit din două întrebări: ce depinde de ce și cât costă fiecare punct.

1. **Fundația înaintea metricilor.** Aproape orice metrică nouă are nevoie de aceleași lucruri: mai multe procese, stare pe thread, un canal pentru evenimente individuale, opțiuni. Le-am făcut pe toate în Faza 0, ca fazele următoare să adauge doar contoare.
2. **Scheduler-ul înaintea syscall-urilor lente.** „De ce a durat mult acest syscall” are un răspuns doar dacă știi cât a stat thread-ul blocat și cât a așteptat un CPU. De aceea alertele cu dovezi (Faza 2) vin după metricile de scheduler (Faza 1).
3. **Scenariile la sfârșit.** Un scenariu nu e o funcționalitate, e o întrebare pusă observer-ului. Are rost abia când observer-ul poate răspunde: cu metrici de scheduler, de I/O și de aplicație.

Fiecare fază s-a încheiat cu un document (`docs/FAZA0.md`–`docs/FAZA6.md`) care spune ce s-a făcut, cum a fost verificat, unde ne-am abătut de la plan și ce limite au rămas. Raportul de față e rezumatul lor.

### 12.2 Regula care a ținut proiectul drept

**Nicio metrică nu intră în raport fără o referință independentă cu care să fie comparată.** Un contor care arată plauzibil nu e o dovadă că e corect.

Regula a devenit obligatorie din cauza mediului: `strace` și `perf` nu mergeau în containerul de lucru, deci nu aveam cu ce compara de-a gata. Am scris în schimb programe mici cu comportament cunoscut (`testloads/`): un număr știut de thread-uri, de pagini atinse, de bytes scriși. Unde se putea, programul de test citește la sfârșit ce a contabilizat kernelul despre el, iar un script compară cele două părți (`scripts/validate-*.py`).

De aici vin cele trei tabele de validare din secțiunile 5, 7 și 9. Tot de aici vine și lucrul cel mai util pe care l-am învățat despre scheduler: verificarea ne-a arătat o diferență de câteva microsecunde pe trezire între observer și kernel, iar căutând-o am aflat că kernelul nu numără acea așteptare (secțiunea 5).

### 12.3 Decizii și motivele lor

| Decizie | De ce |
|---|---|
| arhitectura kernelului se ia din BTF, nu din `uname -m` | în containerul de lucru cele două diferă; cu `uname`, `clock_nanosleep` apărea ca `getgroups` |
| contoare cumulative în kernel, diferența făcută în user space | programul BPF doar adună, fără resetări și fără curse; o metrică nouă înseamnă un câmp în plus |
| un slot de statistici pe proces, filtrare printr-un map | același cod pentru un proces, pentru mai multe și pentru un arbore |
| cheia stării pe thread e `tid`, nu thread-ul curent | evenimentele de scheduler nu rulează în contextul thread-ului despre care sunt |
| timpul în curs se adaugă la fiecare eșantion | altfel un thread care nu e comutat 5 secunde arată 0% de patru ori și apoi 500% |
| syscall-urile de I/O sunt alese după nume, din tabelul generat la build | numerele diferă între arhitecturi; în codul BPF nu există niciun număr de syscall |
| programele de page fault se atașează separat | dacă funcția nu poate fi urmărită pe un kernel, restul observer-ului tot pornește |
| `run.sh` pornește procesul observat oprit | altfel procesele scurte se terminau înainte de atașare |
| scenariile folosesc o copie configurabilă a workload-ului | enunțul interzice modificarea workload-urilor |

### 12.4 Ce nu a mers din prima

- **Defalcarea RSS pe CPU.** Am vrut să adunăm și părțile per-CPU ale contoarelor de memorie, dar kernelul de lucru nu exportă simbolurile necesare. Am renunțat și am scris limita în raport: RSS e aproximativ.
- **Uprobes pe binare traduse.** Programul observat murea cu `SIGSEGV` imediat ce puneam o sondă. Cauza: breakpoint-ul scris de kernel strică codul pe care îl traduce emulatorul. Observer-ul refuză acum astfel de binare, iar metricile de aplicație au fost verificate pe binare native.
- **Zero cereri de disc la `io-intensive`.** Programele de block I/O erau corecte, dar un workload care face 10 000 de `fsync` nu arăta nicio cerere de disc. Cauza era mediul: directorul de lucru e partajat cu gazda și nu trece prin stratul de block. De aici rulările separate din `results/disk/`.
- **O explicație greșită, prinsă la recitire.** Scrisesem că diferența dintre 27 și 32 de bytes pe mesaj vine din citiri parțiale. Uitându-ne în surse, structura e pur și simplu împachetată în varianta `net`.
- **O măsurătoare stricată de noi.** Am editat `run.sh` în timp ce rula o serie de măsurători; rularea în curs a eșuat și a trebuit refăcută.
- **Patru greșeli găsite de celălalt membru al echipei,** la o verificare făcută separat, pe altă mașină: `run.sh` raporta succes fără eșantioane, un tabel calcula greșit rata la alt interval decât o secundă, generatorul de date scria o linie goală în plus, iar un test depindea de mesajele lui `dd`. Toate patru erau reale și sunt corectate. Linia goală e motivul pentru care rulările `market-data-long` au 3 000 001 mesaje (secțiunea 2).

### 12.5 Cum am folosit un LLM

Am folosit asistenți LLM pe tot parcursul proiectului, nu doar pentru întrebări punctuale.

**Ce am folosit și la ce.**

- **Claude Code** (un asistent care rulează în terminal, cu acces la depozit și la mașină): cu el au fost făcute planul pe faze, implementarea observer-ului, programele de test, scripturile, măsurătorile și ciornele documentației, inclusiv ale acestui raport.
- **ChatGPT:** folosit de celălalt membru al echipei pentru verificarea independentă din secțiunea 12.4.

**Cum l-am condus.**

- **Câte o fază pe rând.** Fiecare sesiune pornea din `docs/PROGRES.md`, care spune ce e gata și ce urmează, și se încheia cu documentul fazei. Așa, o sesiune nouă nu depindea de memoria celei dinainte.
- **Reguli scrise, nu repetate.** Restricțiile temei (doar C + eBPF + libbpf, fără `/proc` pentru metrici, workload-urile neatinse) stau într-un fișier pe care asistentul îl citește la fiecare sesiune.
- **Validare cerută explicit.** Regula din secțiunea 12.2 e felul în care am ținut sub control un cod pe care nu l-am scris rând cu rând: fiecare metrică trebuia să treacă o comparație cu o referință pe care asistentul nu o putea potrivi din condei.

**Unde s-a greșit și ce am făcut cu asta.** Un asistent greșește pe un ton la fel de sigur ca atunci când are dreptate. Explicația cu citirile parțiale din secțiunea 12.4 a ajuns într-un document fără să fi fost verificată în surse, iar linia goală din generator și rata calculată greșit au stat în depozit până la verificarea independentă. De aceea nu ne-am oprit la „validările trec”:

- am cerut o a doua verificare, cu altă unealtă și pe altă mașină;
- unde o cifră nu se potrivea, s-a căutat cauza, nu o toleranță mai mare. Diferența de la trezire a fost acceptată în validare abia după ce a fost măsurată separat, cu `bpftrace`;
- limitele sunt scrise în raport (secțiunea 10), inclusiv faptul că cifrele vin dintr-un container și nu de pe mașina virtuală a cursului.

**Ce rămâne al nostru.** Ce am cerut, ce am acceptat, decizia de a verifica independent și răspunderea pentru ce e scris aici, oricine a tastat rândurile.
