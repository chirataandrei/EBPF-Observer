# Faza 6: închidere

Ce s-a făcut în Faza 6 din [PLAN.md](PLAN.md), împreună cu pasul P.2 rămas de la început: rezultatele finale, raportul, curățenia de cod și de documentație. Faza nu adaugă metrici. Schimbă însă felul în care `run.sh` pornește procesul observat și adaugă un script de verificare pentru o mașină nouă.

**Pasul 6.3 (rularea pe mașina virtuală a cursului) nu e făcut:** nu se poate face din containerul de lucru. Ce e de făcut acolo e la final.

Puncte din enunț acoperite:

| Punct | Unde |
|---|---|
| analiza obligatorie: cele trei întrebări din [README.md](../README.md) | [REPORT.pdf](../REPORT.pdf), secțiunea 3 |
| raportul pe funcționalități de bonus: ce face, cum a fost măsurată, exemplu, ce arată | [REPORT.pdf](../REPORT.pdf), secțiunile 4–9 |
| fișierele `results/*.json` ca livrabile | `results/`, refăcute cu schema finală |

## Pași și commit-uri

| Pas | Ce face | Commit |
|---|---|---|
| pregătire | `run.sh`: procesul observat pornește oprit; `RESULTS_DIR`; `scripts/run-all.sh` acoperă implicit și `market-data` | `observed processes start stopped in run.sh` |
| pregătire | `scripts/validate.sh`; `scripts/validate-sched.py` acceptă diferența de la trezire | `end-to-end validation script`, `wakeup gap allowance in scheduler validation` |
| 6.1 | toate rezultatele și graficele refăcute | `regenerated results with final schema` |
| 6.2 | format, avertismente, `ARHITECTURA.md`, `CLAUDE.md`, o corectură în `FAZA4.md` | `formatting and docs cleanup` |
| P.2 + 6.4 | `REPORT.md` | `final report` |
| documentație | acest fișier, `PROGRES.md` | `docs for Phase 6` |
| după verificarea unui coleg | patru corecturi în scripturi (mai jos) | `fixes from an independent check` |
| 6.3 | rularea pe VM-ul de curs | nefăcut |

## Cum rulezi

```console
scripts/validate.sh                    # verificare cap-coadă; nu atinge results/
APP_BIN=/var/tmp/sc-native scripts/validate.sh   # aici: binare native pentru --app

scripts/run-all.sh                     # 24 de fișiere: 4 workload-uri x 3 IPC x 2 roluri
./run.sh market-data-long unix both
./run.sh cpu-intensive shm both
scripts/scenario.sh <scenariu> <unix|shm>
scripts/overhead.py
scripts/summarize.py results
scripts/plot.py results
RESULTS_DIR=/tmp/proba ./run.sh market-data unix consumer    # rezultatul în alt director
```

Lista completă de comenzi cu care au fost făcute rezultatele e în [REPORT.pdf](../REPORT.pdf), secțiunea 11.

## Cum funcționează

### `run.sh`: procesul observat pornește oprit

**Problema.** Atașarea observer-ului durează ~0,3 s (încărcarea și verificarea programelor BPF). `run.sh` pornea workload-ul și abia apoi observer-ul, deci:

- `market-data` (100 de mesaje, ~10 ms) se termina înainte de atașare: `ERROR no process with PID ...`;
- producer-ul `io-intensive` `net` își trimitea toate datele înainte de atașare: fișier cu 0 syscall-uri;
- la toate celelalte, primele ~0,3 s din viața procesului lipseau, iar syscall-urile aflate în curs la atașare apăreau ca `unmatched_exits`.

Modul spawn al observer-ului (`observer -- COMANDĂ`) rezolvă asta pentru un singur proces, dar nu și pentru rolul `both` (două procese, pornite pe rând) și nici pentru un consumer care trebuie mutat într-un cgroup înainte să ruleze.

**Soluția.** Procesul care va fi observat pornește oprit și e continuat după atașare:

```bash
start_stopped() { ( kill -STOP "$BASHPID"; exec "$@" ) >/dev/null & }
```

