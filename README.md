# drone_rtos – ESP32 mini drón FreeRTOS-szal

BeágyII házi feladat. Többtaszkos FreeRTOS firmware egy ESP32-es mini drónhoz: timer-vezérelt IMU-mintavétel
500 Hz-en, dőlésszög-becslés, roll/pitch PID + keverő + vészleállítás, Wi-Fi telemetria, naplózás, valamint az
időzítés és a CPU-terhelés folyamatos mérése. Két bemutató mód van: a prioritásos ütemezés bemutatása
(CPU-terhelés, motor nélkül) és a **tilt-demo** (dőlésre reagáló motorok, max. 20%).

Beadandó dokumentum: [`docs/beadando.md`](docs/beadando.md) · részletes leírás:
[`docs/rendszerleiras.md`](docs/rendszerleiras.md) · fejlesztési napló: [`DEVLOG.md`](DEVLOG.md)

> ⚠️ **Biztonság**
> - **A motorok az USB-ről is kapnak tápot** (a labortáp kikapcsolt, sőt leválasztott állapotában is megfordultak).
>   A „motortáp ki” nem biztonsági állapot.
> - **A légcsavarok fent vannak** és nem vehetők le. Motort hajtó firmware-t (tilt-demo) csak rögzített vagy
>   kézben, középen tartott drónnal, a légcsavaroktól távol tartott kézzel szabad futtatni.
> - A PID élesítése kódszinten tiltva (`MOTOR_ALLOW_ARM=n`); ezen ne változtass, a drón nem repülésre kész.

## Hardver

| | |
|---|---|
| MCU | ESP32-WROOM-32 (2 mag, 240 MHz, 4 MB flash), CH340 USB-soros |
| IMU | MPU-6500, SPI: SCLK 18, MOSI 23, MISO 19, CS 5 |
| Motorok | 4 coreless motor, AO3416 MOSFET, gate-en 10 kΩ lehúzó |
| Motorlábak | M1 = GPIO15 elöl-jobb, M2 = GPIO13 hátul-jobb, M3 = GPIO12 hátul-bal, M4 = GPIO14 elöl-bal (elöl = a NYÁK 机头 nyila) |
| LED | GPIO2 (kék D2) |
| Táp | USB; motorokhoz labortáp az akkucsatlakozón (3,7 V, 1 A korlát). Akku nincs. |

## Taszkok és prioritások

| taszk | mag | prio | ütem | feladat |
|---|---|---|---|---|
| gptimer ISR | 1 | ISR | 2 ms | időbélyeg, IMU taszk ébresztése (task notification) |
| `imu` | 1 | 20 | 500 Hz | 14 B SPI burst (10 MHz), időzítésmérés, minta → queue |
| `proc` | 1 | 15 | 500 Hz | gyro-kalibráció, komplementer szűrő, vészleállítás, PID, keverő, tilt-demo |
| `stress` | 1 | 10 / 21 | parancsra | bemutató mód: szándékos CPU-terhelés |
| `telem` | 0 | 4 | 50 Hz | Wi-Fi SoftAP, UDP telemetria és parancsok |
| `log` | 0 | 2 | esemény | minden soros kiírás (a valós idejű láncot nem blokkolja) |
| `led` | 0 | 1 | 10 Hz | 1 Hz villogás: rendben, 5 Hz: időzítési hiba |
| `sysmon` | 0 | 1 | 10 s / kérésre | taszkonkénti CPU %, stack, magterhelés |
| `democmd` | 0 | 1 | 50 ms | soros konzolos tartalék parancsút |
| tilt-demo őr | 0 | `esp_timer` (22) | 20 ms | független DISARM-őr |

## Architektúra

