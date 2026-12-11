# ESP32 mini drón FreeRTOS-szal – valós idejű IMU-feldolgozás és szabályozás

| | |
|---|---|
| **Név** | Fonyódi Máté |
| **Tárgy** | Beágyazott rendszerek II – házi feladat |
| **Dátum** | 2026. december 11. |
| **Forráskód** | https://github.com/M8gr8/drone-rtos-esp32-beadando |

---

## 1. Bevezetés és cél

A feladat egy ESP32-es mini drón firmware-ének elkészítése FreeRTOS-szal, ahol a hangsúly a **valós idejű,
többtaszkos felépítésen** van: a taszkok magokra és prioritásokra osztásán, a megfelelő szinkronizációs eszközök
kiválasztásán, és mindezek **mérésekkel való igazolásán**.

A firmware feladatai:
- az inerciális szenzor (IMU) mintavételezése szigorú, hardveres időzítővel vezérelt ütemben (500 Hz);
- a dőlésszög (roll, pitch) becslése szenzorfúzióval;
- egy roll/pitch szögszabályozó (PID + keverő) és vészleállítás futtatása;
- naplózás soros porton és telemetria Wi-Fi-n át, élő grafikonnal a laptopon;
- az időzítés és a CPU-terhelés folyamatos mérése és kijelzése;
- két bemutató mód: a prioritásos ütemezés szemléltetése CPU-terheléssel, és egy dőlésre reagáló motoros demó.

A drón **nem repül** (nincs akku, a PID nincs hangolva), ezért a PID kimenete biztonsági okból nem jut a
motorokra; a motorokat csak a szigorúan korlátozott tilt-demo hajtja.

## 2. Hardver

| elem | leírás |
|---|---|
| Mikrovezérlő | ESP32-WROOM-32 (2 Xtensa mag, 240 MHz, 4 MB flash), CH340 USB-soros átalakító |
| Szoftver | ESP-IDF v6.1.1, FreeRTOS SMP, 100 Hz-es tick (10 ms) |
| IMU | MPU-6500 (gyorsulásmérő + giroszkóp), SPI: SCLK 18, MOSI 23, MISO 19, CS 5 |
| Motorok | 4 coreless motor, AO3416 N-MOSFET-tel, a gate-eken 10 kΩ lehúzó |
| Motorlábak | M1 = GPIO15 elöl-jobb, M2 = GPIO13 hátul-jobb, M3 = GPIO12 hátul-bal, M4 = GPIO14 elöl-bal |
| LED | GPIO2 (a kártya kék LED-je) |
| Táp | USB; a motorokhoz labortáp az akkucsatlakozón (3,7 V, 1 A áramkorlát) |

A motorlábakat a kapcsolási rajz hiányában méréssel kellett megtalálni: először bemenetként (melyik lábon van
külső lehúzó), majd egyenkénti, hardveresen lezárt rövid impulzusokkal.

## 3. Architektúra

### 3.1 Magok és taszkok

A két mag szerepe szét van választva. A **Core 1** a valós idejű lánc: időzítő-megszakítás → IMU taszk →
feldolgozó. A **Core 0**-n fut minden, ami kommunikál vagy csak megfigyel (Wi-Fi, telemetria, naplózás, LED,
CPU-statisztika). Így a Wi-Fi meghajtó hosszú, magas prioritású futásai nem érik el a mintavételt és a szabályozót.

| taszk / ISR | mag | prio | ütem | feladat |
|---|---|---|---|---|
| gptimer ISR | 1 | ISR | 2000 µs | időbélyeg, az IMU taszk ébresztése |
| `imu` | 1 | **20** | 500 Hz | 14 bájtos SPI-olvasás, időzítésmérés, minta → queue |
| `proc` | 1 | **15** | 500 Hz | gyro-kalibráció, szűrő, vészleállítás, PID, keverő, tilt-demo |
| `stress` | 1 | 10 / 21 | csak parancsra | bemutató mód: szándékos CPU-terhelés |
| `telem` | 0 | 4 | 50 Hz | Wi-Fi SoftAP, UDP telemetria és parancsok |
| `log` | 0 | 2 | eseményvezérelt | minden soros kiírás a valós idejű láncból |
| `led` | 0 | 1 | 10 Hz | állapotjelzés: 1 Hz rendben, 5 Hz hiba |
| `sysmon` | 0 | 1 | 10 s / kérésre | taszkonkénti CPU %, szabad stack, magterhelés |
| `democmd` | 0 | 1 | 50 ms | soros konzolos tartalék parancsút |
| tilt-demo őr | 0 | 22 (`esp_timer`) | 20 ms | független DISARM-őr |
| rendszer: `ipc` 24, `wifi` 23, `esp_timer` 22, `sys_evt` 20, `tcpip` 18 | 0 | – | – | ESP-IDF, Wi-Fi, lwIP |