1. Subshell-ul își trimite singur `SIGSTOP` înainte de `exec`, deci programul nu a executat încă nicio instrucțiune. PID-ul rămâne același după `exec`.
2. `run.sh` așteaptă până când procesul e într-adevăr oprit (starea `T` din `/proc/PID/stat`), apoi pornește observer-ul pe acel PID.
3. Observer-ul își scrie linia `meta` abia după ce e atașat. `run.sh` așteaptă să apară fișierul de ieșire nevid, apoi trimite `SIGCONT`.
4. La rolul `both`, sunt oprite ambele procese; producer-ul e continuat primul, consumer-ul după 0,5 s, ca înainte.

`run.sh` citește `/proc` doar ca să afle că procesul s-a oprit; observer-ul nu citește nimic de acolo.

**Efecte.**

| Ce | Înainte | Acum |
|---|---|---|
| `market-data` (9 combinații IPC × rol) | eșua sau prindea doar sfârșitul | toate merg; 139–250 de syscall-uri pe proces |
| `io-intensive` `net` producer | 0 syscall-uri | 10 238 |
| `unmatched_exits` în `results/` | de regulă 1 pe fișier (syscall-ul în curs la atașare) | 0 peste tot |
| ce acoperă un fișier | de la atașare | toată viața procesului, inclusiv încărcarea programului (~138 de syscall-uri) |

**Efecte secundare, de știut la citirea cifrelor:**

- timpul în care procesul așteaptă oprit apare ca timp blocat în primul lui eșantion: ~50 ms, sau ~550 ms pentru consumer la rolul `both`;
- în linia `meta`, procesele apar cu numele `bash` (cel de dinainte de `exec`); liniile `sample` au numele real;
- `process_exec` apare în fiecare fișier, pentru că `exec`-ul e acum observat.

### `scripts/validate.sh`

O singură comandă pentru o mașină nouă. Rulează pe rând și afișează `ok`, `FAILED` sau `skipped` pentru fiecare pas:

1. `bazel build //...`;
2. `clang-format --dry-run --Werror` pe `observer/`, `testloads/`, `scenarios/`;
3. `scripts/validate-sched.py`, `scripts/validate-mem-io.py`, `scripts/validate-app.py`;
4. câte o rulare observată din fiecare workload (`market-data`, `market-data-long`, `cpu-intensive`, `io-intensive`, `scenarios`), cu ieșirea într-un director temporar prin `RESULTS_DIR`; pentru fiecare se verifică linia `meta`, că fiecare proces are eșantioane, că s-au numărat syscall-uri și că `dropped_events` e 0;
5. `scripts/summarize.py` și `scripts/plot.py` pe aceste rulări.

`results/` nu e atins. Validarea de aplicație apare ca `skipped` când binarele `scenarios/` nu sunt pentru arhitectura kernelului (cazul de aici); `APP_BIN` dă alt director de binare.

### Diferența de `runnable_delay` de la trezire

La refacerea validărilor, două din cele 38 de verificări de scheduler au picat: `runnable_delay_ms` la `sleeper` ieșea cu 2–3 ms peste `run_delay` al kernelului, la o toleranță de 2 ms. În Faza 1 trecea.

- **Diferența crește cu numărul de treziri** (~7 µs pe trezire), deci nu e o constantă de la pornire sau de la ieșire.
- **Nu vine din observer.** Un script `bpftrace` separat a comparat, la fiecare trezire a lui `sleeper`, timpul dintre `sched_wakeup` și intrarea pe CPU cu ce adaugă kernelul la `sched_info.run_delay`:

  ```text
  tracepoint:sched:sched_wakeup /args.comm == "sleeper"/ { @w[args.pid] = nsecs; }
  tracepoint:sched:sched_switch {
      if (args.prev_comm == "sleeper") {
          $rd = ((struct task_struct *)curtask)->sched_info.run_delay;
          if (@last[args.prev_pid]) { @kernel_delta_ns = hist($rd - @last[args.prev_pid]); }
          @last[args.prev_pid] = $rd;
      }
      if (args.next_comm == "sleeper" && @w[args.next_pid]) {
          @trace_gap_ns = hist(nsecs - @w[args.next_pid]); delete(@w[args.next_pid]);
      }
  }
  ```

  Rezultat pe 366 de treziri: kernelul a adăugat **exact 0** la 349 dintre ele, deși între cele două evenimente au trecut 2–16 µs (suma: 6,8 ms măsurate față de 3,3 ms la kernel).