```mermaid
flowchart LR
    subgraph C1["Core 1 – valós idejű lánc"]
        ISR(["gptimer ISR 2 ms"]) -->|"task notification"| IMU["imu, prio 20"]
        IMU -->|"queue 256, nem blokkol"| PROC["proc, prio 15<br/>szűrő, ESTOP, PID, keverő"]
        STRESS["stress, prio 10 / 21"]
    end
    subgraph C0["Core 0 – kommunikáció, megfigyelés"]
        TELEM["telem, prio 4"]
        LOG["log, prio 2"]
        LED["led, prio 1"]
        SYSMON["sysmon, prio 1"]
    end
    PROC -->|"mailbox (overwrite)"| TELEM
    PROC -->|"queue 16, nem blokkol"| LOG
    PROC -.->|"mutex + atomic ARMED"| MOTOR[("motor driver<br/>LEDC 20 kHz")]
    IMU -.->|"spinlock: statisztika"| LED
    TELEM -->|"notification: STATS"| SYSMON
    TELEM -->|"notification: STRESS_*"| STRESS
    TELEM <-->|"UDP"| LAPTOP{{"laptop<br/>telemetry_plot.py"}}
    LOG --> UART{{"soros konzol"}}
```

### Egy minta útja

A gptimer 2 ms-onként megszakítást kér a Core 1-en; az ISR eltárolja az időbélyeget (atomic) és task
notificationnel felébreszti az `imu` taszkot (~13 µs). Ez egyetlen 14 bájtos SPI-burstben kiolvassa a gyorsulást és
a szögsebességet (~40 µs), frissíti az időzítési statisztikát, és a mintát 0 timeouttal a queue-ba teszi (tele
sornál eldobja és számolja, sosem vár). A `proc` taszk kiveszi, a komplementer szűrővel (α = 0,98) frissíti a
roll/pitch szöget, a mailboxba teszi a telemetriának, majd a `ctrl_step` **először a biztonsági feltételeket**
nézi (minta kora > 20 ms vagy 20 ms óta nincs minta → STALE; dőlés > 60° → TILT; mindkettő `motor_disarm`), és csak
utána számol PID-et és keverőt. 10 Hz-en állapotsor megy a naplózónak, 1 Hz-en időzítési összesítő. A megszakítástól
a `ctrl_step`-ig mért legrosszabb késés 130 µs volt.

## Fordítás, flashelés

ESP-IDF v6.1.1 kell. A projekt `sdkconfig.defaults`-a beállítja a motorlábakat, a bemutató módot és a tilt-demót.

```sh
source ~/.espressif/tools/activate_idf_v6.1.1.sh
idf.py build
idf.py -p /dev/cu.usbserial-110 flash monitor
```

**Flashelés előtt:** labortáp kimenete KI, a drón rögzítve, kéz a légcsavaroktól távol (a motorok az USB-ről is
kapnak tápot; induláskor a firmware minden kimenetet 0-ra állít).

Telemetria-kliens (Python 3):

```sh
python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt
# a Mac Wi-Fi-je: drone_rtos / drone1234
.venv/bin/python tools/telemetry_plot.py
```

Host-egységteszt a tilt-demo logikájához:

```sh
cc -std=c11 -Wall -Wextra -I main tools/test_tilt_demo.c main/tilt_demo_core.c -lm && ./a.out
```

## Bemutató mód (L / H / O / S) – motor nélkül

Részletesen: [`docs/bemutato.md`](docs/bemutato.md). A grafikon ablakába kattintva:

| billentyű | parancs | mit mutat |
|---|---|---|
| **L** | `STRESS_LOW` | terhelő taszk a Core 1-en prio 10-en (~90%): az IMU jitter **nem változik**, mert a magasabb prioritású taszkok azonnal megelőzik |
| **H** | `STRESS_HIGH` | 1,5 ms-os blokkok prio 21-en (az IMU fölött): a jitter ~1500 µs-ra nő, a LED 5 Hz-re vált, minta nem vész el, a vészleállítás működik |
| **O** | `STRESS_OFF` | leállítás (a STRESS 10 s után magától is leáll) |
| **S** | `STATS` | azonnali CPU-táblázat a terminálban |

Wi-Fi nélkül a soros konzolon is begépelhető (`STRESS_HIGH` + Enter).

## Tilt-demo (T → Y) – a motorok forognak!