**A prioritások logikája:** ami a minta útjában van, az magasabb (`imu` > `proc`); ami csak megfigyel, az
alacsonyabb (`telem` > `log` > `led`, `sysmon`). A hálózat és a soros kiírás így soha nem előzheti meg a
szabályozást. Az IMU azért nem a legmagasabb (24) prioritású, mert az ESP-IDF IPC- és timer-taszkjai fölötte
vannak; ezek a Core 1-en gyakorlatilag nem futnak.

### 3.2 Architektúra-ábra

Az éleken a használt szinkronizációs eszköz áll; szaggatott nyíl: közös állapot elérése.

```mermaid
flowchart LR
    subgraph C1["Core 1 – valós idejű lánc"]
        ISR(["gptimer ISR<br/>2000 µs"])
        IMU["imu<br/>prio 20"]
        PROC["proc<br/>prio 15"]
        STRESS["stress<br/>prio 10 / 21"]
    end
    subgraph C0["Core 0 – kommunikáció, megfigyelés"]
        TELEM["telem<br/>prio 4"]
        LOG["log<br/>prio 2"]
        LED["led<br/>prio 1"]
        SYSMON["sysmon<br/>prio 1"]
        WD(["tilt-demo őr<br/>esp_timer 20 ms"])
    end
    MOTOR[("motor driver<br/>LEDC 20 kHz")]
    TDS[("tilt-demo állapot")]
    STATS[("IMU statisztika")]
    LAPTOP{{"laptop<br/>telemetry_plot.py"}}
    UART{{"soros konzol"}}

    ISR -->|"task notification<br/>+ atomic időbélyeg"| IMU
    IMU -->|"queue 256<br/>0 timeout"| PROC
    IMU -.->|"spinlock"| STATS
    STATS -.->|"spinlock"| PROC
    STATS -.->|"spinlock"| LED
    PROC -->|"mailbox<br/>overwrite / peek"| TELEM
    PROC -->|"queue 16<br/>0 timeout"| LOG
    PROC -.->|"mutex + atomic ARMED"| MOTOR
    PROC -.->|"spinlock"| TDS
    TELEM -.->|"spinlock"| TDS
    WD -.->|"spinlock"| TDS
    WD -.->|"motor_disarm"| MOTOR
    TELEM -->|"task notification"| SYSMON
    TELEM -->|"task notification"| STRESS
    TELEM <-->|"UDP"| LAPTOP
    LOG --> UART
```

### 3.3 Szinkronizációs eszközök

| eszköz | ki → ki | mire | miért ez |
|---|---|---|---|
| **Task notification** | gptimer ISR → `imu` | 500 Hz-es ébresztés | A leggyorsabb ISR → taszk jelzés, nincs külön kernelobjektum. Számlálóként működik: ha a taszk 1-nél nagyobb értéket kap, közben tick veszett el. |
| **Atomic** (32 bit) | ISR → `imu` | az ISR időbélyege (latenciamérés) | Egyetlen 32 bites írás/olvasás, nem szakadhat; a notification értéke foglalt (számláló). |
| **Queue, 256 elem** | `imu` → `proc` | IMU minták | Minden minta kell, sorrendben (a szűrő integrál). A küldő 0 timeouttal hív, tehát a valós idejű taszk sosem blokkol; tele sornál eldob és számol. A fogadó timeoutja egyben a vészleállítás időzítője. |
| **Mailbox** (1 elemes queue) | `proc` → `telem` | aktuális szög és állapot | Csak a legfrissebb érték számít; az `xQueueOverwrite` sosem blokkol, így a lassú hálózat nem foghatja vissza a feldolgozót. |
| **Queue, 16 elem** | több taszk → `log` | naplóüzenetek | Minden esemény kell, de a küldő nem várhat: tele sornál eldob és számol. |
| **Spinlock** (`portMUX`) | `imu` → `proc`, `led`; `sysmon` → `telem`; tilt-demo állapot | több mezős struktúrák | Két magról elért adat; a `vTaskSuspendAll` csak a saját magot védené. A szakaszok rövidek (< 3 µs), mutex pedig nem jó, mert az IMU taszk nem blokkolhat. |
| **Mutex** | `proc`, bármely `motor_disarm` hívó → motor driver | 4 csatorna írása | Több lépéses művelet, amelyet a leállítás nem szakíthat félbe; prioritásöröklést ad. A szabályozó 0 timeouttal próbál, a leállítás mindig kivárja. |
| **Atomic** flagek | bármely taszk → motor driver | ARMED állapot | A leállítás a mutex *előtt* törli, így a következő írás már 0, akkor is, ha a leállítás még a mutexre vár. |
| **Task notification** (kérés) | `telem` → `sysmon`, `stress` | „csináld most” | Adat nélküli jelzés; a sysmon ugyanazzal a hívással vár a periódusra és a kérésre. |