- **Explicația:** când o trezire face CPU-ul să replanifice imediat (un CPU liber sau un task preemptat), kernelul sare peste citirea ceasului din `schedule()`, pentru că tocmai l-a citit la trezire (`rq_clock_skip_update`). Așteptarea iese deci zero în contabilitatea lui. Observer-ul măsoară timpul real dintre tracepoint-uri.
- **De ce a apărut acum:** în Faza 1, o buclă rămasă dintr-o sesiune veche ținea un CPU ocupat (vezi mai jos); am oprit-o înainte de măsurători. Cu mașina complet liberă, ieșirea din idle durează mai mult. Am verificat: pe 4 secunde de `sleeper`, diferența dintre observer și kernel e de 2,5–2,6 ms (~7 µs pe trezire) cu mașina liberă și de 0,94–0,96 ms (~2,5 µs pe trezire) cu o buclă ocupată pornită pe alt CPU, cât era și în Faza 1.

`scripts/validate-sched.py` acceptă acum, doar la această metrică, ca observer-ul să fie peste kernel cu cel mult 0,1 ms pentru fiecare comutare voluntară (`WAKE_GAP_MS`). Unde thread-urile chiar stau la coadă (două `spin` pe un CPU), cele două cifre coincid în continuare: 4006,55 față de 4006,49 ms.

## Ieșire

`scripts/validate.sh`, rulat aici cu `APP_BIN=/var/tmp/sc-native`:

```text
ok       build
ok       format
ok       validate-sched
ok       validate-mem-io
ok       validate-app
ok       run-market-data
ok       run-market-data-long
ok       run-cpu-intensive
ok       run-io-intensive
ok       run-scenarios
ok       summarize
ok       plot
Output of every step: /tmp/observer-validate.LqHGXK
```

Ce e acum în depozit:

| Director | Conținut | Cum a fost făcut |
|---|---|---|
| `results/*.json` (40) | 24 de fișiere de bază, 2 cu rolul `both`, 14 scenarii | `scripts/run-all.sh`, `run.sh`, `scripts/scenario.sh` |
| `results/disk/` (3) | consumer-ul `io-intensive` rulat de pe discul mașinii virtuale | de mână, în modul spawn, din `/var/tmp` |
| `results/overhead/overhead.json` | 3 workload-uri × 7 niveluri × 5 rulări | `scripts/overhead.py` |
| `plots/*.png` (20) | toate graficele | `scripts/plot.py results` |

## Verificare

| Ce | Cum | Rezultat |
|---|---|---|
| toate fișierele din `results/` | script care adună eșantioanele fiecărui fișier | `unmatched_exits`, `start_failures` și `dropped_events` 0 peste tot |
| metricile de scheduler | `scripts/validate-sched.py` | 38 din 38 (după ajustarea de mai sus) |
| memorie și I/O | `scripts/validate-mem-io.py` | 27 din 27 |
| metricile de aplicație | `scripts/validate-app.py /var/tmp/sc-native` | 28 din 28 |
| numărătorile de syscall | `scripts/compare-tools.py` față de `bpftrace`, pe 4 programe | identice pe fiecare syscall la cele 3 programe deterministe |
| format | `clang-format --dry-run --Werror` pe `observer/`, `testloads/`, `scenarios/` | curat (5 rânduri reformatate în `scenarios/shared-libs/helper.h`) |
| avertismente | build curat; `-Wall -Wextra` pe `observer/`, `testloads/`, `scenarios/` și pe obiectul BPF | zero în codul nostru (o comparație cu semn diferit corectată în `ns_pid_of()`) |
| mențiuni interzise | `git log` și fișierele din depozit | niciuna; toate commit-urile au ca autor proprietarul depozitului |
| scripturile Python | `python3 -m py_compile scripts/*.py` | fără erori |
| raportul | script care verifică tabelele, ancorele din cuprins și fișierele la care trimite | fără rânduri cu număr greșit de celule, fără legături rupte |
| totul la un loc | `scripts/validate.sh` | 12 pași `ok` |

La build mai apar 7 avertismente, toate în `vmlinux.h` generat, la compilarea exemplului `example/` primit cu tema. Nu am modificat exemplul.

## Ce arată pe workload-uri

Analiza e în [REPORT.pdf](../REPORT.pdf). Pe scurt:

- **Socket-urile fac cele mai multe syscall-uri:** un `sendto` și un `recvfrom` pe mesaj (3 021 840 la consumer pentru 3 000 000 de mesaje, identic la `unix` și `net`). `shm` face 1 134 207, toate `futex`.
- **La `shm` datele nu trec prin kernel:** 3107 bytes citiți prin syscall-uri față de 96 MB, dar de 10–14 ori mai multe comutări de context și o treime din apeluri întoarse cu eroare (`EAGAIN`).
- **Histograma:** la `cpu-intensive` aproape totul e sub 10 µs și procesul stă pe CPU; la `io-intensive` două treimi din apeluri trec în `<100us` (`write` și `fsync`), iar pe disc real o treime ajunge în `<1ms`.

Câteva lucruri au ieșit la iveală abia la refacerea rezultatelor, cu procesele observate de la prima instrucțiune:

- `cpu-intensive` `shm` face de ~8 ori mai multă muncă decât celelalte două variante (50 000 de valori × 5000 de pași față de 10 000 × 3000), deci duratele lor nu se compară;
- `cpu-intensive` `unix` trimite toate valorile în 10 apeluri `writev`, pe când `net` face 10 000 de `sendto`: același socket, de 1000 de ori mai puține syscall-uri;
- pachetul are 27 de bytes la `net` și 32 la `unix` pentru că structura e împachetată (`#pragma pack(1)`) doar în varianta `net`. [FAZA4.md](FAZA4.md) explica greșit diferența prin citiri parțiale; am corectat acolo.

## Corecturi după o verificare independentă

După push, un coleg de echipă a rulat proiectul pe altă mașină (un VM temporar, emulat, nu VM-ul cursului) și a semnalat patru probleme. Le-am verificat în cod; toate erau reale.

| Problemă | Cauză | Corectură |
|---|---|---|
| `run.sh` se termina cu succes și când observer-ul nu scrisese niciun eșantion | ultima linie doar afișa numărul de eșantioane | `run.sh` iese cu cod 1 și un mesaj pe stderr dacă sunt 0 eșantioane; `scripts/run-all.sh` îl raportează atunci ca eșuat |
| `scripts/summarize.py`: coloana `calls/s` era greșită la alt interval decât o secundă | împărțea la numărul de eșantioane, nu la timp | împarte la suma `interval_ms`; coloana `active s` e acum în secunde. La scenariile eșantionate la 100 ms, cifra veche era de 10 ori prea mică |
| `market-data-long/gen-updates.sh` scria o linie goală la sfârșit | un `printf "\n"` în plus | scos; fișierul are exact 3 000 000 de linii |
| `scripts/validate-mem-io.py`: testul cu `dd` depindea de mesajele lui `dd` | `dd` își scrie raportul pe stderr, iar lungimea lui depinde de versiune și de limbă | `status=none`; `write_bytes` se compară acum exact (4 096 000) |

Tot atunci: la fișierele cu două procese, `summarize.py` eticheta consumer-ul cu `bash` (numele din primul eșantion, de dinainte de `exec`); acum folosește numele din ultimul.

**Linia goală schimbă cifrele din `results/` cu un mesaj.** Producer-ul trimite linia goală ca pe orice alt mesaj, deci rulările `market-data-long` din `results/` (și scenariile `baseline`, `cpu-load`, `slow-consumer`, și overhead-ul) au 3 000 001 mesaje: de aici cele 3 000 001 `sendto`. Nu am refăcut rezultatele pentru un mesaj din trei milioane; [REPORT.pdf](../REPORT.pdf) spune acum 3 000 001 și explică de ce o rulare nouă are cu unul mai puțin. Verificat cu generatorul corectat: 3 000 000 `sendto`, 3 000 001 `recvfrom`.

**Ce nu am schimbat.** Pe mașina colegului au picat și 5 verificări de scheduler și 3 de aplicație, pe care el le pune pe seama emulării. Aici trec toate (38 din 38 și 28 din 28), deci nu am relaxat nicio toleranță pe baza unei rulări pe care nu o pot reproduce. Rămâne de văzut ce dau pe VM-ul cursului.

## Abateri de la plan