Részletesen: [`docs/tilt_demo.md`](docs/tilt_demo.md). Nem szabályozás: a lesüllyedő sarok motorjai a dőléssel
arányosan pörögnek fel (5° holtsáv, 30°-nál 20%, **felső korlát 20%**).

1. USB **ki**, labortáp be (3,7 V, 1 A), a drónt középen, a test alján fogod, ujjak a légcsavaroktól távol.
2. Laptop a `drone_rtos` hálózaton, `telemetry_plot.py` fut, kattints a grafikonra. Felirat: `DISARMED`.
3. **Száraz ellenőrzés élesítés nélkül:** jobbra döntve az M1 + M2, előre döntve az M1 + M4 *számolt* kitöltése
   nőjön. Ha nem így van: **nem szabad élesíteni.**
4. Vízszintesen, nyugalomban **T** (`PENDING`), majd 5 s-on belül **Y** (`ARMED`, max. 30 s).
5. **Bármely más billentyű → azonnal minden motor 0 és DISARM.** DISARM akkor is, ha 300 ms-ig nem jön parancs a
   laptopról (szkript leáll, Wi-Fi kiesik), ha a dőlés > 60°, ha IMU-kiesés vagy fő vészleállítás van, és 30 s
   után. Indításkor mindig DISARMED. Egy független 20 ms-os őr is figyel.

## Fő mérési eredmények

| mennyiség | érték |
|---|---|
| SPI 14 B burst, 1 MHz → 10 MHz | 150,3 → 36,4 µs |
| IMU periódus-eltérés (Wi-Fi KI / SoftAP / SoftAP + kliens + telemetria) | ±1 / ±23 / ±46 µs |
| ISR → taszk latencia, átlag / max | 13 / 59 µs |
| Tickvesztés, eldobott minta, SPI hiba (minden mérésben) | 0 |
| Szűrő / PID + keverő ideje mintánként | ~6 / ~4 µs |
| `ctrl_step` legrosszabb ideje: feldolgozó Core 0-n → Core 1-en | 15 390 → **51 µs** |
| Minta kora a szabályozóban, max (STALE-határ 20 000 µs) | 130 µs |
| Vészleállítás 120 s alatt, 3 Wi-Fi újracsatlakozással | 0 |
| Szögzaj szűrve / csak gyorsulásból; sodródás 60 s | 0,015° / 0,065°; < 0,02° |
| CPU-terhelés Core 0 / Core 1 (teljes rendszer) | 22,7% / 6,3% |
| UDP telemetria | ~47–50 Hz, 0,007–0,23% vesztés |
| STALE reakció IMU-kiesésre | 28,6 ms (határ 20–30 ms) |

Összesítők: `tools/meres_5perc_osszesito.md`, `tools/meres_21_osszesito.md`, `tools/meres_22_osszesito.md`
(mérőszkript: `tools/meres_5perc.py`).

## Ismert korlátok

- **Nincs akku, nincs repülés.** A PID erősítései kiinduló értékek; élesítése tiltva.
- **A hátul-bal motor (M3, GPIO12) fordítva forog** (CCW, a quad-X-hez CW kellene): repülés előtt a bekötését meg
  kell fordítani. A tilt-demóban csak kisebb a hatás azon a sarkon.
- **A motorok az USB-ről is kapnak tápot** – a firmware szintjei (0-ra húzott kimenetek, ARMED tiltva) védenek.
- Az MPU tengelyeinek iránya csak a tilt-demo száraz ellenőrzésével igazolható.
- Nincs yaw szabályozás és magnetométer; Euler-szögek (nagy dőlésnél pontatlanok).

## Fejlesztés közbeni eszközök

A diagnosztikai módok (GPIO-lábvizsgálat, motorláb-azonosítás, SPI-benchmark, Core 0/Core 1 kapcsoló, FULL
CPU-statisztika) és a nyers mérési adatok a fejlesztői (privát) repó **`fejlesztes-teljes`** git tagjében
maradtak meg; ez a nyilvános repó csak a letisztított állapotot tartalmazza. Az eredményeik a
`DEVLOG.md`-ben vannak.