Nem használt eszközök: **bináris szemafor** (a notification gyorsabb és egy címzett elég), **számláló szemafor**
(nincs erőforráskészlet), **event group** (nincs több feltételre váró taszk).

Tervezési elv: **minden adatnak egy tulajdonosa van**; más taszk csak másolatot kap (queue, mailbox), vagy a
tulajdonos zárral védett függvényén át éri el. Egyetlen `volatile` változó maradt (Wi-Fi kliensszám: egy író, egy
gépi szó).

## 4. Működés

### 4.1 Indítás

```mermaid
flowchart TD
    A(["reset"]) --> B["motor_init<br/>minden kimenet 0, ARMED KI"]
    B --> C["SPI + MPU-6500 init<br/>WHO_AM_I ellenőrzés"]
    C -->|"hiba"| R(["abort → újraindulás<br/>a motorok 0-n maradnak"])
    C --> D["queue, naplózó taszk,<br/>telemetria-postaládák"]
    D -->|"hiba"| R
    D --> E["tilt-demo: DISARMED + őr"]
    E --> F["proc (Core 1) → imu (Core 1, timer start) → led"]
    F -->|"hiba"| R
    F --> G["telem, sysmon, demo"]
    G -->|"hiba"| G2["naplóz, folytatás nélküle"]
    G --> K(["fut"])
    G2 --> K
    F -.-> P["proc: gyro-kalibráció 1000 mintán<br/>mozgás esetén max. 3× újra"]
    P --> P2["queue ürítése → szabályozás indul"]
    G -.-> W["telem: Wi-Fi SoftAP"]
    W -->|"hiba"| W2["a telemetria kilép,<br/>minden más fut"]
```

A `motor_init()` az **első** lépés, így bármely későbbi hiba és újraindulás idején a kimenetek már definiáltan
0-n vannak. A hálózat, a CPU-statisztika és a bemutató mód nem kritikus: ha nem indulnak, a valós idejű lánc fut
tovább. A kalibráció végén a queue ürítése eldobja a közben felgyűlt elavult mintákat.

### 4.2 Egy minta útja

```mermaid
flowchart TD
    T0(["gptimer alarm, Core 1"]) --> T1["ISR: időbélyeg,<br/>vTaskNotifyGiveFromISR"]
    T1 --> I1["imu: ulTaskNotifyTake<br/>(érték > 1 → missed++)"]
    I1 --> I2["SPI 14 B burst, 10 MHz"]
    I2 -->|"SPI hiba"| E1["spierr++, minta eldobva"]
    I2 --> I3["xQueueSend, 0 timeout"]
    I3 -->|"tele"| E2["drops++, az IMU nem vár"]
    I3 --> P0["proc: xQueueReceive<br/>timeout 20 ms + 1 tick"]
    P0 -->|"timeout"| S["vészleállítás<br/>motor_disarm"]
    P0 --> P1["komplementer szűrő"]
    P1 --> P2["mailbox → telemetria"]
    P2 --> C1{"minta kora > 20 ms?<br/>dőlés > 60°?"}
    C1 -->|"igen"| S
    C1 -->|"nem"| C2["PID → keverő → motor_set<br/>(ARMED nélkül 0)"]
    S --> TD["tilt-demo lépés"]
    C2 --> TD
    TD --> O["10 Hz: állapot a naplóba és a telemetriába<br/>1 Hz: időzítési összesítő"]
```