| Plan | Ce am făcut | De ce |
|---|---|---|
| P.2 la început (rezultate de bază și analiza obligatorie) | făcut la sfârșit, odată cu 6.4 | rezultatele trebuiau oricum refăcute cu schema finală; analiza folosește tabelul per syscall, bytes și comutările, care nu existau la început |
| 6.3: rulare pe VM-ul de curs, commit `portability fixes` | nefăcut | nu există acces la VM din container; am pregătit `scripts/validate.sh` |
| `run.sh` neschimbat | procesul observat pornește oprit | fără asta, `market-data` și producer-ul `io-intensive` `net` nu puteau fi observate |
| `scripts/run-all.sh` pe trei workload-uri | și `market-data` | e workload-ul din enunț; acum poate fi observat |
| — | `results/disk/`, făcut de mână | directorul de lucru nu trece aici prin stratul de block, iar `run.sh` rulează din directorul workload-ului |
| scenariile `cpu-spike` și `disk-spike` cu binarele Bazel | cu binare arm64 native (`WORKLOAD_BIN=/var/tmp/sc-native`) | uprobes nu merg pe binare x86_64 traduse |
| validările neschimbate | `validate-sched.py` acceptă diferența de la trezire | referința kernelului nu numără acea așteptare (mai sus) |
| obiectul BPF fără avertismente pornite | `-Wall -Wextra -Wno-unused-parameter` în `observer/BUILD.bazel` | ca „zero avertismente” să fie verificat și pentru partea BPF; `-Wno-unused-parameter` e pentru argumentul `ctx` pe care îl adaugă macro-ul `BPF_PROG` |

Înainte de măsurători am oprit bucla rămasă dintr-o sesiune veche (PID 2879, `while :; do cat /etc/hostname ...`), care ținea un CPU ocupat și era notată în `PROGRES.md` ca lucru de oprit.

## Limite cunoscute

- **Nimic nu a fost rulat pe VM-ul de curs.** Toate cifrele din `results/`, `plots/` și [REPORT.pdf](../REPORT.pdf) sunt din containerul descris în raport (x86_64 prin Rosetta pe un kernel arm64).
- **Fiecare combinație din `results/` e rulată o singură dată.** La `shm`, numărul de `futex` diferă de la o rulare la alta (între 1,24 și 2,03 milioane în rulările de overhead).
- **Rezultatele au fost făcute înainte de corectura de semn din `ns_pid_of()`.** Schimbarea nu modifică ce face programul; după ea, `scripts/validate.sh` trece integral.
- **`results/disk/` nu se reface cu `run.sh`.** Comanda e în [REPORT.pdf](../REPORT.pdf), secțiunea 11.
- **Toleranța de la trezire e aleasă pentru mediul de aici** (0,1 ms pe trezire, față de ~7 µs măsurați). Pe o mașină cu ieșire din idle mult mai lentă, verificarea poate pica fără ca observer-ul să greșească.
- **`scripts/validate.sh` verifică doar că rulările observate au date,** nu și valorile lor; valorile sunt verificate de cele trei `validate-*.py`, pe programele de test.
- **Dacă se editează `run.sh` sau un script cât timp rulează o măsurătoare, rularea în curs se strică** (bash citește scriptul pe măsură ce îl execută). Mi s-a întâmplat o dată; fișierul afectat a fost refăcut.

## Ce rămâne pentru VM-ul de curs (pasul 6.3)

1. Pachetele: `sudo apt install -y build-essential clang llvm libbpf-dev bpftool python3-matplotlib bpftrace stress-ng clang-format`.
2. `scripts/validate.sh`. Acolo binarele Bazel sunt native, deci validarea de aplicație nu mai are nevoie de `APP_BIN`.
3. Dacă un program BPF e respins de verifier-ul de acolo, logul (`observer -vv`) spune care. Programele de page fault se dezactivează deja singure; pentru celelalte ar fi nevoie de o corectură.
4. Opțional, cifrele raportului de pe VM: comenzile din [REPORT.pdf](../REPORT.pdf), secțiunea 11, apoi actualizarea cifrelor.
5. `sudo scripts/compare-tools.py market-data-long unix`, pentru coloanele `strace` și `perf` din secțiunea 8.2 a raportului.
6. De verificat cu ochiul: `process_exec` apare o singură dată pe `exec`, stivele au mai multe cadre pe binarele Bazel, `io-intensive` are ~10 000 de `block_io_requests` direct din `run.sh`.