A gptimer 2000 µs-onként megszakítást kér a Core 1-en. Az ISR eltárolja az időbélyeget és jelez az IMU
taszknak, amely ~13 µs múlva fut. A taszk egyetlen 14 bájtos SPI-burstben (10 MHz, ~40 µs) kiolvassa a
gyorsulást és a szögsebességet, frissíti az időzítési statisztikát, és a mintát 0 timeouttal a queue-ba teszi.
A feldolgozó a komplementer szűrővel (α = 0,98, τ ≈ 0,1 s; ~6 µs) frissíti a dőlésszöget, a mailboxba teszi,
majd a szabályozó **először a biztonsági feltételeket** nézi (minta kora, dőlés), és csak utána számol PID-et és
keverőt (~4 µs). A megszakítástól a szabályozóig mért legrosszabb késés **130 µs** volt; a vészleállítás határa
20 000 µs.

A szabályozó: tengelyenkénti PID (alapjel 0°, a D-tag a mért szögsebességből, anti-windup), quad-X keverő
(`kitöltés = gáz + u_roll·sy − u_pitch·sx`). Vészleállítás: **TILT** (dőlés > 60°, 55° alatt szűnik) és
**STALE** (20 ms óta nincs friss minta). Ilyenkor minden kimenet 0, az integrátorok törlődnek, és újraélesítés kell.

## 5. Bemutató módok

### 5.1 Bemutató mód (L / H / O / S) – motor nélkül

A laptopon futó grafikon (`tools/telemetry_plot.py`) ablakában billentyűkkel:

| billentyű | parancs | mit mutat |
|---|---|---|
| **L** | `STRESS_LOW` | terhelő taszk a Core 1-en prio 10-en (~90%): az IMU jitter **nem változik** (±12–21 µs), mert a magasabb prioritású taszkok azonnal megelőzik |
| **H** | `STRESS_HIGH` | 1,5 ms-os blokkok prio 21-en (az IMU fölött): a jitter ~1500 µs-ra nő, a LED 5 Hz-re vált, de minta nem vész el, és a vészleállítás is működik |
| **O** | `STRESS_OFF` | leállítás (10 s után magától is leáll) |
| **S** | `STATS` | azonnali CPU-táblázat taszkonként |

**Tanulság:** egy alacsonyabb prioritású terhelés a valós idejű taszkot nem zavarja, akármekkora; egy magasabb
prioritású viszont a saját blokkhosszával késlelteti.

### 5.2 Tilt-demo (T → Y) – a motorok forognak

Nem szabályozás, hanem látványos bemutató: a lesüllyedő sarok motorjai a dőléssel arányosan pörögnek fel (5°
holtsáv, 30°-nál 20%, **felső korlát 20%**, amelyet a motor driver külön is levág).

- **Élesítés kétlépcsős,** csak Wi-Fi-n: **T** (kérés), majd 5 s-on belül **Y** (megerősítés), csak vízszintes
  (< 5°) és nyugalmi (< 20 °/s) helyzetben.
- **DISARM:** bármely más billentyű; 300 ms-nál régebbi laptop-parancs (a kliens 100 ms-onként heartbeatet küld);
  dőlés > 60°; 30 s; IMU-kiesés; a fő vészleállítás. Induláskor mindig DISARMED.
- **Független őr** (`esp_timer`, 20 ms): ha a feldolgozó megáll vagy elmarad a heartbeat, leállít.
- A döntési logika hardverfüggetlen modulban van, host-egységteszttel ellenőrizve (`tools/test_tilt_demo.c`).

## 6. Mérési eredmények

### 6.1 Fő számok

| mennyiség | érték |
|---|---|
| SPI 14 B burst, 1 MHz → 10 MHz | 150,3 → 36,4 µs |
| IMU periódus-eltérés: Wi-Fi KI / SoftAP / SoftAP + kliens + telemetria | ±1 / ±23 / ±46 µs |
| ISR → taszk latencia átlag / max (teljes terhelés) | 13 / 59 µs |
| Elveszett tick, eldobott minta, SPI hiba | 0 minden mérésben |
| Szűrő / PID + keverő ideje mintánként | ~6 / ~4 µs |
| Szögzaj szűrve / csak gyorsulásból | 0,015° / 0,065° |
| Sodródás 60 s alatt | < 0,02° |
| Vészleállítás reakciója IMU-kiesésre | 28,6 ms (határ 20–30 ms) |
| CPU-lekérdezés hatása az IMU-ra (rövid zárakkal) | ±15 µs |

### 6.2 Összesítő mérések a teljes rendszeren

Wi-Fi SoftAP + csatlakozott laptop + 50 Hz telemetria + CPU-statisztika, a laptop többszöri le- és
visszacsatlakozásával. Mérőszkript: `tools/meres_5perc.py` (soros napló és telemetria egyszerre).

| mennyiség | 1. mérés | 2. mérés | **3. mérés (végleges)** |
|---|---|---|---|
| feldolgozó helye | Core 0, prio 5 | Core 0, prio 5 | **Core 1, prio 15** |
| naplózás-javítás | nincs | van | van |
| IMU eltérés min / max | ±59 µs | ±42 µs | ±46 µs |
| > 100 µs / elveszett tick / eldobott minta | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 |
| szabályozólépés legrosszabb ideje | – | 15 390 µs | **51 µs** |
| minta kora a szabályozóban, max | – | – | **130 µs** |
| vészleállítás | 2 (STALE) | 0 | **0** |
| CPU-terhelés Core 0 / Core 1 | 30,6 / 3,7% | 27,0 / 3,5% | 22,7 / 6,3% |
| telemetria-csomagvesztés | 0,007% | 0,225% | 0,055% |

### 6.3 Értékelés

- A **Core 1 időzítése minden mérésben hibátlan** volt: soha nem volt 100 µs-nál nagyobb eltérés, elveszett tick
  vagy eldobott minta, még Wi-Fi újracsatlakozások alatt sem.
- Az első mérés két hamis vészleállítását a Wi-Fi rendszertaszkok **szinkron soros naplózása** okozta: a Core 0-n
  futó feldolgozót 20–30 ms-ra kiszorították. A naplózás javítása után nem volt vészleállítás, de a szabályozólépés
  még 15,4 ms-ot is késett (a 20 ms-os határ közelében).
- A feldolgozó **Core 1-re költözésével** a legrosszabb idő 51 µs-ra, a minta kora 130 µs-ra csökkent, ami
  ~150-szeres tartalék a vészleállítás határáig. Ezért ez lett a végleges felosztás.
- A terhelés mindkét magon alacsony (Core 0 ~23%, Core 1 ~6%); minden saját taszkban ≥ 1,9 KB stack-tartalék van.

## 7. Biztonság

- **A motorok az USB-ről is kapnak tápot.** A fejlesztés során a motorok kikapcsolt, sőt leválasztott labortáp
  mellett is megfordultak (valószínűleg az USB 5 V a Schottky-diódákon át a motorágra jut). A „motortáp ki” tehát
  **nem biztonsági állapot**, és a légcsavarok fent vannak. Ezért csak a firmware szintjei védenek, és motort hajtó
  próbát csak rögzített vagy biztosan tartott drónnal, kézzel a légcsavaroktól távol szabad végezni.
- Független szoftveres szintek: `motor_init()` az első lépés (minden kimenet 0); érvénytelen lábkiosztásnál
  egyetlen kimenet sem konfigurálódik; a PID élesítése fordítási opcióval tiltva (`MOTOR_ALLOW_ARM=n`); ARMED
  nélkül a kimenet 0; vészleállítás dőlésre és adatkiesésre; a naplózás nem késleltetheti a vészleállítást; a
  tilt-demo külön kimeneti úton, kétszeres 20%-os korláttal és független őrrel fut.
- Boot alatt, a `motor_init()` előtt a gate-ek külső 10 kΩ-os lehúzói tartják 0-n a MOSFET-eket.

## 8. Ismert korlátok

- **Nincs akku, nincs repülés;** a PID erősítései kiinduló értékek, élesítése tiltva.
- **A hátul-bal motor (M3) fordítva forog** (mérve felülről: elöl-bal CCW, elöl-jobb CW, hátul-bal CCW, hátul-jobb
  CCW). Quad-X-hez az átlós pároknak azonosan kell forogniuk, repülés előtt az M3 bekötését meg kell fordítani.
- Az MPU tengelyeinek iránya csak a tilt-demo száraz (élesítés nélküli) ellenőrzésével igazolható.
- Nincs yaw szabályozás és magnetométer; Euler-szögek, amelyek nagy dőlésnél pontatlanok (gimbal lock).
- A CH340 USB-soros átalakítóval a flashelés időnként sérült; más kábel/port segít.

## 9. Továbbfejlesztési lehetőségek

- Mahony- vagy Madgwick-szűrő (kvaternió, nincs gimbal lock, a giroszkóp bias-t is követi).
- A kritikus út (SPI-olvasás, szűrő, PID) IRAM-ba helyezése: Wi-Fi mellett a flash cache-versengés mérhetően
  lassította.
- A gptimer indítása a tick fázisához igazítva: így a tick-megszakítással való ütközésből adódó ±3–6 µs-os jitter
  is megszűnne.
- Akku, a motor-forgásirány javítása, majd PID-hangolás rögzített drónon, légcsavar nélkül kezdve.
- Yaw szabályozás és távirányítós alapjel.

## 10. A fejlesztés során talált fő hibák és javításaik

| # | jelenség | ok | javítás |
|---|---|---|---|
| 1 | Az első IMU-periódus 422 µs-os | az indulási naplóüzenet a timer indítása *után* íródott ki, és ~1,6 ms-ig blokkolt | előbb napló, utána timer-indítás |
| 2 | ±3–6 µs-os időszakos jitter | a FreeRTOS tick-megszakítás ütközik a timer-megszakítással (azonos szint) | fázis-sweeppel igazolva; 0,3% → elfogadva, a javítás módja dokumentálva |
| 3 | A diagnosztikai lekérdezések 250–880 µs-ra késleltették a Core 1-et | az `esp_intr_dump` / `uxTaskGetSystemState` a Core 0-n fogja a globális kernel zárat | futásidőben ilyen hívás nem fut; a CPU-statisztika rövid zárakkal készül (#7) |
| 4 | 68 eldobott minta a Wi-Fi indításakor | a PHY kalibráció ~260 ms-ra kiszorította a (Core 0-s) feldolgozót, a 64 elemes queue betelt | queue 256 elem (512 ms) |
| 5 | A LED Wi-Fi mellett folyamatosan hibát jelzett | a 2 µs-os hibaküszöb túl szigorú | hibaküszöb 100 µs, hibainjektálással ellenőrizve |
| 6 | 20 s alatt 792 hamis STALE vészleállítás | a 115200 baud-os konzol szinkron: egy 200 karakteres sor ~17 ms-ig blokkolta a feldolgozót | külön, alacsony prioritású naplózó taszk, 0 timeoutos queue-val |
| 7 | Vészleállítás alatt a szabályozólépés ~390 µs | az indokszöveget minden mintán formázta | szöveg csak állapotváltáskor (utána max 40 µs) |
| 8 | Elvi versenyhelyzet az ISR-időbélyegen | 64 bites `volatile` írás a 32 bites CPU-n két utasítás | `_Atomic uint32_t`, disassembly-vel ellenőrizve |
| 9 | Minden CPU-lekérdezés 300–1410 µs-os eltérést okozott | az `uxTaskGetSystemState` SMP-n ~1,9 ms-ig fogja a kernel zárat | taszkonkénti rövid lekérdezések: ±15 µs |
| 10 | 2 hamis STALE a laptop újracsatlakozásakor | a Wi-Fi meghajtó és az eseménykezelő szinkron soros naplózása | Wi-Fi napló WARN szintre, az eseménykezelő a naplózó taszkon át ír; a feldolgozó a Core 1-re került (15,4 ms → 51 µs) |
| 11 | A motorláb-teszt impulzusai hosszabbak / megszakadtak | a sorvégi karakter megszakította a sorozatot; a LEDC kitöltés-beállítás még nem ért véget, amikor a lezárás jött; a szoftveres időzítés 100,1–100,2 ms-ot adott | CR/LF figyelmen kívül; várakozás a beállítás után; hardveres lezárás 95 ms-nál, 98 ms-os szoftveres őrrel |
| 12 | A motorok „táp nélkül” is megfordultak | a motorág az USB-ről is kap áramot | biztonsági szabályok módosítva: motort hajtó próba csak megerősítéssel, rögzített drónnal |

A részletes fejlesztési napló (27 lépés, mérésekkel) a repóban a `DEVLOG.md` fájlban található.
