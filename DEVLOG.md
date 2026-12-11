# DEVLOG – drone_rtos (BeágyII házi feladat)

ESP32 mini drón, FreeRTOS többtaszkos rendszer.

**Környezet:** ESP-IDF v6.1.1, VS Code ESP-IDF extension, macOS, port `/dev/cu.usbserial-110`
**Hardver:** ESP32-WROOM-32 (rev v1.1, 2 mag, 4 MB flash), MPU-9250/6500 SPI-n
(SCLK=IO18, MOSI=IO23, MISO=IO19, CS=IO5), 4 db coreless motor AO3416 MOSFET-tel (lábak még ismeretlenek).

---

## 2026-12-11 – 0. lépés: git repó inicializálása

**Módosított fájlok:** `.gitignore`, `.vscode/settings.json`, `DEVLOG.md` (új)

**Mit csinál a változás:**
- `git init`, első commit a `sample_project` template-ből létrehozott projekttel.
- `.gitignore` átírva: a `build/` és egyéb build termékek (`*.bin`, `*.elf`, `*.map`) kimaradnak.
  Az `sdkconfig` viszont **bekerül** a repóba, hogy a konfiguráció (flash méret, FreeRTOS
  beállítások) reprodukálható legyen. Kijavítva a template hibás, sor végi `#` megjegyzéses mintái is
  (gitignore-ban `#` csak sor elején számít megjegyzésnek).
- `.vscode/settings.json`: a port `/dev/tty.usbserial-110` helyett `/dev/cu.usbserial-110`.
  macOS-en a `cu.*` eszköz nem vár a DCD jelre, ezért ez a megfelelő flasheléshez és monitorhoz.

**Mérési eredmény:** –

---

## 2026-12-11 – 1. lépés: MPU WHO_AM_I kiolvasása SPI-n

**Módosított fájlok:** `main/mpu_spi.h` (új), `main/mpu_spi.c` (új), `main/main.c`,
`main/CMakeLists.txt`, `sdkconfig.defaults` (új), `sdkconfig` (új, generált)

**Mit csinál a változás:**
- `mpu_spi.c/.h`: külön SPI réteg az IMU-hoz, a későbbi IMU taszk is ezt használja.
  - Busz: `SPI3_HOST` (VSPI). Az IO18/23/19/5 ennek a natív IO_MUX lábai, így nem kell a GPIO mátrix.
  - 1 MHz, SPI mode 3 (CPOL=1, CPHA=1). Az MPU-9250/6500 a konfigurációs regisztereket max. 1 MHz-cel kezeli.
  - DMA nincs (2 bájtos tranzakciók), `spi_device_polling_transmit`. Ez rövid átvitelnél gyorsabb, mint
    a megszakításos sorba állítás.
  - Egy tranzakció 2 bájt full-duplex: `[0x80 | cím]` + dummy bájt, a második MISO bájt az adat.
- `main.c`: eszköz reset (`PWR_MGMT_1 = 0x80`), 100 ms várakozás, majd I2C interfész tiltása
  (`USER_CTRL.I2C_IF_DIS`), hogy a chip biztosan SPI módban maradjon. Utána 5× olvassa a `WHO_AM_I`
  (0x75) regisztert, és `esp_timer`-rel méri egy olvasás idejét.
- `sdkconfig.defaults`: flash méret 2 MB → **4 MB**, a valós WROOM-32 modulnak megfelelően.
- `main/CMakeLists.txt`: függőségek `esp_driver_spi` és `esp_timer`. IDF v6-ban már nincs összevont `driver` komponens.

**Mérési eredmény:**
```
I (229) mpu_spi: SPI3 kész: SCLK=18 MOSI=23 MISO=19 CS=5, 1000 kHz, mode 3
I (349) main: WHO_AM_I = 0x70 -> MPU-6500  (olvasás: 45 us)
I (849) main: WHO_AM_I = 0x70 -> MPU-6500  (olvasás: 41 us)
...  (5/5 olvasás 0x70)
```
- A chip **MPU-6500** (0x70), nem MPU-9250. Ebből következik, hogy **nincs magnetométer** (AK8963),
  csak 3 tengelyes gyorsulásmérő és giroszkóp van. A dőlésszöghöz (roll/pitch) ez elég, a yaw abszolút
  értékét viszont nem lehet mérni.
- Egy 1 bájtos regiszterolvasás kb. **41 µs**. Ebből 16 bit × 1 µs = 16 µs a buszon, a többi ≈25 µs a driver
  overhead. Az első olvasás 45 µs (cache bemelegedés).

---

## 2026-12-11 – 2. lépés: flash méret ellenőrzése

**Módosított fájlok:** `DEVLOG.md`

**Mit csinál a változás:** kódváltozás nincs, csak ellenőrzés. Az `sdkconfig.defaults` csak akkor
érvényesül, ha az `sdkconfig` újonnan generálódik. Itt ez teljesült: a template-ben nem volt `sdkconfig`,
és az `sdkconfig.defaults` már az `idf.py set-target esp32` előtt létezett. Ez a parancs generálta az
`sdkconfig`-ot. A 2 MB csak a Kconfig alapértéke lett volna.

**Mérési eredmény:**
- Boot log: `I (20) boot.esp32: SPI Flash Size : 4MB`
- `sdkconfig`: `CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y`, `CONFIG_ESPTOOLPY_FLASHSIZE="4MB"`
- Egyéb, a következő lépéshez fontos beállítások: `CONFIG_FREERTOS_HZ=100` (1 tick = 10 ms),
  két mag (`FREERTOS_UNICORE` nincs beállítva), `CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM=y`.

---

## 2026-12-11 – 3. lépés: két SPI device (1 MHz / 10 MHz), 14 bájtos burst olvasás

**Módosított fájlok:** `main/mpu_spi.h`, `main/mpu_spi.c`, `main/mpu6500.h` (új), `main/mpu6500.c` (új),
`main/main.c`, `main/CMakeLists.txt`

**Mit csinál a változás:**
- `mpu_spi`: ugyanazon a buszon két device handle van. **SLOW (1 MHz)** a konfigurációs regiszterekhez:
  az MPU ezeket max. 1 MHz-en kezeli. **FAST (10 MHz)** az adatregiszterekhez: ezek max. 20 MHz-en olvashatók.
- **Szoftveres CS:** két device nem kaphatja ugyanazt a `spics_io_num`-ot. A második `spi_bus_add_device`
  a GPIO mátrixban a saját CS jelére kötné át az IO5-öt, és az első device CS-e elveszne. Ezért mindkét device
  `spics_io_num = -1`, a CS-t `gpio_set_level` húzza a tranzakció köré. Következmény: az `mpu_spi`
  **nem szálbiztos**, init után csak az IMU taszk használhatja.
- **Dummy tranzakció CS=magas mellett az init végén:** így az SCLK nyugalmi szintje már mode 3 szerint magas,
  mire először lehúzzuk a CS-t.
- `mpu_read_burst()`: `[0x80|cím] + N dummy` bájt, az MPU automatikusan lépteti a címet.
- `mpu6500.c`: reset, I2C tiltás, WHO_AM_I ellenőrzés, **ébresztés** (`PWR_MGMT_1 = 0x01`; reset után
  SLEEP=1, ilyenkor az adatok 0-k), 1 kHz belső mintavétel, DLPF 41 Hz, ±4 g (8192 LSB/g),
  ±1000 °/s (32,8 LSB/°/s). `mpu6500_read_raw()`: 14 bájt 0x3B-től, big-endian → `int16_t`.
- `main.c`: ideiglenes benchmark, 1000 db 14 bájtos burst mindkét sebességgel, `esp_timer`-rel mérve.

**Mérési eredmény:**
```
I (553) main: 14 B burst @  1 MHz: átlag 150.3 us, min 150 us, max 159 us (n=1000)
I (553) main:   minta: acc=[127 -45 8342] temp=3504 gyro=[-7 33 -4]
I (593) main: 14 B burst @ 10 MHz: átlag 36.4 us, min 36 us, max 45 us (n=1000)
I (593) main:   minta: acc=[135 -42 8329] temp=3492 gyro=[-12 32 -1]
```
| SPI órajel | buszidő (15 B × 8 bit) | mért átlag | driver + CS overhead |
|-----------:|-----------------------:|-----------:|---------------------:|
| 1 MHz      | 120 µs                 | 150,3 µs   | ≈30 µs               |
| 10 MHz     | 12 µs                  | 36,4 µs    | ≈24 µs               |

- **4,1× gyorsulás.** 10 MHz-en már a szoftveres overhead dominál (`spi_device_polling_transmit` + CS GPIO),
  ezért 20 MHz-en legfeljebb ≈6 µs-ot nyernénk. Itt a 10 MHz jó kompromisszum.
- Az adatok értelmesek: `acc z ≈ 8340 LSB ≈ 1,02 g` (vízszintes asztalon), hőmérséklet
  3504/333,87 + 21 ≈ 31,5 °C, a giroszkóp nyugalomban ≈0 (kis offset).

---

## 2026-12-11 – 4. lépés: timer-vezérelt IMU taszk (500 Hz), queue, feldolgozó taszk, jitter mérés

**Módosított fájlok:** `main/imu_task.h` (új), `main/imu_task.c` (új), `main/proc_task.h` (új),
`main/proc_task.c` (új), `main/main.c`, `main/CMakeLists.txt`

**Miért timer?** `CONFIG_FREERTOS_HZ=100` mellett 1 tick 10 ms, így `vTaskDelayUntil`-lal 100 Hz a
maximum. Az MPU INT lába nincs bekötve, ezért hardveres timer adja az ütemet.

**Miért gptimer, és miért nem esp_timer?** Az esp_timer callback alapból (`ESP_TIMER_TASK` dispatch)
az `esp_timer` taszkban fut a Core 0-n. Ez taszkváltást és magok közötti értesítést jelentene minden tickben,
később Wi-Fi mellett még több jitterrel. A gptimer alarm callback közvetlenül **ISR-ben** fut. A timert
az IMU taszk hozza létre, így a megszakítás is a **Core 1-en** van foglalva, a taszk mellett.

**Architektúra:**
```
 gptimer ISR (Core 1, 2000 us)
     │ vTaskNotifyGiveFromISR  (+ ISR időbélyeg)
     ▼
 IMU taszk (Core 1, prio 20) ── 14 B burst @ 10 MHz ── imu_sample_t {t_us, raw} ──► queue (64)
     │ 1 s-os időzítési ablak → portMUX spinlockkal védett megosztott struct
     ▼
 Feldolgozó taszk (Core 0, prio 5): 100 ms-onként átlagol és kiír (10 Hz), 1 Hz-en kiírja a TIMING sort
```
- **IMU taszk:** `ulTaskNotifyTake(pdTRUE, ...)` → ébredés, időbélyeg (`esp_timer_get_time`), SPI olvasás,
  `xQueueSend(..., 0)`. Soha nem blokkol: ha tele a queue, eldobja a mintát és számolja (`drops`).
  Ha `ulTaskNotifyTake` 1-nél többet ad vissza, közben tick veszett el (`missed`).
- **Mért értékek ablakonként (500 periódus = 1 s):** periódus min/max/átlag; eltérés a 2000 µs-tól
  (előjeles min/max, átlagos |eltérés|, indulás óta legrosszabb); `late` = hány periódusnál |eltérés| > 2 µs;
  ISR → taszk ébredési latencia; SPI olvasási idő; `missed`/`drops`/`spierr` számlálók.
- **Szálbiztonság:** a statisztikát két mag éri el, ezért `portMUX` spinlock (`taskENTER_CRITICAL(&mux)`)
  védi, nem elég a taszkszintű felfüggesztés. Az IMU taszk nem ír soros portra, minden kiírás a
  feldolgozó taszkban történik.
- `main.c`: az SPI benchmark `RUN_SPI_BENCH` makróval kapcsolható maradt (alapból 0).

**Közbenső hiba és javítása:** az első futásban az első ablak `T min 422 us`, `worst 1578 us` értéket mutatott.
Ok: a timer az `ESP_LOGI("IMU taszk fut...")` *előtt* indult, a soros kiírás ≈1,6 ms-ra késleltette
az első mintát, és a következő periódus ennyivel rövidebb lett. Javítás: előbb log, utána `timer_start()`.

**Mérési eredmény** (500 Hz, 60 s, csak USB táp, Wi-Fi nincs):
```
I (406) imu: IMU taszk fut: core 1, prio 20, 500 Hz (2000 us)
I (506) proc: acc[g] +0.016 -0.007 +1.018 | gyro[dps]   -0.25   +1.00   -0.05 | 32.1 C | n=52
I (606) proc: acc[g] +0.016 -0.006 +1.017 | gyro[dps]   -0.27   +1.00   -0.06 | 32.1 C | n=50
... 1. ablak:
TIMING n=500 late 1 | T avg 1999.97 min 1984 max 2000 | dev min -16 max +0 avg|.| 0.03 worst 16 | lat avg 12.0 min 12 max 12 | read avg 37.0 max 37 | missed 0 drops 0 spierr 0 (us)
... 2–61. ablak (mind azonos):
TIMING n=500 late 0 | T avg 2000.00 min 2000 max 2000 | dev min +0 max +0 avg|.| 0.00 worst 16 | lat avg 12.0 min 12 max 12 | read avg 37.0 max 37 | missed 0 drops 0 spierr 0 (us)
```
| mennyiség                   | érték (állandósult állapot) |
|-----------------------------|-----------------------------|
| periódus (átlag / min / max) | 2000,00 / 2000 / 2000 µs   |
| eltérés 2000 µs-tól          | 0 µs (µs felbontás mellett) |
| legrosszabb eltérés (60 s)   | 16 µs, egyszer, az 1. másodpercben (indulási tranziens) |
| ISR → taszk latencia         | 12 µs (min = max)          |
| SPI 14 B burst @ 10 MHz      | 37 µs                       |
| elveszett tick / eldobott minta / SPI hiba | 0 / 0 / 0     |
| kiírás                       | 616 sor / 61,6 s = 10 Hz, 50 minta/átlag |

**Nyitott kérdés:** az első (még hibás indítású) futásban ≈11 s után a jitter ±1 µs-ról **±5–6 µs**-ra nőtt
(latencia max 12 → 17 µs), és a 30 s végéig ott maradt (átlagos |eltérés| 0,03 µs, tehát ritka események).
A javított 60 s-os futásban ez nem jelent meg. Az ok még nem ismert. Feltételezés: időnként egy másik
megszakítás (pl. FreeRTOS tick) ütközik a gptimer ISR-rel a Core 1-en, a kettő fázisa pedig indításonként
eltér. A `late` számláló ennek követésére került be. Hosszabb és nagyobb frekvenciás mérésekkel tovább kell vizsgálni.

**Megjegyzés:** az `esp_timer_get_time()` felbontása 1 µs, ezért az ennél kisebb jitter nem látszik.

---

## 2026-12-11 – 5. lépés: frekvencia-sweep (500 Hz – 4 kHz)

**Módosított fájlok:** `main/Kconfig.projbuild` (új), `main/imu_task.h`, `sdkconfig`

**Mit csinál a változás:**
- A mintavételi frekvencia Kconfig opció lett: `menuconfig` → *Drone RTOS* → `CONFIG_IMU_RATE_HZ`
  (100–8000, alapértelmezés 500). A sweephez így csak az `sdkconfig`-ot kell átírni, a kódot nem.
- Az `sdkconfig` a sweep után visszaállítva 500 Hz-re.

**Mérési módszer:** minden frekvencián build → flash → 62 s log. Az összesítés az 1 s-os TIMING
sorokból készült, az 1. ablakot (indulási tranziens) külön kezelve. A `late` jelentése: |periódus − névleges| > 2 µs.
Csak USB táp, Wi-Fi nincs, a feldolgozó taszk 10 Hz-en ír a soros portra.

**Mérési eredmény** (állandósult állapot = 2–61. ablak, 60 s):

| frekvencia | periódus | late (60 s) | late>0 ablakok | periódus min / max | eltérés min / max | átl. \|eltérés\| | ISR→taszk latencia min / átl / max | SPI olvasás átl / max | missed / drops / spierr |
|-----------:|---------:|------------:|------:|------------:|---------:|------:|----------------:|----------:|------:|
| 500 Hz     | 2000 µs  | **0**       | 0/60  | 2000 / 2000 | 0 / 0    | 0,000 | 12 / 12,0 / 12  | 37 / 37   | 0/0/0 |
| 1 kHz      | 1000 µs  | **11 967**  | 60/60 | 988 / 1009  | −12 / +9 | 0,602 | 11 / 12,0 / 23  | 37 / 38   | 0/0/0 |
| 2 kHz      | 500 µs   | **0**       | 0/60  | 499 / 501   | −1 / +1  | 0,000 | 12 / 12,0 / 13  | 36 / 37   | 0/0/0 |
| 4 kHz      | 250 µs   | **24**      | 18/60 | 240 / 258   | −10 / +8 | 0,000 | 11 / 11,0 / 21  | 37 / 46   | 0/0/0 |

Az 1. ablakban (indulás) minden frekvencián volt 1–2 `late` (−11…−16 µs). 1 kHz-en ez 201 volt, ugyanaz a jelenség.

**Értékelés:**
- **4 kHz-ig nincs tickvesztés és mintaeldobás.** Egy ciklus kb. 12 µs latencia + 37 µs SPI = ≈50 µs,
  ez 4 kHz-en (250 µs) is csak ≈20% Core 1 terhelés. A szenzor belső adatfrissítése viszont 1 kHz
  (DLPF 41 Hz mellett), ezért 1 kHz fölött ugyanazt a mintát olvassuk többször. A 2–4 kHz csak az
  időzítési rendszer terhelhetőségét mutatja, a szabályozásnak nem ad új adatot.
- **Az 1 kHz a legrosszabb, nem a 4 kHz.** Az átlagos periódus pontos (1000,000 µs), de másodpercenként
  ≈200 periódus ±9–12 µs-ot ugrik. Hipotézis: a **FreeRTOS tick (100 Hz) ütközik a Core 1-en a gptimer
  megszakítással**. 1 kHz-en minden 10. minta esik egy tickre, és egy ütközés két periódust ront el
  (egy hosszú, egy rövid): 100 × 2 = 200 late/s ≈ 12 000 / 60 s. A mért 11 967 ezzel egyezik. A latencia
  max is 12 → 23 µs-ra nő, tehát a taszk ≈11 µs-ot késik, ennyi lehet a tick ISR futásideje. Hogy ütköznek-e,
  az a timer indításkori fázisán múlik a tickhez képest: 500 Hz-en és 2 kHz-en ebben a futásban nem esett egybe.
  Ez megmagyarázná a 4. lépésben 500 Hz-en egyszer látott ±5–6 µs-ot is. Igazolás: 7. lépés.
- A 4 kHz-es 24 ritka esemény más jellegű (szórványos, kb. 0,4/s), ezt is a 7. lépés vizsgálja.

---

## 2026-12-11 – 6. lépés: heartbeat LED taszk (GPIO2)

**Módosított fájlok:** `main/led_task.h` (új), `main/led_task.c` (új), `main/imu_task.h`, `main/imu_task.c`,
`main/main.c`, `main/CMakeLists.txt`

**Mit csinál a változás:**
- `imu_health_get()`: az IMU taszk minden ciklus végén frissíti az **indulás óta összesített** számlálókat
  (sikeres minták, late, missed, drops, spierr). Ezeket portMUX spinlock védi, mert a LED taszk a másik
  magról olvassa. A frissítés az időzítésmérés *után* történik, így a mért periódust nem befolyásolja.
- **LED taszk** (Core 0, prio 1, a legalacsonyabb az IDLE fölött), `vTaskDelayUntil`, 100 ms-os lépésekben:
  - **lassú villogás, 1 Hz** (500 ms be / 500 ms ki): normál működés;
  - **gyors villogás, 5 Hz** (100 ms be / 100 ms ki): hiba. Hiba, ha az elmúlt 1 s-ban nőtt a late / drops /
    spierr / missed számláló, vagy egyetlen minta sem jött (leállt az IMU). A gyors villogás az utolsó hiba után
    még **3 s-ig** marad, hogy egy rövid hiba is látható legyen.
  - Átváltáskor log üzenet jelzi, melyik számláló nőtt.
- **2 s türelmi idő** induláskor. Az első periódusban minden boot után van 1 `late` (−11…−17 µs, lásd
  5. lépés). Ennek valószínű oka, hogy az IMU ciklus kódja először még flashből fut (cache miss), ez
  nem valódi hiba. Türelmi idő nélkül minden boot után 3 s gyors villogás lenne.
- A GPIO2 strapping láb (boot alatt nem lehet magas a letöltő módhoz). Boot után kimenetként szabadon
  használható, a DevKit kék LED-je is ezen van.

**Mérési eredmény / teszt:**
- Normál futás (500 Hz, ≈12 s): nincs `led:` üzenet, `late 0`, a LED 1 Hz-en villog.
- **Hibamód teszt ideiglenes hibainjektálással** (nincs commitolva): 10 s-onként egy mintánál 50 µs
  busy-wait (`esp_rom_delay_us`) az ébredés után:
  ```
  W (6407) led: HIBA -> gyors villogás (1 s alatt: late +2, drops +0, spierr +0, missed +0, minták 500)
  I (9407) led: 3 s hibamentes -> lassú villogás
  W (16407) led: HIBA -> gyors villogás (1 s alatt: late +2, drops +0, spierr +0, missed +0, minták 500)
  I (19407) led: 3 s hibamentes -> lassú villogás
  ```
  Egy késleltetett minta 2 late periódust ad (egy hosszú, utána egy rövid), ahogy vártuk.
- **Megfigyelés a 7. lépéshez:** a LED kód hozzáadása után az **1 kHz-es** futás is tiszta lett
  (late 0, 12 s), és a 4 kHz-es is (40 s), szemben az 5. lépés 11 967, illetve 24 eseményével. A kód
  megváltozott, így a boot időzítése, és vele a timer fázisa a tickhez képest is. Ez a fázisütközés
  hipotézist erősíti.

---

## 2026-12-11 – 7. lépés: jitter-vizsgálat (diagnosztikai kód, lezárva)

**Módosított fájlok:** `main/imu_task.c/.h`, `main/proc_task.c`, `main/sysmon.c/.h` (új), `main/main.c`,
`main/CMakeLists.txt`, `main/Kconfig.projbuild`, `sdkconfig`, `sdkconfig.defaults`

> Ez a commit a **diagnosztikai állapotot** rögzíti, hogy a mérőeszköz visszakereshető legyen a historyban.
> A következő commit (8. lépés) kitakarítja.

**Diagnosztikai eszközök:**
- **Tick fázis mérése a gptimer ISR-ben:** az ESP32-n a FreeRTOS tick a CPU `CCOMPARE0` regiszterével
  megy (`CONFIG_FREERTOS_SYSTICK_USES_CCOUNT`, `CORETIMER_0`), osztó 160 MHz / 100 Hz = 1 600 000 ciklus.
  Az ISR kiolvassa a `CCOUNT`-ot és a `CCOMPARE0`-t. Ebből kiderül, hány µs-ra van az ISR a Core 1 tickjétől
  (előjelesen), és hogy épp függőben van-e egy tick. A tick ISR a következő összehasonlító értéket a régi
  értékből számolja, ezért a fázis nem csúszik: ha egyszer ütközik a gptimerrel, akkor folyamatosan.
- **LATE esemény napló:** late periódusonként egy rekord (idő, eltérés, latencia, tick fázis az aktuális és az
  előző mintánál) egy queue-ba. A `sysmon` taszk írja ki, legfeljebb 10 sort másodpercenként.
- **`sysmon` taszk** (Core 0, prio 3): `esp_intr_dump()` egyszer, és 10 s-onként `uxTaskGetSystemState`
  taszklista (mag, prioritás, CPU%, stack HWM). Ehhez bekapcsolva: `FREERTOS_USE_TRACE_FACILITY`,
  `FREERTOS_GENERATE_RUN_TIME_STATS`.
- **`CONFIG_IMU_TICK_ALIGN_DIAG` + `_OFFSET_US`:** a gptimer indítása a Core 1 tickjéhez igazítva (busy-wait
  a `CCOMPARE0` alapján), adott eltolással. Ezzel szándékosan elő lehet idézni az ütközést, vagy el lehet kerülni.

**Mi fut a Core 1-en** (`esp_intr_dump` + taszklista, 500 Hz):
- Megszakítások: `FROM_CPU1` (magok közötti yield/IPC), `TG0_T0_LEVEL` (a mi gptimerünk), és a 6-os belső
  timer (FreeRTOS tick, a dumpban "Reserved"). **Mind level 1**, tehát nem szakíthatják meg egymást.
  Az SPI3 megszakítás a Core 0-n van (polling módban nem is használjuk).
- Taszkok a Core 1-en: `ipc1` (prio 24, 0,00%), `imu` (prio 20, **3,45%**), `IDLE1` (96,55%).
  Core 0: `proc` 3,67%, `sysmon` 0,7–1%, `led` 0,02%, `IDLE0` ≈95,5%.
- A `Tmr Svc` taszk nem jelenik meg (a FreeRTOS szoftveres timerek nincsenek használatban).

**1. kísérlet: fázis-sweep 1 kHz-en** (timer indítás a tickhez igazítva; 14 s/pont; 2–11. ablak):

| ISR fázisa a Core 1 tickhez | late / s | eltérés (ütközésnél) | ISR→taszk latencia max |
|---------------------------:|---------:|---------------------:|-----------------------:|
| −25 µs                      | 0        | –                    | 13 µs                  |
| −15 µs                      | 0        | –                    | 13 µs                  |
| −10 / −9 µs                 | **200**  | ±6 µs                | 20 µs                  |
| −5 / −4 µs                  | **200**  | ±5–6 µs              | 19 µs                  |
| 0 µs                        | **200**  | ±3 µs                | 16 µs                  |
| +7 µs                       | **199**  | ±2–3 µs              | 15 µs                  |
| +15 µs                      | 0–17 (szórványos) | ±5 µs       | 13–15 µs               |
| +31 µs (offset 0)           | 0        | –                    | 13 µs                  |
| (nem igazított, 500 Hz: −244 µs) | 0   | –                    | 13 µs                  |

Példa (cél −5 µs): `LATE dev=+6 us | now: tick -10 us lat 19 | prev: tick -1010 us lat 13`, utána
`dev=-6 us`. Egy ütközés két late periódust ad (egy hosszú, egy rövid).

**Következtetés – a ±5–6 µs-os jitter oka:** a **FreeRTOS tick ISR ütközik a gptimer ISR-rel a Core 1-en**
(mindkettő level 1). Ha a gptimer ISR ≈10 µs-mal a tick előtt és ≈10 µs-mal utána közé esik, a tick ISR
közbeékelődik. Vagy a taszk ébredése csúszik (latencia 13 → 16–20 µs), vagy +15…+20 µs-nál maga a gptimer
ISR vár a még futó tick ISR-re. 1 kHz-en minden 10. minta esik a tickre: 100 ütközés/s × 2 = **200 late/s**.
Ez pontosan egyezik az 5. lépés 1 kHz-es 11 967 / 60 s értékével. Hogy ütköznek-e, az a timer indításkori
fázisán múlik, ami a boot időzítésétől és így a kódtól függ. Ezért tűnt el a hiba a 6. lépés
kódváltozása után.

**2. megfigyelés – observer effect, a Core 0 kernelhívásai késleltetik a Core 1-et:**

| esemény a Core 0-n             | IMU periódus eltérés | ISR→taszk latencia |
|--------------------------------|---------------------:|-------------------:|
| `esp_intr_dump()`              | +872 µs              | 885 µs             |
| `uxTaskGetSystemState()` (10 s-onként) | +239…+282 µs | 252–295 µs         |

A gptimer ISR időben fut (az ISR időbélyege pontos), de a `vTaskNotifyGiveFromISR`-nek a `xKernelLock`
spinlock kell. A `uxTaskGetSystemState` ezt a teljes taszklista bejárása alatt tartja
(`prvENTER_CRITICAL_OR_SUSPEND_ALL`, tasks.c), így a Core 1 ISR addig pörög. **Ez a valódi kockázat**, sokkal
nagyobb, mint a tick-jitter. A későbbi CPU-statisztika lépésnél figyelni kell rá: ritka lekérdezés kell, és
közben a LED/felügyelet ne jelezzen hibát.

**Értékelés / döntés:** a tick-ütközés okozta ±3–6 µs a 2000 µs-os periódus **≈0,3%-a**, ez **elhanyagolható**,
ezért nem javítjuk. Ha később mégis kellene: a timer indítását a tick fázisához igazítva, fél periódussal
eltolva (pl. tick + P/2) az ütközés teljesen elkerülhető, mert a periódus osztója a 10 ms-nak. Ezt az 1. kísérlet
igazolja (−25 µs és +31 µs: 0 late).

**Egyéb megfigyelés:** egyszer flashelés után a lap boot-hurokba került (`esp_image: invalid segment length
0xffffffff`), pedig az esptool `Hash of data verified`-et írt. Újraflashelés megoldotta. Az ok nem ismert
(esetleg az esptool „fast reflashing” módja). A mérőszkript ezért flashelés után ellenőrzi a boot logot.

---

## 2026-12-11 – 8. lépés: diagnosztika kitakarítása, 500 Hz visszaállítva

**Módosított fájlok:** `main/imu_task.c/.h`, `main/proc_task.c`, `main/main.c`, `main/CMakeLists.txt`,
`main/Kconfig.projbuild`, `sdkconfig`, `sdkconfig.defaults`; törölve: `main/sysmon.c/.h`

**Mit csinál a változás:** a `main/`, az `sdkconfig` és az `sdkconfig.defaults` visszaállt a 6. lépés
(heartbeat LED, `73f7336`) állapotára. Ez óta minden kódváltozás diagnosztikai volt. Eltávolítva:
- a tick fázis mérés (CCOUNT/CCOMPARE0) és a `tick near` mező a TIMING sorból;
- a LATE esemény queue (`imu_late_event_t`); az `imu_task_start()` ismét egyparaméteres;
- a `sysmon` taszk (esp_intr_dump, uxTaskGetSystemState). Az ok: a 7. lépés szerint 10 s-onként
  250–300 µs-os kiugrást okozott a Core 1-en, ami a LED-et is hibamódba vitte volna;
- a `CONFIG_IMU_TICK_ALIGN_DIAG` / `_OFFSET_US` Kconfig opciók;
- `FREERTOS_USE_TRACE_FACILITY` és `GENERATE_RUN_TIME_STATS`: a futásidő-számlálás minden kontextusváltásnál
  pluszmunka. A CPU-statisztika lépésben, a 7. lépés tanulságaival együtt kerül vissza.

A diagnosztikai kód a `3dd02c5` commitban visszakereshető.

Megmarad: `CONFIG_IMU_RATE_HZ` (500 Hz), az 1 s-os TIMING statisztika `late` számlálóval, `imu_health_get()`, LED taszk.

**Mérési eredmény** (ellenőrző futás, 500 Hz, 30 s):
- periódus 2000 / 2000 / 2000 µs, eltérés 0 µs, `late 0`. Ez alól csak az 1. ablak indulási
  tranziense kivétel (−16 µs, a LED türelmi ideje alatt).
- ISR→taszk latencia 12 µs, SPI olvasás 37 µs, missed / drops / spierr = 0 / 0 / 0, nincs `led:` hibaüzenet.

**Nyitott probléma – időszakos flash hiba:** a nap során háromszor fordult elő, hogy flashelés után a
bootloader törölt területet olvasott (`invalid segment length 0xffffffff`, egyszer `invalid magic byte`),
pedig az esptool MD5 visszaolvasása (`Hash of data verified`) sikeres volt. `idf.py flash --all`
(fast reflash nélkül) mellett is előfordult, tehát nem a fast reflash okozza. Az újraflashelés minden
esetben megoldotta. Lehetséges okok, egyik sincs igazolva: USB táp / flash írási margin, vagy a reset
szekvencia. Teendő: ha megismétlődik, `esptool verify-flash` a boot hiba *után*, hogy kiderüljön, tényleg
megváltozott-e a flash tartalma.

---

## 2026-12-11 – 9. lépés: dőlésszög-becslés (giroszkóp kalibráció + komplementer szűrő)

**Módosított fájlok:** `main/attitude.h` (új), `main/attitude.c` (új), `main/proc_task.c`, `main/CMakeLists.txt`

**Mit csinál a változás:**
- `attitude.c`: tiszta számítás FreeRTOS nélkül, így a későbbi Wi-Fi telemetria is használhatja.
  - **Giroszkóp nullpont-kalibráció:** átlag és szórás tengelyenként, egész összegekből (`int64`).
    Ha bármelyik tengely szórása > 0,5 °/s, a lap mozgott: legfeljebb 3 próba, utána figyelmeztetéssel elfogadja.
  - **Komplementer szűrő** minden mintára (500 Hz), az MPU saját tengelyeiben:
    `roll_acc = atan2(ay, az)`, `pitch_acc = atan2(-ax, sqrt(ay² + az²))`,
    `szög = α·(szög + ω·dt) + (1−α)·szög_acc`, α = 0,98; ω = gx (roll), gy (pitch), bias levonva.
    A `dt` a minták időbélyegéből jön. Ha az első minta után vagy 20 ms-nál nagyobb rés van, a szög gyorsulásból újraindul.
  - Csak `float` függvények (`atan2f`, `sqrtf`, `f` konstansok): az ESP32 FPU egyszeres pontosságú,
    a `double` szoftveresen futna.
  - Korlátok: kis szögű közelítés (a ráták nincsenek Euler-szögsebességre transzformálva), pitch ±90°-nál
    a roll határozatlan, roll ±180°-nál nincs átfordulás-kezelés.
- `proc_task.c`: induláskor 2 s kalibráció (1000 minta), utána minden mintára `attitude_update()`.
  - A feldolgozási időt a **CPU ciklusszámláló** méri (`esp_cpu_get_cycle_count`, 1/160 µs felbontás).
  - Kiírás 10 Hz-en: roll, pitch fokban, összehasonlításként a csak gyorsulásból számolt szöggel.
    1 Hz-en a TIMING sor mellett `PROC` sor jön (szűrő idő átlag/max).

**Mérési eredmény** (500 Hz, nyugalomban, vízszintes asztalon, 60 s):
```
I (2418) proc: Gyro offset [dps]: x -0.239  y +1.012  z -0.081 | zaj szórás [dps]: 0.053 0.053 0.060
I (2418) proc: roll   -0.19  pitch   -0.66 deg  (csak acc:   -0.19   -0.66)
I (4428) proc: PROC n=500 | szűrő idő avg 6.01 max 6.05 us
```
| mennyiség | érték |
|---|---|
| gyro offset x / y / z | −0,239 / **+1,012** / −0,081 °/s (1. próbára sikeres) |
| gyro zaj szórása (41 Hz DLPF) | 0,053 / 0,053 / 0,060 °/s (adatlap: 0,01 °/s/√Hz × √41 ≈ 0,064) |
| **szűrő idő / minta** | **átlag 6,01 µs, max 6,05 µs** (az 1. hívás 168 µs, a 2. ablak max 13,9 µs: cache feltöltés) |
| Core 0 terhelés a szűrőtől | 6 µs × 500 Hz = 0,3% |
| roll szűrt / csak acc: átlag, szórás | −0,252°, **0,014°** / −0,251°, 0,063° |
| pitch szűrt / csak acc: átlag, szórás | −0,626°, **0,015°** / −0,627°, 0,065° |
| sodródás 60 s alatt (utolsó − első 10 s átlaga) | roll −0,003°, pitch +0,013° |
| IMU időzítés közben | late 0, latencia 12 µs, missed/drops/spierr 0/0/0 |

**Értékelés:**
- A szűrő kb. **4,5× csökkenti a zajt** a csak gyorsulásos szöghöz képest, és nem sodródik.
- **Az α jelentése a mintavételtől függ:** τ = α·dt/(1−α), ami 500 Hz-en α = 0,98-cal **≈ 0,1 s**. Ennél lassabb
  folyamatoknál már a gyorsulásmérő dominál, így repülés közben (motorrezgés, gyorsulás) a szög rezgésérzékeny
  lehet. α = 0,996 adna τ ≈ 0,5 s-ot, ami 100 Hz-en α = 0,98-nak felel meg. A motorok bekapcsolásakor újra
  kell hangolni.
- A kalibráció hatása itt kicsi: a megmaradó bias-hiba ≈ bias × τ = 1 °/s × 0,1 s ≈ 0,1° lenne. Nagyobb
  τ mellett arányosan nő (τ = 0,5 s-nál ≈0,5°), ezért a kalibráció ott már fontos.
- **Dinamikus teszt még hiányzik:** a lapot kézzel megdöntve ellenőrizni kell az előjeleket és a követést
  (roll: x tengely körül, pitch: y tengely körül).

**Flash-hiba vizsgálat** (a feladat szerint: segít-e az alacsonyabb baud rate):
- Az `idf.py` alapértelmezett baud rate-je **460800** (`serial_ext.py`), a korábbi hibák ezen jöttek elő.
- A lépés elején a hiba újra előjött. **A 115200-as újraflashelés akkor nem segített** (a boot ugyanúgy hibás
  maradt). A `read-flash` 115200-zal az alkalmazás területén csupa `0xFF`-et (0x10000–0x1FFFF) és `0x00`-t
  talált. A törlés megtörtént, az írás nem. A 460800-as `read-flash` maga is elbukott
  (`Corrupt data, expected 0x1000 bytes but received 0xfba`): **a soros kapcsolat időnként bájtokat veszít**.
- **A korábbi „Hash of data verified, mégsem bootol” megfigyelés a mérőszkriptem hibája volt.** A
  `grep -q 'Hash of data verified'` már a bootloader vagy a partíciós tábla ellenőrzésére is teljesül, így az
  alkalmazás írásának megszakadása nem derült ki. Javítva: 3/3 „verified” + nincs `error/fatal/corrupt` a
  kimenetben + boot ellenőrzés, és a flash log mentve marad.
- Kontrollált teszt (esptool, teljes kimenet + boot ellenőrzés): **460800: 5/5 sikeres (≈5 s), 115200: 5/5 sikeres
  (≈14 s)**. Ekkor a hiba nem jött elő, tehát időszakos, és a baud rate csökkentésének hatása ebből nem igazolható.
- USB–soros átalakító: **CH340** (VID 0x1A86, PID 0x7523). Gyanú: a CH340 / USB kábel / hub időnként hibázik.
  Teendő, ha újra előjön: másik USB kábel vagy közvetlen port (hub nélkül), és a hibás flash log megtartása.

---

## 2026-12-11 – 10. lépés: Wi-Fi telemetria (SoftAP + UDP) és a Wi-Fi hatása az IMU időzítésére

**Módosított fájlok:** `main/telemetry.h` (új), `main/telemetry.c` (új), `main/proc_task.c`, `main/main.c`,
`main/CMakeLists.txt`, `main/Kconfig.projbuild`, `sdkconfig`, `sdkconfig.defaults`,
`tools/telemetry_plot.py` (új), `tools/requirements.txt` (új)

**Mit csinál a változás:**
- **SoftAP:** a drón saját Wi-Fi hálózatot hoz létre (bemutatón eduroam nélkül is működik).
  - `menuconfig` → *Drone RTOS* → *Telemetria*: `TELEM_ENABLE`, SSID (`drone_rtos`), jelszó (`drone1234`, WPA2,
    üres = nyílt), csatorna (6), UDP port (5005), küldési frekvencia (50 Hz).
  - A drón IP címe 192.168.4.1, a laptop DHCP-vel kap címet (192.168.4.x).
- **Adatút:** a feldolgozó taszk két egyelemes „postaládába” ír (`xQueueOverwrite`): a legfrissebb szöget
  mintánként (500 Hz), az állapotot (IMU időzítés + szűrő idő) 1 Hz-en. A telemetria taszk (Core 0, prio 4, a
  feldolgozó alatt) 50 Hz-en `xQueuePeek`-kel olvas. **A feldolgozó soha nem vár a hálózatra**, és a telemetria
  mindig a legfrissebb értéket küldi, nem egy régi sort.
- **UDP protokoll:**
  - **Feliratkozás:** a laptop scriptje másodpercenként `HELLO` csomagot küld a 192.168.4.1:5005-re, a drón
    a küldő címére válaszol unicast UDP-vel. 3 s HELLO nélkül, vagy ha nincs Wi-Fi kliens, szünetelteti a küldést.
  - **Miért nem broadcast:** Wi-Fi-n a broadcast a legalacsonyabb sebességen, nyugtázás nélkül megy, és így a
    laptop IP-jét sem kell előre tudni.
  - **Csomagok** (JSON szöveg, `nc -ul 5005`-tel is olvasható):
    `{"ty":"att","seq","t_us","roll","pitch"}` 50 Hz és `{"ty":"tim",...}` 1 Hz.
    A sorszám (`seq`) a vesztésméréshez kell.
  - Küldés `MSG_DONTWAIT`-tel; a hibákat számoljuk (`tx_err`), soha nem blokkolunk.
- **Hibatűrés:** a Wi-Fi a telemetria taszkban indul, *az IMU után*. Ha a Wi-Fi vagy a socket indítása
  nem sikerül, a taszk naplóz és kilép (`vTaskDelete`), az IMU, a szűrő, a soros kiírás és a LED fut tovább.
  `TELEM_ENABLE=n` esetén a Wi-Fi kód be sem linkelődik.
- **Minden hálózati taszk a Core 0-n:**
  - Az lwIP `tcpip` taszknak alapból **nem volt affinitása** (`NO_AFFINITY`, a Core 1-en is futhatott volna).
    Most `CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU0=y`.
  - A Wi-Fi driver taszk (`ESP_WIFI_TASK_PINNED_TO_CORE_0`) és a `sys_evt` alapból a Core 0-n van. A Wi-Fi
    megszakítás a hívó magján foglalódik: az `esp_wifi_init` a telemetria taszkban, a Core 0-n fut.
  - Induláskor ellenőrizve és logolva: `Taszk affinitás (mag): wifi=0 tcpip=0 sys_evt=0 telem=0`.
- `esp_wifi_set_storage(WIFI_STORAGE_RAM)`: a Wi-Fi konfiguráció ne íródjon flashre. Flash írás alatt
  mindkét mag cache-e tiltva van, ez az IMU-t is megakasztaná.
- **IMU queue 64 → 256 elem (512 ms):** a Wi-Fi indítása (PHY kalibráció, NVS) a mérés szerint ≈260 ms-ra kiszorította a
  feldolgozó taszkot a Core 0-ról. 64 elemnél ez **68 eldobott mintát** okozott, 256-nál 0-t.
- `tools/telemetry_plot.py`: UDP fogadás + élő matplotlib grafikon (roll/pitch, utolsó 10 s), UDP sebesség,
  csomagvesztés %, IMU időzítés. Opciók: `--log x.jsonl` (minden csomag mentése), `--no-plot`, `--duration`, `--png`.
  Telepítés: `python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt`.
- Az alkalmazás mérete 0xcb250 (832 KB), az 1 MB-os factory partíció 21%-a szabad.
  Később nagyobb partíció kellhet (`PARTITION_TABLE_SINGLE_APP_LARGE`).

**Teszt:**
- A SoftAP elindul: `SoftAP fut: SSID "drone_rtos", csatorna 6, WPA2, IP 192.168.4.1, UDP port 5005` (1,1 s-nál).
- A Python script egy ál-drónnal tesztelve (localhost, a firmware JSON formátumával): feliratkozás, fogadás,
  grafikon és PNG mentés működik, és egy szándékosan elhagyott csomagot helyesen vesztésnek számolt (0,49%).
- **A valós Wi-Fi-s UDP kapcsolat még nincs tesztelve:** a fejlesztő gép nem válthat a drón hálózatára
  (elveszne az internetkapcsolat). A „kliens csatlakozva” mérés (C) a bemutató laptopon fut, lásd lent.

**Mérési eredmény – a Wi-Fi hatása az IMU időzítésére a Core 1-en** (500 Hz, nyugalomban, 2–60. ablak = 59 s):

| mennyiség | A: Wi-Fi KI (`TELEM_ENABLE=n`) | B: Wi-Fi BE, SoftAP, nincs kliens |
|---|---|---|
| periódus min / max | 1999 / 2001 µs | 1977 / 2022 µs |
| eltérés a 2000 µs-tól min / max | −1 / +1 µs | **−23 / +22 µs** |
| átlagos \|eltérés\| | 0,000 µs | 0,051 µs |
| late (\|eltérés\| > 2 µs) | **0** / 59 s | **145** / 59 s (41/59 ablakban) |
| ISR → taszk latencia min / átl / max | 11 / 11,0 / 12 µs | 12 / 12,0 / **35** µs |
| SPI olvasás átl / max | 39,0 / 41 µs | **52,0** / 69 µs |
| szűrő idő átl / max (Core 0) | 6,01 / 6,01 µs | 8,0–8,5 / 69,5 µs |
| missed / drops / spierr | 0 / 0 / 0 | 0 / 0 / 0 (64-es queue-val: 68 drops az indításkor) |
| indítási kiugrás a Core 1-en | – | worst 85 µs (Wi-Fi init alatt) |

**Értékelés:**
- **A Wi-Fi mérhetően, de kis mértékben rontja az IMU időzítést a Core 1-en**, pedig minden Wi-Fi taszk és
  megszakítás a Core 0-n van. Nyugalmi állapotban (csak beacon, 10 Hz) ≈2,5 late/s, a legnagyobb eltérés
  ±23 µs, ami a 2000 µs-os periódus **≈1,2%-a**. Tickvesztés és mintaeldobás nincs.
- A legvalószínűbb csatolási útvonal a két mag közös erőforrása, ahogy a 7. lépésben láttuk:
  `xKernelLock` / queue spinlockok a Wi-Fi és lwIP kernelhívásainál, valamint a közös flash cache busz és
  memóriabusz. Ezt itt nem bontottuk tovább.
- **Az SPI olvasás állandóan +13 µs-mal (39 → 52 µs) lassabb** Wi-Fi mellett. Ez nem alkalmi kiugrás, hanem minden
  mintánál jelentkezik. Hipotézis: az IMU olvasási kód (spi_master driver, GPIO) flashből fut a Core 1-en, és a
  Core 0 Wi-Fi kódja miatt több a cache-miss vagy foglalt a közös flash/APB busz. Ellenőrizhető az olvasási út
  IRAM-ba tételével (`CONFIG_SPI_MASTER_IN_IRAM` + `IRAM_ATTR`). Ez még nincs elvégezve.
- **A LED hibakritériuma (`late > 0`) Wi-Fi mellett túl szigorú:** a 2 µs-os küszöb miatt a LED szinte
  folyamatosan hibát jelez. Döntés szükséges: pl. a LED csak 100 µs fölötti eltérésre vagy tickvesztésre,
  eldobásra, SPI hibára jelezzen.

**Még elvégzendő – C mérés (kliens csatlakozva, 50 Hz UDP):**
1. A bemutató laptopot csatlakoztatni kell a `drone_rtos` hálózathoz (jelszó: `drone1234`).
2. `.venv/bin/python tools/telemetry_plot.py --log tools/meres_C.jsonl`, legalább 60 s, közben a lapot megdönteni.
3. A JSONL-ből: UDP sebesség, csomagvesztés, és az 1 Hz-es `tim` csomagokból ugyanez a táblázat C oszlopként.

---

## 2026-12-11 – 11. lépés: LED hibaküszöb 100 µs-ra

**Módosított fájlok:** `main/imu_task.h`, `main/imu_task.c`, `main/led_task.h`, `main/led_task.c`

**Mit csinál a változás:**
- Új összesített számláló: `imu_health_t.late_fault` = azon periódusok száma, ahol |eltérés| > `IMU_FAULT_DEV_US` (100 µs,
  a 2000 µs-os periódus 5%-a).
- A LED innentől **csak** akkor jelez hibát (gyors villogás), ha 1 s alatt volt 100 µs-nál nagyobb eltérés, elveszett
  tick, eldobott minta, SPI hiba, vagy egyetlen minta sem jött.
- A 2 µs-os `late` számláló változatlanul megmarad a TIMING sorban és a telemetriában, a finom jitter-statisztikához.

**Miért:** Wi-Fi mellett az ablakok 41/59-ében volt 2 µs-nál nagyobb eltérés (max ±23 µs, 10. lépés), így a LED
szinte folyamatosan hibát jelzett volna. A 100 µs a mért Wi-Fi-s legrosszabb értéknél (23 µs, indításkor 85 µs)
nagyobb, de egy valódi zavart (pl. a 7. lépésben mért 250–880 µs-os kernel lock blokkolás) még jelez.

**Mérési eredmény:** a C mérés (12. lépés) alatt nem flasheltünk, a hardveres teszt utána következett:
- **Normál futás, Wi-Fi BE** (SoftAP, kliens nincs), 40 s: 136 late (> 2 µs, max ±23 µs), de **egyetlen
  `led:` hibaüzenet sem**, a LED végig lassan (1 Hz) villog.
- **Ideiglenes hibainjektálás** (nem commitolva): 10 s-onként egy mintánál 150 µs, ettől 5 s-mal eltolva egy
  mintánál 50 µs busy-wait az ébredés után, 30 s:
  ```
  W (5671) led: HIBA -> gyors villogás (1 s alatt: eltérés>100us +2, drops +0, spierr +0, missed +0, minták 500)
  I (8671) led: 3 s hibamentes -> lassú villogás
  W (15671) led: HIBA -> ...   W (25671) led: HIBA -> ...
  ```
  Mindhárom 150 µs-os esemény hibát jelzett (2 periódus > 100 µs: egy hosszú, egy rövid). A három 50 µs-os
  esemény (a TIMING-ben `dev ±50` ablakok) **nem** váltott ki hibát. Ez a vártnak megfelelő viselkedés.
- Utána a tiszta firmware visszaflashelve és ellenőrizve: nincs `led:` üzenet, missed/drops/spierr 0/0/0.

---

## 2026-12-11 – 12. lépés: C mérés (laptop csatlakozva, 50 Hz UDP) és a roll-áthallás elemzése

**Módosított fájlok:** `DEVLOG.md`, `tools/meres_C.jsonl` (új, a mérés nyers adatai, 680 KB)

**Mérés:** a laptop a `drone_rtos` SoftAP-hoz csatlakozott, `tools/telemetry_plot.py --log tools/meres_C.jsonl`,
127 s. Közben a lapot kézzel döntöttük: előre-hátra (pitch), majd jobbra-balra (roll). A firmware: `a35e37a`.

**Mérési eredmény – Wi-Fi hatása az IMU időzítésére a Core 1-en** (500 Hz; A és B: 10. lépés, C: 127 ablak × 1 s):

| mennyiség | A: Wi-Fi KI | B: Wi-Fi BE, nincs kliens | C: kliens + 50 Hz UDP |
|---|---|---|---|
| periódus min / max | 1999 / 2001 µs | 1977 / 2022 µs | 1952 / 2050 µs |
| eltérés min / max | −1 / +1 µs | −23 / +22 µs | **−48 / +50 µs** (2,5%) |
| átlagos \|eltérés\| | 0,000 µs | 0,051 µs | 0,559 µs |
| late (> 2 µs) | 0 /s | 2,5 /s | **21,5 /s** (2–50 /s) |
| > 100 µs eltérés (új LED-küszöb) | 0 | 0 | **0** |
| ISR → taszk latencia átl / max | 11,0 / 12 µs | 12,0 / 35 µs | 12,3 / 62 µs |
| SPI olvasás átl / max | 39,0 / 41 µs | 52,0 / 69 µs | 53,3 / 69 µs |
| szűrő idő átl (Core 0)* | 6,0 µs | 8,0–8,5 µs | 21,1 µs (8–31) |
| szűrő idő max (Core 0)* | 6 µs | 70 µs | medián 474 µs, max **2961 µs** |
| missed / drops / spierr | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 |

\* A szűrő idejét a CPU ciklusszámláló **falióra-időben** méri, így a Core 0-n a magasabb prioritású taszkok
(Wi-Fi driver prio 23, lwIP `tcpip` prio 18, esp_timer 22) és a megszakítások általi preempció is beleszámít.
A tényleges számítás ≈6 µs. A 0,5–3 ms-os maximumok azt mutatják, hogy a feldolgozó taszkot a Wi-Fi forgalom
alkalmanként több ms-ra kiszorítja. Ez nem okoz hibát: a szűrő a minták saját időbélyegéből számolja a `dt`-t,
az IMU queue 512 ms-ot pufferel (drops 0).

**Mérési eredmény – UDP kapcsolat:**

| mennyiség | érték |
|---|---|
| fogadott att csomag / vesztés | 6250 / **1 (0,016%)** |
| átlagos fogadási frekvencia | 49,1 Hz (névleges 50 Hz) |
| küldési hiba a drónon (`tx_err`) | 0 / 6338 |
| késés-többlet (a minimumhoz képest) medián | ≈30 ms |
| késés-kiugrások | 2 esemény: 28,3 s-nál 1,84 s kimaradás (itt veszett el az 1 csomag), 48–53 s között a laptop 3,1 s-ig nem kapott semmit, utána egyszerre jött a felgyűlt adat |

**Értékelés:**
- **Az IMU időzítés Wi-Fi forgalom mellett is határon belül van:** max ±50 µs (2,5%), tickvesztés és eldobott minta
  nincs, és egyetlen ablakban sem volt 100 µs fölötti eltérés. A romlás a forgalommal nő (A → B → C), pedig
  minden Wi-Fi taszk és megszakítás a Core 0-n van. A csatolás a két mag közös erőforrásain keresztül jön
  (kernel/queue spinlockok, flash cache és memóriabusz, lásd 7. és 10. lépés).
- **UDP:** a vesztés elhanyagolható. A két késés-kiugrás alatt a drón oldalán nem volt hiba (`tx_err 0`,
  `drops 0`). Valószínű ok a laptop Wi-Fi működése (macOS háttér-szkennelés / energiatakarékos mód, közben a
  SoftAP puffereli a kereteket), de ez nincs igazolva: a C mérés alatt nem volt soros log. Az élő grafikonon
  ilyenkor „megáll” a görbe, majd ugrik.

**Roll-áthallás nagy pitch-nél** (1. képernyőkép: csak előre-hátra döntés, pitch −77° … +82°, a roll mégis 45–57°-ig ment):
- A mért (roll, pitch) párokból visszaszámolva a tényleges oldalirányú billenés (`asin(sin φ · cos θ)`, az
  y tengely szöge a vízszinteshez) a teljes szakaszon **−2° … +15°** volt. **A kézi mozgás nem volt tisztán egytengelyű.**
- A gyorsulásmérős roll `atan2(ay, az)`, ahol `ay = sin φ·cos θ`, `az = cos φ·cos θ`. Nagy pitch-nél mindkettő
  cos θ-val kicsi, ezért a roll érzékenysége az oldaldőlésre kb. **1/cos θ**:

  | \|pitch\| sáv | max \|roll\| | ehhez tartozó tényleges oldaldőlés | erősítés 1/cos θ |
  |---|---|---|---|
  | 0–30° | 9,2° | 8,0° | 1,2× |
  | 30–50° | 22,5° | 14,5° | 1,5× |
  | 50–65° | 32,9° | 13,4° | 2,3× |
  | 65–75° | 41,6° | 10,6° | 3,6× |
  | 75–90° | **57,6°** (pitch +80,6°) | **7,9°** | **6,1×** |
- A jobbra-balra döntésnél (2. kép, roll −64° … +81°) a pitch max 8,3°. A pitch-képlet nevezője,
  `sqrt(ay² + az²)`, ott nagy marad, ezért ez az irány jól kondicionált.
- **Következtetés:** a képlet nem hibás, de az **Euler-roll ±90°-os pitch közelében rosszul kondicionált
  (gimbal lock)**. Egy 8°-os valódi oldaldőlés 80°-os pitch-nél 57°-os rollként jelenik meg, és a zaj, illetve a
  kézmozgás gyorsulása is ugyanígy felerősödik. Ehhez jön, hogy a szűrő giroszkópos ága kis szögű közelítést
  használ (roll-ráta ≈ gx). A valódi Euler-ráta `gx + tan θ·(sin φ·gy + cos φ·gz)`, ami 80°-nál tan θ ≈ 5,7-szeres
  keresztcsatolás, így a két ág ott ellentmond egymásnak.
- **Javítási lehetőségek** (még nincs döntés):
  1. **Drónhoz nem kell javítás:** repülésben |szög| < ≈45°, ott az erősítés ≤ 1,4×. A korlátot dokumentáljuk.
  2. **Független tengelydőlés** kijelzéshez: `roll' = asin(ay/|a|)`, `pitch' = asin(−ax/|a|)` (a tengelyek
     szöge a vízszinteshez). Nincs szinguláris csatolás, ±90°-ig értelmes, de ezek nem Euler-szögek.
  3. **Regularizált roll** (Freescale AN3461): `roll = atan2(ay, sign(az)·sqrt(az² + μ·ax²))`, μ ≈ 0,01.
     Egysoros változtatás, a szingularitás közelében csillapít, de ott torzít.
  4. **Kvaternió alapú szűrő (Mahony / Madgwick):** nincs gimbal lock, és a giroszkóp-kinematika is helyes.
     Euler-szög csak a kijelzéshez kell. Ez a legjobb a későbbi szabályozáshoz; becsült költség ≈10–20 µs/minta.

---

## 2026-12-11 – 13. lépés: döntés a roll-áthallásról (gimbal lock), dokumentálva

**Módosított fájlok:** `DEVLOG.md`, `main/attitude.h` (megjegyzés)

**Döntés:** a szög-becslés marad Euler roll/pitch komplementer szűrő (12. lépés, 1. lehetőség), a jelenséget dokumentáljuk.

**A jelenség (gimbal lock közelében):**
- Gyorsulásból `roll = atan2(ay, az)`, ahol `ay = sin φ·cos θ`, `az = cos φ·cos θ`. Ha |pitch| → 90°, mindkét
  komponens cos θ-val nullához tart, és a roll egyre kisebb jelek hányadosa lesz.
- **Mért érzékenység** (C mérés, kézi előre-hátra döntés): a roll érzékenysége a tényleges oldalirányú
  billenésre ≈ **1/cos(pitch)**:

  | \|pitch\| | 1/cos θ (mért csúcsoknál) | példa |
  |---|---|---|
  | 30° | 1,2× | 8,0° oldaldőlés → 9,2° roll |
  | 49° | 1,5× | 14,5° → 22,5° |
  | 65° | 2,3× | 13,4° → 32,9° |
  | 74° | 3,6× | 10,6° → 41,6° |
  | 81° | **6,1×** | **7,9° → 57,6°** |
- A giroszkópos ág is kis szögű közelítés (roll-ráta ≈ gx). A pontos Euler-ráta
  `gx + tan θ·(sin φ·gy + cos φ·gz)`, ez 80°-nál tan θ ≈ 5,7 keresztcsatolás.
- A pitch-képlet (`atan2(−ax, sqrt(ay² + az²))`) nevezője bármely rollnál nagy marad, ezért jól kondicionált.
  Jobbra-balra döntésnél (roll −64° … +81°) a pitch max 8,3° volt.

**Miért elfogadható:** repülés közben |roll|, |pitch| < ≈45°, ott az erősítés ≤ 1,4×. A szabályozó vészleállítása
(15. lépés) 60°-nál lekapcsol, így a rosszul kondicionált tartományban szabályozás nem fut.
**Kijelzésnél** (grafikon, telemetria) 60° fölött a roll értéke fenntartással kezelendő, ha közben a pitch is nagy.

---

## Opcionális továbbfejlesztések

A lista a megvalósítás után bővül vagy rövidül.

- **Mahony (vagy Madgwick) kvaternió alapú attitűd-szűrő:** nincs gimbal lock, a giroszkóp-kinematika helyes,
  a gyorsulásmérős korrekció arányos-integráló (a giroszkóp bias-t is követi). Euler-szög csak kijelzéshez kell.
  Becsült költség ≈10–20 µs/minta.
- **Komplementer szűrő α hangolása:** 500 Hz-en α = 0,98 → τ ≈ 0,1 s. Motorrezgés mellett nagyobb τ kellhet
  (α ≈ 0,996 → τ ≈ 0,5 s), lásd 9. lépés.
- **IMU olvasási út IRAM-ba** (`CONFIG_SPI_MASTER_IN_IRAM` + `IRAM_ATTR`): Wi-Fi mellett az SPI olvasás 39 → 52 µs-ra
  lassult (10. lépés), feltehetően flash cache / busz versengés miatt. Ellenőrizni és javítani.
- **Szűrő és PID IRAM-ba a Core 0-n:** Wi-Fi forgalom mellett a szűrő átlagideje 6 → 21 µs-ra nőtt
  (cache-miss + preempció, 12. lépés).
- **Tick-fázis igazítás:** a gptimer indítása a Core 1 tickjéhez képest fél periódussal eltolva, így a tick
  ISR-rel nem ütközhet (7. lépés, ±3–6 µs-os jitter megszüntetése).
- **Nagyobb app partíció** (`PARTITION_TABLE_SINGLE_APP_LARGE`): 832 KB / 1 MB foglalt (10. lépés).
- **Flash-hiba:** másik USB kábel / hub nélküli port kipróbálása, ha újra előjön (9. lépés).

- ~~**`s_isr_t_us` atomi átadása**~~ – **elkészült a 18. lépésben** (32 bites atomi időbélyeg).
---

## 2026-12-11 – 14. lépés: motor driver (LEDC PWM, 4 csatorna) és ARMED flag – motorok NEM kapcsolhatnak be

**Módosított fájlok:** `main/motor.h` (új), `main/motor.c` (új), `main/main.c`, `main/CMakeLists.txt`,
`main/Kconfig.projbuild`, `sdkconfig`

**Motorlábak azonosítása:** a 4 AO3416 (Q1–Q4) gate-jének ESP32 lába **még nem ismert**. A NYÁK-ot nem
látjuk, szoftverből pedig nem biztonságos kitapogatni. Ha egy gate-et kimenetként magasra húzunk, vagy csak
bekapcsoljuk a belső felhúzó ellenállást (≈45 kΩ egy 10–100 kΩ-os gate–source ellenálláson), a gate 0,6–2,3 V-ot
kaphat. Az AO3416 küszöbfeszültsége V_GS(th) = 0,4–1,0 V, tehát a MOSFET kinyithat. Ha a motorágon akku nélkül
is van feszültség (pl. egy töltő-IC akku nélkül is ≈4,2 V-ot ad), a motor elindulhat.
Javasolt módszer: lásd a lépés végén.

**Mit csinál a változás:**
- `motor.c`: 4 LEDC csatorna, 20 kHz (hallható tartomány fölött), 10 bit, közös timer.
  **Biztonsági rétegek:**
  1. Lábak menuconfigban (`Drone RTOS → Motorok → MOTOR_GPIO_1..4`), **alapból -1**. Amíg nincs mind a 4 érvényes
     láb, **„száraz” mód** van: egyetlen GPIO sem konfigurálódik, a parancsolt kitöltések csak eltárolódnak.
     Tiltott lábak: 0 (strapping), 1/3 (UART), 2 (LED), 5/18/19/23 (IMU SPI), 6–11 (flash), 34–39 (csak bemenet),
     és duplikált lábak.
  2. `CONFIG_MOTOR_ALLOW_ARM` (**alapból n**): kikapcsolva a `motor_arm()` mindig elutasít.
  3. **ARMED flag** (atomic, **alapból KI**): ARMED nélkül a `motor_set()` csak eltárolja a kívánt kitöltést,
     a kimenet 0 marad.
  4. `motor_disarm(reason)`: bármely taszkból hívható. Előbb törli a flaget, majd a mutexet megszerezve 0-t ír.
     Így egy épp futó `motor_set()` sem írhat nem nulla értéket a leállítás után. A `motor_set()` nem blokkol
     (0 timeout): ha épp disarm fut, kihagy egy lépést.
- A LEDC-t csak akkor hívjuk, ha a kitöltés változik. ARMED nélkül így 500 Hz-en sincs felesleges regiszterírás.
- `main.c`: a `motor_init()` az `app_main` **legelső** lépése, hogy a kimenetek (ha vannak) minél előbb
  biztosan 0-n legyenek.

**Mérési eredmény:**
- **LEDC önteszt** (ideiglenes, nem commitolva): ugyanazzal a beállítással (20 kHz, 10 bit, HS mód) PWM a
  **GPIO2 LED-re** (nem motor). A láb szintjét `gpio_input_enable` + 200 000 mintavétel (67,6 ms) olvasta vissza:

  | beállított | mért magas arány | mért frekvencia |
  |---|---|---|
  | 0% (0/1023) | 0,0% | nincs él |
  | 10% (102) | 10,0% | 20,0 kHz |
  | 25% (256) | 25,0% | 20,0 kHz |
  | 50% (512) | 50,0% | 20,0 kHz |
  | 75% (767) | 74,9% | 20,0 kHz |
  | 100% (1023) | 99,9% | (1023/1024: periódusonként ≈49 ns alacsony szint) |
- Normál indulás: `motor: SZÁRAZ mód: motorlábak nincsenek megadva ...`, IMU és Wi-Fi változatlanul fut,
  missed/drops/spierr = 0.

**Javasolt módszer a motorlábak azonosítására** (a motorok egyik lépésben sem kaphatnak áramot):
1. **Tápfeszültség-ellenőrzés:** akku nélkül, csak USB-n, multiméterrel az akkucsatlakozó + pólusán / a motor
   + vezetékén. Ha itt **0 V** van, a motorágon nem folyhat áram. Ha ≈4 V (töltő-IC), a 2–3. lépés előtt a
   **motorokat le kell csatlakoztatni**.
2. **Passzív (ajánlott):** feszültségmentes lapon, multiméter szakadásvizsgáló módban, Q1–Q4 **1-es lába (gate,
   SOT-23: 1 = G, 2 = S, 3 = D)** és az ESP32 modul lábai között. Ez semmilyen kockázattal nem jár.
3. **Aktív, csak ha a 2. nem egyértelmű** (és az 1. teljesül): ideiglenes firmware, amely a jelölt GPIO-kat
   (4, 12–17, 21, 22, 25–27, 32, 33) **egyenként**, egymás után 2 s-ig 50%-os, 20 kHz-es PWM-mel hajtja. Közben
   multiméterrel a Q1–Q4 gate-jén ≈1,6 V (átlag) mérhető annál a lábnál, amelyik az adott gate-hez tartozik.

---

## 2026-12-11 – 15. lépés: roll/pitch PID, quad-X keverő, vészleállítás, naplózó taszk – motorok továbbra sem kapcsolhatnak be

**Módosított fájlok:** `main/control.h` (új), `main/control.c` (új), `main/log_task.h` (új), `main/log_task.c` (új),
`main/proc_task.c`, `main/attitude.h`, `main/attitude.c`, `main/telemetry.h`, `main/telemetry.c`, `main/main.c`,
`main/CMakeLists.txt`, `tools/telemetry_plot.py`

**Biztonság:** a motorlábak továbbra is `-1` (száraz mód), és `CONFIG_MOTOR_ALLOW_ARM=n`. A PID minden mintára
számol, de a `motor_set()` ARMED nélkül csak eltárolja a parancsot, a PWM kimenet 0 marad
(a telemetriában `out = [0,0,0,0]`).

**Mit csinál a változás:**
- `attitude`: a bias-korrigált giroszkóp rátát (`roll_rate_dps`, `pitch_rate_dps`) is kiadja a D-taghoz.
- `control.c`: **szögszabályozás tengelyenként**, alapjel 0° (vízszintes):
  `u = Kp·e + Ki·∫e dt − Kd·ráta`, ahol `e = alapjel − szög`.
  - A D-tag a **mért szögsebességből** számol, nem a hiba deriváltjából. Így nincs „derivative kick”
    alapjel-ugráskor, és nem kell a szöget deriválni.
  - **Anti-windup:** az integrátor ±0,05, a kimenet ±0,20 között van korlátozva. A `dt` a minták időbélyegéből
    jön. Ha a `dt` 20 ms-nál nagyobb (adatkiesés), az I-tag abban a lépésben nem integrál.
  - Az erősítések **kiinduló értékek** (Kp 0,004/°, Ki 0,002/(°·s), Kd 0,0008/(°/s)). Hangolni csak motorokkal lehet.
  - Száraz futásban az integrátor is fut, hogy a telemetriában látszódjon. A lap ≈−3°-os pitch-csel fekszik,
    ezért az I-tag ≈8 s alatt telítődik (u_pitch ≈ +0,062). Ez várt viselkedés.
- **Quad-X keverő:** `kitöltés_i = gáz + u_roll·sy_i − u_pitch·sx_i`, száraz módban 0,30-as demó gázzal.
  Előjelek (MPU tengelyek, jobbkéz-szabály): pozitív pitch = +x („orr”) lefelé, pozitív roll = +y (bal) oldal
  felfelé. Egy (x, y) helyen lévő motor nyomatéka `τx = y·F`, `τy = −x·F`. Ellenőrzés a mért adaton:
  pitch −3,07° (orr fel) → u_pitch +0,062 → az első motorok (M1 0,213, M4 0,263) parancsa csökken, a hátsóké
  (M2 0,337, M3 0,387) nő, tehát a hátsó rész emelkedik, és az orr visszabillen. ✔
  **Nyitott kérdés:** a motorok valódi helye (melyik Mi melyik sarokban van) és az MPU x tengelyének iránya a
  NYÁK-on még **feltételezés** (`CTRL_MOTOR_LAYOUT`). Ezt a motorlábak azonosításakor ellenőrizni kell.
  Yaw szabályozás még nincs.
- **Vészleállítás** (minden mintán, a PID **előtt** fut):
  - **TILT:** ha |roll| vagy |pitch| > 60°. **Hiszterézis:** a feltétel csak 55° alatt szűnik meg, így a határon
    nem villog.
  - **STALE, 1. út:** a minta kora (`most − minta időbélyege`) > 20 ms, például ha a feldolgozó lemaradt.
  - **STALE, 2. út:** a queue-ból 20 ms + 1 tick alatt nem jön minta (IMU kiesés). A 10 ms-os tick miatt egy
    N tickes várakozás (N−1)…N tick hosszú, ezért a +1 tick: a timeout 20–30 ms, és sosem jelez a határ előtt.
  - Hatása: `motor_disarm()` (ARMED KI, kimenet 0), parancs 0, integrátorok törölve. Amíg a feltétel fennáll,
    ez **minden mintán megismétlődik** (idempotens). A feltétel megszűnése után **ARMED KI marad**, újra élesíteni kell.
  - A kalibráció végén a queue-t ürítjük (`xQueueReset`), így a szabályozó nem egy induló STALE-lel kezd.
- **Telemetria:** új `ctl` csomag 10 Hz-en (armed, estop, u_roll/u_pitch, i-tagok, `m` = kívánt kitöltés,
  `out` = tényleges PWM). A `tim` csomagba bekerült a `pid_avg`/`pid_max`. A `telemetry_plot.py` mellé került
  egy oszlopdiagram M1–M4-re (kívánt kitöltés és PWM kimenet), valamint ARMED/ESTOP kijelzés. Ál-drónnal tesztelve.

**Mérés közben talált hiba: a soros kiírás blokkolta a szabályozó hurkot → naplózó taszk**

Az első hardveres futás folyamatos STALE vészleállítást adott, a minták kora 25–51 ms volt. Ok: a konzol
115200 baud-on **szinkron**. A ROM/VFS kiírás a 128 bájtos UART FIFO-ra vár (≈87 µs/karakter), így egy 200
karakteres 10 Hz-es sor ≈17 ms-ig, az 1 Hz-es TIMING+PROC pár ≈45 ms-ig fogja a *hívó* feldolgozó taszkot.
Eddig ez nem látszott, mert a 256-os queue elnyelte, de a 20 ms-os frissességi feltétel már kimutatta.

| változat (20–30 s futás, mozdulatlan lap) | STALE ESTOP | ctrl_step max | szűrő idő avg / max |
|---|---|---|---|
| kiírás a feldolgozó taszkban, szinkron konzol | **792 / 20 s** | 8,6–70 ms | 7,5–9 / 54–121 µs |
| UART driver + 8 KB TX puffer (`uart_vfs_dev_use_driver`) | 0 (6 induláskor) | 0,24–0,29 ms | **22–41 / 1820–2400 µs** |
| **naplózó taszk** (végleges) | **0** | 35–94 µs | 8,4–9,2 / 46–109 µs |

- A pufferelt UART driver megszüntette a blokkolást, de **mintegy 1,8–2,4 ms-os megszakításokat** hozott a
  Core 0-n: a szűrő átlagos ideje 3–5-szörösére nőtt. Valószínű ok (nem igazoltuk): a VFS karakterenként hívja a
  drivert, és a TX ISR (flash-ben) bájtonként veszi ki az adatot a gyűrűpufferből. Ezt a változatot elvetettük.
- **Végleges megoldás – `log_task`** (Core 0, prio 2, 16 elemes queue): a feldolgozó és a szabályozó csak
  egy üzenetet tesz a sorba (`xQueueSend(..., 0)`; tele sornál eldobja és számolja, `log drop`). A kiírást az
  alacsony prioritású taszk végzi; amíg a UART-ra vár, minden fontosabb taszk megelőzi. A vészleállítási
  eseményeket is ez írja ki. A konzol szinkron marad (a kalibrációs üzenetek közvetlenül mennek ki,
  szabályozás még nem fut).

**Mérési eredmény – PID-számítás ideje** (60 s, mozdulatlan lap, Wi-Fi AP be, kliens nélkül, ARMED KI):
```
PROC n=500 | szűrő idő avg 8.38 max 45.75 us | PID+keverő n=500 min 3.86 avg 4.01 max 11.77 us | ctrl_step max 34.58 us | ESTOP - (0x) | log drop 0
```
| mért szakasz (CPU ciklus, 240 MHz) | min | átlag | max (57 ablak) |
|---|---|---|---|
| PID 2 tengely + keverő (4 motor) | **3,84 µs** | **4,00 µs** | 258 µs |
| teljes `ctrl_step` (biztonsági ellenőrzés + PID + `motor_set` mutex) | – | – | 457 µs |
| szűrő (összehasonlításként) | – | 8,79 µs | 460 µs |

- A tiszta számítás ≈4 µs, ez a 2000 µs-os periódus **0,2%-a**. A max értékek falióra-idők: tartalmazzák, ha
  közben megszakítás vagy magasabb prioritású taszk (Wi-Fi, prio 23) fut a Core 0-n. Tipikus ablakban 8–47 µs,
  a legrosszabb ≈0,46 ms. Ez a 20 ms-os STALE határhoz és a 2 ms-os periódushoz képest is bőven belefér.
- 60 s alatt: 0 vészleállítás, log drop 0, IMU missed/drops 0, late 185 (≈3/s, Wi-Fi AP miatt, lásd 10. lépés).

**Mérési eredmény – vészleállítás hibainjektálással** (ideiglenes kód, nem került commitba):

| injektált hiba | reakció (log) | ellenőrzés |
|---|---|---|
| 10–11 s: hamis dőlés 70° | `VÉSZLEÁLLÍTÁS (TILT): dőlés 70.0° > 60°` ugyanabban a mintában | M = 0, PWM = 0, PID n=0 a hiba alatt |
| 11–12 s: hamis dőlés 57° | nincs kilépés (hiszterézis: 55° alatt szűnik meg) | ESTOP:TILT marad |
| 12 s: dőlés vissza ≈3° | `feltétel (TILT) megszűnt; ARMED KI marad` | PID újra fut, estop_count = 1 |
| 20,0–20,1 s: IMU nem küld mintát | `STALE: nincs friss IMU adat, kor 28.6 ms > 20 ms` | 20–30 ms-os ablakon belül; az első friss mintával megszűnik |
| 25 s: feldolgozó 50 ms-ig áll | `STALE: ... kor 46.6 ms > 20 ms` az első késett mintán | a felgyűlt ≈13 elavult mintán ESTOP-ban marad, utána kilép; a számláló csak 1-et lép |

- Első változatban ESTOP alatt a `ctrl_step` max ≈390 µs volt, mert az indokszöveget (float `snprintf`)
  **minden mintán** formáztuk. Javítás: szöveg csak állapotváltáskor. Utána ESTOP alatt max 40 µs.
  Az állapotváltó lépés ≈350 µs (formázás + sorba tétel), de ekkor a motorok már 0-n vannak
  (`motor_disarm` a naplózás előtt fut).
- (A log időbélyegei ≈0,47 s-mal az `esp_timer` mögött járnak: az injektálás 10,0 s-kor indult, a log 10467 ms-ot ír.)

**Következő lépés / nyitott:** motorlábak azonosítása (14. lépés módszere), majd a motorhelyek és az x tengely
ellenőrzése a keverőhöz. Élesítési folyamat (pl. csak vízszintes, nyugalmi helyzetből, nulla gázzal) és PID
hangolás csak akkuval, **propeller nélkül**.

---

## 2026-12-11 – 16. lépés: motor-gate lábak keresése – diagnosztikai mód, csak bemenetekkel

**Módosított fájlok:** `main/diag_gpio.h` (új), `main/diag_gpio.c` (új), `main/main.c`, `main/Kconfig.projbuild`,
`main/CMakeLists.txt`, `sdkconfig` (`# CONFIG_DIAG_GPIO_SCAN is not set`)

**Ötlet (a felhasználótól):** a Q1–Q4 MOSFET gate-jén 10 kΩ-os lehúzó van (R2/R4/R6/R8). Korábban egy I2C-szkenner a
GPIO13/14-en timeoutot adott, ami illik ehhez: ha egy lábon lehúzó van, az I2C busz alacsonyban ragad.
Multiméter nincs, ezért maga az ESP32 mér.

**Mit csinál a változás:** `menuconfig → Drone RTOS → DIAG_GPIO_SCAN` (alapból **n**). Bekapcsolva az `app_main` a
`motor_init()` (száraz mód, GPIO-hoz nem nyúl) után **csak** a lábvizsgálatot futtatja. IMU, Wi-Fi, LED és szabályozó
nem indul. **Egyik lábon sincs kimenet.**
- Vizsgált lábak: 2, 4, 12–17, 21, 22, 25–27, 32, 33. Kihagyva: flash (6–11), UART0 (1, 3), IMU SPI (5, 18, 19, 23),
  BOOT (0), és a csak-bemenet 34–39 (nincs belső felhúzójuk, gate-et sem hajthatnak).
- **1. fázis (digitális, 3 kör):** lábanként olvasás pull nélkül, belső lehúzóval (200 µs), majd belső felhúzóval
  5 µs és 50 µs után. A felhúzós ablak kritikus szakaszban fut, így pontosan ≈50 µs, és utána a láb azonnal
  lehúzóra vált. Értékelés: felhúzóval is 0 → külső lehúzó → gate-jelölt.
- **2. fázis (ADC):** a jelöltek és két szabad referencialáb feszültsége belső felhúzóval (12 dB csillapítás,
  16 minta átlaga, gyári kalibráció). A Wi-Fi nem fut, ezért az ADC2 is használható. Ez megmutatja, hogy a 0 tényleg
  ellenállásos osztóból jön-e: egy LED + ellenállás a nyitófeszültségét (≈1,5–2,5 V) mutatná.
- **Biztonság:** a gate-en ilyenkor ≈0,77 V van, ez az AO3416 küszöbe (0,4–1,0 V) körül van. Ezért a felhúzó a
  digitális körökben lábanként csak 50 µs-ig, az ADC-fázisban egyszer ≈1 ms-ig van bekapcsolva. Akku nincs.

**Mérési eredmény** (3 kör, mindhárom azonos):
```
W (4268) diag: EREDMÉNY: felhúzóval is 0-t olvas (külső lehúzó, 3/3 körben): GPIO 2 12 13 14 15  (5 db)
I (4272) diag: GPIO2  (ADC2 ch2): lehúzóval  128 mV | felhúzóval  770 mV
I (4292) diag: GPIO12 (ADC2 ch5): lehúzóval  128 mV | felhúzóval  779 mV
I (4302) diag: GPIO13 (ADC2 ch4): lehúzóval  128 mV | felhúzóval  774 mV
I (4312) diag: GPIO14 (ADC2 ch6): lehúzóval  128 mV | felhúzóval  775 mV
I (4332) diag: GPIO15 (ADC2 ch3): lehúzóval  128 mV | felhúzóval  768 mV
I (4342) diag: GPIO4  (ADC2 ch0): lehúzóval  128 mV | felhúzóval 3122 mV (telítés, >≈2,5 V)
I (4352) diag: GPIO32 (ADC1 ch4): lehúzóval  142 mV | felhúzóval 3134 mV (telítés, >≈2,5 V)
```
| GPIO | pull nélkül | lehúzóval | felhúzóval 5 / 50 µs | ADC felhúzóval | értékelés |
|---|---|---|---|---|---|
| 2 | 0 | 0 | 0 / 0 | 770 mV | külső lehúzó |
| 12 | 0 | 0 | 0 / 0 | 779 mV | külső lehúzó |
| 13 | 0 | 0 | 0 / 0 | 774 mV | külső lehúzó |
| 14 | 0 | 0 | 0 / 0 | 775 mV | külső lehúzó |
| 15 | 0 | 0 | 0 / 0 | 768 mV | külső lehúzó |
| 4, 16, 17, 21, 22, 25, 26, 27, 32, 33 | 0 | 0 | 1 / 1 | 3,12–3,13 V (4, 32) | szabad |

- **5 láb** mutat ellenállásos lehúzót, és mind az öt **gyakorlatilag azonos** (768–779 mV). Az osztóból: ha a
  lehúzó 10 kΩ, a belső felhúzó ≈ 10·(3,3/0,775 − 1) ≈ **33 kΩ**. Ez az ESP32 tipikus értéke, tehát a 10 kΩ-os lehúzó
  mind az 5 lábon konzisztens. A 128 mV-os „lehúzóval” érték az ADC kalibrációjának alsó határa (≈ 0 V).
- **Független megerősítés a GPIO15-re:** egyik korábbi boot-logban sincs ott a ROM üzenete
  (`rst:0x1 (POWERON_RESET),boot:0x13 ...`). Ezt az ESP32 akkor némítja el, ha a GPIO15 reset alatt alacsony.
  A belső alapértelmezés felhúzó, tehát a GPIO15-ön külső lehúzó van.
- **A GPIO13/14 I2C-timeout** ugyanezzel magyarázható.

**Értelmezés – 5 jelölt, 4 motor:**
- A 12–15 egy összefüggő csoport (a JTAG lábak: MTDI/MTCK/MTMS/MTDO), ez tipikus 4 motoros kiosztás. A GPIO12
  lehúzója egyben a strapping követelményét is teljesíti (reset alatt alacsony → 3,3 V-os flash).
- A **GPIO2** is strapping láb (letöltő módhoz alacsonynak/lebegőnek kell lennie), ezért ott is szokás lehúzót tenni.
  Ugyanez a jel lehetne egy LED-et kapcsoló tranzisztor bázisa/gate-je is. Az ADC alapján a GPIO2-n **nem
  közvetlenül egy LED** van, hanem ugyanolyan ≈10 kΩ-os ellenállás, mint a másik négyen.
- **Szoftverből nem dönthető el**, melyik 4 az 5 közül a motor. Erős hipotézis: **motorok = GPIO12, 13, 14, 15,
  GPIO2 = LED/strapping.**
- **⚠ Biztonsági következmény:** a normál firmware LED taszkja (6. lépés) a GPIO2-t **push-pull kimenetként**
  1 Hz-en kapcsolja, a 14. lépés LEDC öntesztje pedig 20 kHz-es PWM-et adott rá. Ha a GPIO2 motor-gate lenne, a
  heartbeat egy motort kapcsolna. Akku nélkül ez nem okozott mozgást, de **akkut csak azután szabad csatlakoztatni,
  hogy kiderült, mi van a GPIO2-n**. A legegyszerűbb ellenőrzés: villog-e a lapon egy LED a normál firmware-rel
  (1 Hz, hibánál 5 Hz)? Ha igen, a GPIO2 a LED.

**Javasolt módszer: melyik láb melyik motor** (a motorlábak menuconfigban maradnak -1-en, amíg ez nincs meg):
1. **NYÁK alapján, áram nélkül:** a Q1–Q4 helyzete a motorcsatlakozók (M1–M4) mellett megadja a Q → motor
   (sarok) hozzárendelést. A gate (SOT-23 1-es láb) melletti R2/R4/R6/R8 lehúzótól a nyomvonal az ESP32 modul egyik
   lábához fut; ezt jó megvilágítással / nagyított fotón, a lap mindkét oldalán lehet követni (ESP32-WROOM-32 lábsor:
   a bal oldal alján IO14, IO12; az alsó sorban GND, IO13, a 6 flash láb, majd IO15, IO2). Egy fotó alapján
   segítek azonosítani.
2. **Ha a NYÁK nem egyértelmű: akkuval, PROPELLER NÉLKÜL, rögzített drónnal**, külön diagnosztikai móddal:
   - a soros konzolról kell egyenként kérni (pl. `p 13` + megerősítés), egyszerre mindig csak egy láb;
   - **egy** impulzus: 10–15% kitöltés, 20 kHz, max. 100 ms, utána a láb azonnal 0, és a következő láb csak
     újabb parancsra jön;
   - minden más jelölt bemenet + lehúzó marad, a szabályozó és a Wi-Fi nem fut, és a vészleállítás logikája
     (dőlés > 60°) ebben a módban is tilt;
   - megfigyelés: melyik motor rándul meg (látvány/hang); egy kis ragasztószalag-zászlóval a forgásirány (CW/CCW)
     is látszik, ez a későbbi yaw-keveréshez kell;
   - a GPIO2-t ebben a módban **utoljára** kell próbálni. Ha egyik motor sem mozdul, de a LED felvillan,
     a GPIO2 = LED.
3. **Utána:** a 4 láb menuconfigba (`MOTOR_GPIO_1..4`), a keverő `CTRL_MOTOR_LAYOUT` táblázatának és az MPU x
   tengelyének (orr iránya) egyeztetése egy döntési teszttel: orral lefelé döntve a pitch legyen pozitív, és az
   első motorok parancsa nőjön. A `CONFIG_MOTOR_ALLOW_ARM` ezután is külön, tudatos lépés.

**Visszaállítás:** a diagnosztika után a normál firmware (`DIAG_GPIO_SCAN = n`) újra flashelve. Száraz mód,
0 vészleállítás, PID+keverő 3,9 µs.

---

## 2026-12-11 – 17. lépés: szinkronizációs eszközök és közös változók áttekintése (dokumentáció)

**Módosított fájlok:** `docs/rendszerleiras.md` (2.3 és 2.4 fejezet, a régi 2.4 → 2.5), `DEVLOG.md`

**Mit csinál a változás:** a kód teljes átnézése (`static` változók, `portMUX`, `xSemaphore*`, `atomic*`,
`volatile`, `xQueue*`, `*Notify*`) alapján táblázat készült:
- a használt szinkronizációs eszközökről (task notification, 3 queue-típus, spinlock, mutex, atomic) – ki használja,
  kivel, miért;
- a nem használt eszközökről (bináris/számláló szemafor, event group) és ezek okáról;
- minden olyan változóról, amelyet több taszk vagy ISR ér el, a védelemmel és az értékeléssel együtt.

**Eredmény:**
- Két magon közösen írt, több mezőből álló adat csak spinlockkal (`imu_task.c` statisztika) vagy kernel-queue-n át
  cserél gazdát. A motorállapotot mutex + atomic ARMED flag védi.
- Két `volatile` változó maradt, mindkettőnek egyetlen írója van:
  - `s_sta_count` (32 bites, atomi): rendben.
  - `s_isr_t_us` (64 bites, ISR → IMU taszk): elvben szakadhat, a gyakorlatban nem, és csak a latencia-statisztikát
    érintené. Felkerült az opcionális listára.
- A FreeRTOS forrásában ellenőrizve: az `xTaskCreatePinnedToCore` a handle-t (`s_task`) még a taszk ready listára
  kerülése előtt beírja, ezért az ISR mindig érvényes handle-t lát.
- A szabályozást vagy a biztonsági funkciókat érintő versenyhelyzet nincs. Kódváltozás nem volt, nem kellett flashelni.

---

## 2026-12-11 – 18. lépés: GPIO2 = D2 LED megerősítve; ISR-időbélyeg 32 bites atomira javítva

**Módosított fájlok:** `main/imu_task.c`, `docs/rendszerleiras.md` (2.3, 2.4, 3.6, 3.11, 7), `DEVLOG.md`

### 1. Motorlábak – a felhasználó megerősítése

- A normál firmware-rel a lapon a **kék D2 LED** lassan (≈1 Hz) villog → **a GPIO2 a fejlesztőkártya saját LED-je,
  nem motor.** A 16. lépésben mért 10 kΩ-os lehúzó a GPIO2 strapping szerepéhez tartozik.
- Ezzel a 16. lépés biztonsági kérdése lezárult: a heartbeat és a korábbi LEDC önteszt a LED-et hajtotta, nem
  motor-gate-et.
- **A motorok valószínűleg a GPIO12, 13, 14, 15 lábakon vannak** (azonos 10 kΩ-os lehúzó, összefüggő lábcsoport,
  I2C-timeout a 13/14-en, ROM-log némítás a 15-ön).
- **A pontos láb → motor hozzárendelés akku nélkül nem ellenőrizhető.** Döntés: a `MOTOR_GPIO_1..4` **−1-en
  marad** (száraz mód), és a `MOTOR_ALLOW_ARM` **n** marad. A hozzárendelés módszere a 16. lépésben van.

### 2. ISR → taszk időbélyeg: `volatile int64_t` → `_Atomic uint32_t`

**Miért:** a 17. lépés átnézése szerint az ISR 64 bites időbélyege (`s_isr_t_us`) a 32 bites Xtensán két utasítással
íródott és olvasódott. Elvben egy újabb ISR a taszk két olvasása közé eshetett, és „szakadt” latenciaértéket
adhatott (a gyakorlatban a 2 ms-os periódus miatt nem fordult elő).

**Mit csinál a változás:**
- `static _Atomic uint32_t s_isr_t32`: az ISR az `esp_timer_get_time()` alsó 32 bitjét írja
  (`atomic_store_explicit`, relaxed), a taszk `atomic_load_explicit`-tel olvassa.
  Latencia: `(int32_t)((uint32_t)most − s_isr_t32)`; az előjel nélküli különbség a ≈71,6 percenkénti
  átfordulásnál is helyes.
- **Disassembly-vel ellenőrizve:** az `on_alarm` ISR-ben az írás egyetlen `memw` + `s32i.n` (korábban két `s32i`).
  A relaxed sorrend elég, mert az időbélyeg és az ébresztés közti sorrendet a `vTaskNotifyGiveFromISR` kernelhívás
  (belső spinlock, memóriagát) biztosítja.
- **Miért nem a notification értékében?** A notification jelenleg számlálóként működik
  (`vTaskNotifyGiveFromISR` / `ulTaskNotifyTake`), és a visszaadott értékből számoljuk az elveszett tickeket
  (`missed`). Ha az értékbe az időbélyeg kerülne (`eSetValueWithOverwrite`), ez a mechanizmus elveszne. Notification
  tömbbel (`…Indexed`) mindkettő megoldható lenne, de ez sdkconfig-módosítás és két kernelhívás az ISR-ben – egyetlen
  32 bites szóhoz az atomic a legegyszerűbb.

**Ellenőrző mérés** (500 Hz, Wi-Fi SoftAP be, kliens nélkül, 2–31. ablak = 30 s; összehasonlítás a 15. lépés
azonos körülmények közti futásával):

| mennyiség | előtte (64 bit volatile) | utána (32 bit atomic) |
|---|---|---|
| periódus min / max | 1973 / 2027 µs | 1980 / 2020 µs |
| eltérés min / max | −27 / +27 µs | −20 / +20 µs |
| late (> 2 µs) | 123 (4,1/s) | 160 (5,3/s) |
| > 100 µs (LED hiba) | 0 | 0 |
| **ISR → taszk latencia átl / min / max** | 12,02 / 12 / 39 µs | **11,10 / 11 / 31 µs** |
| SPI olvasás átl | 37,0 µs | 37,0 µs |
| missed / drops | 0 / 0 | 0 / 0 |
| vészleállítás / LED hiba | 0 / 0 | 0 / 0 |
| PID+keverő átl | 4,00 µs | 3,97 µs |

- **Nem romlott:** a latencia ≈0,9 µs-mal csökkent (egy tárolással kevesebb az ISR-ben, és egy 32 bites olvasás a
  taszkban). Az eltérések nem nőttek.
- A `late` 4,1 → 5,3/s változása a Wi-Fi beacon-forgalom futásonkénti szórásán belül van (korábbi Wi-Fi-s mérések:
  2,5/s – 10. lépés, 4,1/s – 15. lépés). A > 100 µs-os események száma mindkét esetben 0.

---

## 2026-12-11 – 19. lépés: CPU-statisztika (taszkonkénti %, stack, magterhelés) – óvatosan

**Módosított fájlok:** `main/sysmon.h` (új), `main/sysmon.c` (új), `main/telemetry.c`, `main/main.c`,
`main/Kconfig.projbuild`, `main/CMakeLists.txt`, `sdkconfig` (SYSMON_*, `FREERTOS_GENERATE_RUN_TIME_STATS=y`,
`FREERTOS_USE_TRACE_FACILITY=y`), `tools/telemetry_plot.py`, `tools/meres_5perc.py` (új), `tools/requirements.txt`
(+pyserial), `docs/rendszerleiras.md`

**A kockázat oka (forrásból igazolva):** az ESP-IDF SMP FreeRTOS-ában az `uxTaskGetSystemState()` a
`prvENTER_CRITICAL_OR_SUSPEND_ALL(&xKernelLock)` makrót használja. Ez SMP-n `taskENTER_CRITICAL(&xKernelLock)`: a
**globális kernel spinlock**, letiltott megszakításokkal. Ezalatt minden taszkra `vTaskGetInfo(…, pdTRUE, …)` fut,
vagyis a stack bájtonkénti átvizsgálása (`prvTaskCheckFreeStackSpace`), a zár alatt. A Core 1-en az IMU taszk
bármely kernelhívása (`xQueueSend`, `ulTaskNotifyTake`) ugyanerre a zárra vár, letiltott megszakításokkal, így a
timer ISR is késik (7. lépés: 250–880 µs).

**Mit csinál a változás:**
- `sysmon` taszk: Core 0, **prio 1**, `ulTaskNotifyTake(pdTRUE, CONFIG_SYSMON_PERIOD_S)`. Lefut a periódus
  lejártakor (alapból 10 s) vagy kérésre: a telemetria `STATS` UDP-parancsára `xTaskNotifyGive`. Periódus 0 =
  csak kérésre. Menuconfigban kikapcsolható (`SYSMON_ENABLE`), ilyenkor a taszk nem indul.
- CPU % = Δ futásidő-számláló / Δ idő (egy mag %-ában), a magterhelés `100 − IDLEx %`, a stack a legkisebb szabad
  bájtszám. A 32 bites számláló különbsége átfordulás-biztos.
- **Két módszer** (menuconfig `SYSMON_METHOD`):
  - **FULL:** `uxTaskGetSystemState()`.
  - **LIGHT:** név szerinti lista (14 taszk, a FULL futás kimenetéből). Taszkonként `xTaskGetHandle` (rövid zár),
    `vTaskGetInfo(h, …, pdFALSE, eReady)` (rövid zár, stack-vizsgálat nélkül) és `uxTaskGetStackHighWaterMark2`
    (zár nélkül; a forrás szerint nincs benne kritikus szakasz).
- Kimenet: táblázat a soros naplóba (a sysmon maga írja ki, prio 1), és `sys` telemetriacsomag (kompakt tömbök,
  ≈800 B, egy datagram). A `telemetry_plot.py` kiírja, a `--stats N` kapcsolóval kérni is tud.
- `tools/meres_5perc.py`: a soros naplót (időbélyeggel) és a telemetriát egyszerre rögzíti, majd Markdown
  összesítő táblát készít. Mivel macOS + CH340 alatt a port megnyitása a DTR/RTS tiltása ellenére is reseteli
  a lapot, megvárja az első telemetriacsomagot és +15 s-ot, és csak onnan számítja a mérési ablakot (`_meta.json`).
  A mérés felénél egy `STATS` parancsot is küld (kérésre indítás teszt). Ál-drónnal és valódi soros porttal
  végig tesztelve.

**Mérési eredmény – a lekérdezés hatása** (500 Hz, Wi-Fi AP be, kliens nélkül, 65 s futás, 30 ablak + a 6 lekérdezés
ablakai külön):

| | stats KI (alap) | stats BE, periódus 0 | FULL, 10 s | LIGHT, 10 s |
|---|---|---|---|---|
| lekérdezés ideje | – | – | 1818–1926 µs | 2170–2713 µs (sok rövid zár) |
| eltérés a lekérdezés ablakában (min/max) | – | – | ±3, **±1410, ±310, ±303, ±300, ±414, ±386** µs | ±3, ±9, ±14, ±9, ±10, ±15, ±14 µs |
| eltérés a többi ablakban | ±23 µs | ±19 µs | ±31 µs | ±24 µs |
| LED hiba (> 100 µs) | 0 | 0 | **6 / 6** | **0 / 6** |
| latencia átl / max | 11,10 / 34 µs | 13,32 / 31 µs | 12,21 / **1423** µs | 13,03 / 34 µs |
| SPI olvasás átl | 37,0 µs | 37,1 µs | 41,0 µs | 41,0 µs |
| PID + keverő átl (min) | 4,12 (3,84) µs | 8,13 (3,85) µs | 8,52 µs | 8,57 (3,84) µs |
| missed / drops | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |

- **FULL:** minden lekérdezés 300–1410 µs-os eltérést okoz (az első, nagyobb esetben a „boot óta” ablak alatt több
  stack-et kell átnézni). A latencia ilyenkor mégis kicsi marad (15 µs): maga az ISR késik, mert a Core 1 a kernel
  zárra várva tiltott megszakításokkal pörög. Igen, 100 µs feletti eltérés van, a LED 6/6-szor jelzett.
- **Megoldás:** a „csak kérésre” futtatás a zavart ritkítja, de nem szünteti meg. A **LIGHT** módszer viszont nem tart
  hosszú kernel zárat, a lekérdezés ablakában is legfeljebb ±15 µs az eltérés (a háttér ±24 µs-on belül), 0 LED-hiba.
  **Döntés: alapértelmezés LIGHT, 10 s, és mellette `STATS` kérésre.** A FULL diagnosztikára menuconfigban maradt,
  figyelmeztetéssel.
- **A run time stats ára** (stats KI ↔ BE, lekérdezés nélkül): +2 µs ISR → taszk latencia (taszkváltásonként egy
  `esp_timer`-olvasás), és a PID+keverő átlaga 4,1 → 8,1–8,6 µs. Ez utóbbi minimuma nem változik (3,84 µs), tehát
  **flash-cache-kiszorítás**. Ideiglenes teszt (nem commitolva): `IRAM_ATTR` a `ctrl_step`/`pid_axis`-on →
  PID átl **3,94 µs** stats mellett is. Mindkét hatás a 2000 µs-os periódushoz képest elhanyagolható.
- Az SPI olvasás 37 ↔ 41 µs-os különbsége az **első ablaktól állandó** (buildenként más), nem a lekérdezéshez
  kötődik. Valószínűleg a kód elrendezése a flash-cache-ben (nem igazolt).
- A „periódus 0” futás 54,8/s `late` értéke a tick-fázis jelenség (5. és 7. lépés, bootonként más fázis). Az eltérés
  ±19 µs, > 100 µs nincs.
- Kconfig-buktató: a `SYSMON_ENABLE` `select`-tel kapcsolja be a run time stats-ot, de kikapcsoláskor az
  sdkconfig-ban `y` marad. Az első „KI” kontrollmérés ezért érvénytelen volt, kézzel kellett kikapcsolni (a súgóban
  dokumentálva).

**Mérési eredmény – CPU-terhelés és stack** (45 s, Wi-Fi AP be, kliens nélkül, LIGHT):

| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |
|---|---|---|---|---|---|
| IDLE0 | 0 | 0 | 86,31 | 86,95 | 976 B |
| log | 0 | 2 | 6,48 | 6,80 | 2592 B |
| proc | 0 | 5 | 3,71 | 3,80 | 2744 B |
| wifi | 0 | 23 | 1,64 | 4,58 | 4704 B |
| sysmon | 0 | 1 | 0,77 | 1,07 | 2120 B |
| telem | 0 | 4 | 0,76 | 1,26 | 2208 B |
| esp_timer | 0 | 22 | 0,14 | 0,14 | 3416 B |
| tcpip | 0 | 18 | 0,07 | 0,14 | 2600 B |
| led | 0 | 1 | 0,03 | 0,03 | 1976 B |
| ipc0 | 0 | 24 | 0,02 | 0,08 | 572 B |
| sys_evt | 0 | 20 | 0,00 | 0,01 | 1776 B |
| Tmr Svc | – | 1 | 0,00 | 0,00 | 1608 B |
| IDLE1 | 1 | 0 | 96,23 | 96,31 | 988 B |
| imu | 1 | 20 | 3,69 | 3,70 | 2752 B |
| ipc1 | 1 | 24 | 0,08 | 0,32 | 532 B |

- **Core 0: 13,7%, Core 1: 3,8%** terhelés. A legnagyobb tétel a naplózó taszk (6,5%): a szinkron konzol a UART
  FIFO-ra várva pörög, de prio 2-n bármi megelőzi. Az IMU taszk 3,7% (≈74 µs/minta).
- Minden saját taszkban ≥ 1,9 KB szabad stack van. A sysmon stackje 2,1 KB tartalékkal fut (4096 B-ból); a nagy
  struktúrák statikusak.

**Összesítő 5 perces mérés (Wi-Fi + kliens + telemetria):** lásd a 20. lépést.

---

## 2026-12-11 – 20. lépés: 5 perces összesítő mérés (Wi-Fi + kliens + telemetria) és kiértékelése

**Fájlok:** `tools/meres_5perc_serial.log`, `tools/meres_5perc.jsonl`, `tools/meres_5perc_meta.json`,
`tools/meres_5perc_osszesito.md` (a mérést a felhasználó futtatta a `tools/meres_5perc.py`-jal), `DEVLOG.md`,
`docs/rendszerleiras.md` (6.1)

**Körülmények:** 500 Hz IMU, Wi-Fi SoftAP, a laptop csatlakozva, 50 Hz `att` + 10 Hz `ctl` + 1 Hz `tim` UDP,
sysmon LIGHT 10 s-onként, a mérés felénél egy `STATS` kérés. A soros port megnyitása resetelte a lapot; a mérési
ablak 18 s-mal a boot után kezdődött (299 IMU ablak, 30 CPU-lekérdezés). A lap mozdulatlanul feküdt
(roll −5,5°, pitch +4,1°), ARMED KI, motorlábak −1.

**Összesítő:**

| terület | mennyiség | érték |
|---|---|---|
| IMU időzítés (Core 1) | periódus min / max | 1941 / 2059 µs |
| | eltérés min / max | −59 / +59 µs |
| | late (> 2 µs) | 14 207 (47,5/s) |
| | > 100 µs eltérés / LED hibajelzés | 0 / 0 |
| | ISR → taszk latencia átl / max | 13,74 / 72 µs |
| | SPI olvasás átl / max | 41,3 / 53 µs |
| | missed / drops / spierr | 0 / 0 / 0 |
| Feldolgozás (Core 0) | szűrő átl / max | 26,7 / **8255** µs (falióra-idő) |
| | PID + keverő min / átl / max | 3,83 / 12,9 / **3408** µs (falióra-idő) |
| | ctrl_step max | 3447 µs |
| | vészleállítás | **2** (mindkettő STALE) |
| | log drop | 0 |
| CPU | Core 0 terhelés átl / max | **30,6 / 31,9 %** |
| | Core 1 terhelés átl / max | 3,7 / 3,7 % |
| | sysmon lekérdezés max | 2950 µs |
| Telemetria | `att` csomag / elveszett | 14 932 / 1 (**0,007%**) |
| | `att` sebesség | 49,8 Hz |
| | leghosszabb szünet | **1391 ms** (> 200 ms: 1×) |
| | csomagok | att 14 932, ctl 2985, tim 301, sys 31 |
| | drón oldali tx_ok / tx_err | 18 413 / 0 |
| | `STATS` kérés (+150,0 s) | soron kívüli `sys` csomag, 5,47 s-os ablakkal ✔ |

| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |
|---|---|---|---|---|---|
| telem | 0 | 4 | 7,48 | 7,78 | 2224 B |
| wifi | 0 | 23 | 6,86 | 7,42 | 4272 B |
| log | 0 | 2 | 5,43 | 6,50 | 2592 B |
| proc | 0 | 5 | 5,40 | 5,47 | 2744 B |
| tcpip | 0 | 18 | 4,34 | 4,91 | 1992 B |
| sysmon | 0 | 1 | 0,85 | 1,55 | 1944 B |
| esp_timer | 0 | 22 | 0,20 | 0,21 | 3256 B |
| led, sys_evt, ipc0, Tmr Svc | 0 / – | – | ≤ 0,05 | 0,10 | ≥ 572 B |
| imu | 1 | 20 | 3,70 | 3,71 | 2752 B |

- A kliens és az 50 Hz-es UDP a Core 0 terhelését 13,7%-ról **30,6%**-ra emeli: telem +6,7, wifi +5,2,
  tcpip +4,3 pont. A legtöbb a JSON-formázás és a küldés.
- Az IMU időzítés a C méréshez (12. lépés: ±50 µs, 21,5/s) hasonló: ±59 µs, 47,5/s. A különbség oka a nagyobb
  forgalom (ctl, sys) és a run time stats. 100 µs fölötti eltérés, tickvesztés, eldobott minta nincs.
- A `tcpip` stack-tartaléka kliens mellett 2600 → 1992 B-ra csökkent. Ez még bőven elég, de érdemes figyelni.

### 1. A két vészleállítás: mikor, miért?

| idő (mérés kezdetétől) | típus | minta kora | közvetlenül előtte a naplóban |
|---|---|---|---|
| +3,78 s | **STALE** | 24,6 ms | `wifi:station: … leave, AID = 1, reason = 8` + 4 további `wifi:` sor (prio 23), `telem: Wi-Fi kliens lecsatlakozott` (sys_evt, prio 20) |
| +4,94 s | **STALE** | 20,9 ms | `wifi:<ba-add>…`, `esp_netif_lwip: DHCP server assigned IP…`, `telem: Kliens IP címe…` (újracsatlakozás) |

- **Nem dőlés, és nem az indításhoz köthető:** a boot 18 s-mal korábban volt, a kalibráció és a Wi-Fi indulás
  lecsengett. A mérés alatt jöttek, de **nem** a normál, folyamatos futáshoz kötődnek, hanem a laptop
  **le- és újracsatlakozásához** (lásd 2. pont).
- **Mechanizmus:** a Wi-Fi meghajtó (`wifi` taszk, prio 23) és a mi esemény-handlerünk (`sys_evt`, prio 20) a Core
  0-n **szinkron** módon ír a soros konzolra. 115200 baud-on egy ilyen 5–6 soros sorozat (≈250–350 karakter)
  ≈20–30 ms-ig foglalja a CPU-t, miközben a UART FIFO-ra vár. Ezalatt a feldolgozó (prio 5) nem fut, a queue-ban a
  minták 20 ms-nál öregebbek lesznek → STALE. A vészleállítás tehát helyesen működött: valóban nem volt friss adat a
  szabályozónál, de az ok elkerülhető.
- **A 8,3 ms-os szűrő- és 3,4 ms-os PID-maximum nem függ össze vele:** ezek +277,7 s-nál, illetve +193,6 s-nál
  jöttek, vészleállítás nélkül. A normál futás 37 db 1 ms feletti kiugrásából 31 mellett semmilyen más naplósor
  nincs, `wifi:` sor a normál futás alatt egyáltalán nem volt. Ezek a Wi-Fi meghajtó és az lwIP magasabb
  prioritású futásai (aktív kliens, 50 Hz UDP). A legnagyobb (8,3 ms) is 2,4-szeres tartalékkal a 20 ms-os STALE
  határ alatt van.

**Javasolt megoldás** (sorrendben; még nincs megvalósítva, döntést kér):
1. **A kiváltó ok megszüntetése – nincs szinkron naplózás magas prioritású taszkból:**
   - `esp_log_level_set("wifi", ESP_LOG_WARN)` (és `esp_netif_lwip`, `wifi_init`): a join/leave/ba-add/ba-del INFO
     sorok eltűnnek;
   - a saját Wi-Fi esemény-handler (`sys_evt`, prio 20) `ESP_LOG` helyett a naplózó taszkon át ír (`log_eventf`).
   - Várható hatás: a le-/újracsatlakozás nem foglalja 20 ms-nál tovább a Core 0-t.
2. **A szabályozó leválasztása a Wi-Fi magjáról:** a feldolgozó (szűrő + PID, ≈5% CPU) átköltöztetése a **Core 1**-re,
   az IMU alá (pl. prio 15). A Core 1 jelenleg 3,7%-on van. Így a 1–8 ms-os Wi-Fi kiszorítás és bármilyen Core 0-s
   naplózás sem érné el a szabályozót. A queue és a mailboxok magok között is működnek; a hatást (IMU latencia,
   PID idő) mérni kell.
3. **Nem javasolt:** a STALE küszöb emelése (20 → 50 ms) csak elfedné a problémát egy biztonsági funkció rovására; a
   feldolgozó prioritásának emelése a `wifi` (23) fölé pedig a Wi-Fi meghajtó időzítését veszélyeztetné. A prio 5 →
   19–21 emelés a `tcpip`/`sys_evt` ellen védene, de a `wifi` taszk szinkron naplózása ellen nem.

### 2. Az 1,4 s-os UDP-szünet: laptop oldali?

**Igen, a laptop bontotta a kapcsolatot:**
- A szünet +3,70 s-nál kezdődik, 1391 ms hosszú. A `seq` 336 → 338 (1 csomag veszett el), a drón saját órája szerint
  is 1386 ms telt el a két csomag között. Vagyis **a drón ezalatt nem küldött**: a `telem` taszk a kliens
  elvesztésekor szünetelteti a küldést, és az `att_seq` csak küldéskor nő.
- A Wi-Fi meghajtó sora: `station … leave, reason = 8` = **`WIFI_REASON_ASSOC_LEAVE`**, azaz „a kliens elhagyja a
  hálózatot”. A disassociation-t a **laptop kezdeményezte**, nem az AP (az AP inaktivitási időkorlátja 300 s, és
  ilyenkor más reason kód jönne).
- Lefutás: +3,76 s leave → +4,04 s join (0,28 s) → +4,96 s DHCP-cím → +5,08 s az első új HELLO, a küldés újraindul.
  Az IMU, a szűrő és a telemetria taszk közben folyamatosan futott (tx_err 0).
- A második, 188 ms-os szünet (+5,66 s) közvetlenül az újracsatlakozás után jött: `seq` folytonos, a drón órája
  szerint a két csomag 20 ms-ra követte egymást. A késés tehát az átvitelben / a laptop oldalán keletkezett
  (block-ack felépítés, puffer).
- A laptop kilépésének oka (pl. macOS háttér-szkennelés vagy auto-join egy internet nélküli hálózaton) innen nem
  látszik. Valószínűleg ez magyarázza a C mérés (12. lépés) két 1,8–3,1 s-os szünetét is.

## 2026-12-11 – 21. lépés: naplózás javítása – Wi-Fi napló WARN, eseménykezelő a naplózó taszkon át, tcpip stack +1 KB

**Fájlok:** `main/log_task.h`, `main/log_task.c`, `main/telemetry.c`, `main/motor.c`, `sdkconfig`,
`sdkconfig.defaults`, `DEVLOG.md`

**Miért:** a 20. lépés két STALE vészleállítását a laptop le-/újracsatlakozásakor a magas prioritású taszkok
**szinkron** soros naplózása okozta (`wifi` prio 23, `sys_evt` prio 20, `tcpip` prio 18 a Core 0-n): 5–6 sor
≈20–30 ms-ig kiszorította a feldolgozót (prio 5).

**Változások:**
- `log_postf(tag, level, fmt, ...)`: általános, nem blokkoló naplósor tetszőleges taggel és szinttel. A szöveg a
  hívóban formázódik (`vsnprintf`, 96 B), a kiírás a naplózó taszkban (prio 2) történik `ESP_LOG_LEVEL`-lel. A
  `log_eventf` mostantól ennek a burkolója (`ctrl`, WARN). A sor üzenettípusa `{tag mutató, szint, szöveg}`.
- `telemetry.c` – Wi-Fi eseménykezelő (`sys_evt` taszk): `ESP_LOGI/W` helyett `log_postf`. A lecsatlakozás sorába a
  **reason kód** is bekerül (pl. 8 = ASSOC_LEAVE, a kliens lépett ki), így a meghajtó saját sora nélkül is látszik.
- `telemetry.c` – `esp_wifi_init` előtt: `esp_log_level_set(..., ESP_LOG_WARN)` a `wifi`, `wifi_init`, `phy_init`,
  `esp_netif_lwip` (DHCP-sor) és `esp_netif_handlers` tagekre. A join/leave/ba-add/ba-del/DHCP INFO sorok
  eltűnnek; a meghajtó figyelmeztetései és hibái megmaradnak.
- `motor.c`: a `motor_disarm` „ARMED KI” sora is a naplózó taszkon át megy (a vészleállításkor a szabályozó
  hurokból hívódik; most ARMED tiltva, ezért gyakorlatilag nem fut, de így nem is blokkolhat).
- `CONFIG_LWIP_TCPIP_TASK_STACK_SIZE` 3072 → **4096** B (a `sdkconfig.defaults`-ba is). Ára 1 KB heap a ≈310 KB
  szabad DRAM-ból, elhanyagolható. Ok: a 20. lépésben kliens mellett a min. szabad stack 1992 B volt.

**Ellenőrző mérés (kliens nélkül, 40 s, 500 Hz, Wi-Fi be):**

| mennyiség | 21. lépés előtt (19. lépés) | most |
|---|---|---|
| `wifi:` INFO sorok a naplóban (boot + 40 s) | 16 | **0** |
| `tcpip` szabad stack (üresjárat) | 2600 B | **3728 B** (+1128 B) |
| IMU eltérés min / max, late | ±15–25 µs | −23 / +23 µs, 3,8/s |
| ISR → taszk latencia átl / max | 13,0 / – µs | 13,03 / 35 µs |
| missed / drops / vészleállítás / log drop | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| CPU Core 0 / Core 1 | 13,7 / 3,8 % | 14,6 / 3,8 % |

### Mérés: Wi-Fi + kliens, le- és visszacsatlakozással (a felhasználó futtatta)

**Fájlok:** `tools/meres_21.jsonl`, `tools/meres_21_meta.json`, `tools/meres_21_osszesito.md`,
`tools/meres_21_serial.log` (`tools/meres_5perc.py --duration 120 --out tools/meres_21`)

A laptop 3-szor csatlakozott le és vissza. A naplóban (időpont a mérés kezdetétől):

| esemény | idő |
|---|---|
| lecsatlakozás (`reason 8` = ASSOC_LEAVE) | +4,87 s, +42,39 s, +49,09 s, +80,37 s (a +47,40 s-os visszacsatlakozás után 1,7 s-mal a macOS még egyszer kilépett) |
| visszacsatlakozás (+ DHCP-cím) | +11,26 s, +47,40 s, +51,72 s, +90,88 s |

**Eredmény:** **0 vészleállítás** (a 20. lépésben ugyanez 2 STALE-t okozott), log drop 0, a lecsatlakozás sora
`telem: … (összesen 0, reason 8)` a naplózó taszkon át jelent meg, `wifi:` INFO sor nincs.

| mennyiség | 20. lépés (5 perc) | 21. lépés (2 perc, 4 le-/visszacsatlakozás) |
|---|---|---|
| vészleállítás | 2 (STALE) | **0** |
| IMU eltérés min / max, late | ±59 µs, 47,5/s | ±42 µs, 23,1/s |
| ISR → taszk latencia átl / max | 13,74 / 72 µs | 13,36 / 55 µs |
| missed / drops (mérési ablakban) / spierr | 0 / 0 / 0 | 0 / 0 / 0 |
| szűrő max (falióra) | 8255 µs | 4362 µs |
| PID + keverő max (falióra) | 3408 µs | 4013 µs |
| **ctrl_step max (falióra)** | 3447 µs | **15 390 µs** |
| `tcpip` min. szabad stack | 1992 B (3072-ből) | **3088 B** (4096-ból) |
| Core 0 / Core 1 terhelés átl | 30,6 / 3,7 % | 27,0 / 3,5 % |
| UDP `att` vesztés | 0,007 % | 0,225 % (a 4 szünet alatt a drón nem küld; ENOMEM tx_err 2 a +48,95 s-os gyors újracsatlakozáskor) |

**A 15,4 ms-os `ctrl_step` csúcs – mikor és miért?**
- **+27,65 s**-nál jött (boot 44,68–45,68 s ablak), **stabil kapcsolat közben**: 16 s-mal az előző
  visszacsatlakozás után és 15 s-mal a következő lecsatlakozás előtt. Ebben az ablakban nincs semmilyen más naplósor
  és Wi-Fi esemény, a vészleállítás és a log drop 0.
- Ugyanebben az ablakban a szűrő max 149 µs, a PID+keverő max 40 µs. A 15,4 ms tehát a `ctrl_step` többi részében
  (biztonsági ellenőrzés, `motor_set`) **kiszorításként** telt el: a feldolgozó (prio 5) nem futott, mert a Core 0-n
  magasabb prioritású munka (Wi-Fi meghajtó prio 23, lwIP prio 18, megszakítások) futott. A `motor_set` nem vár
  (`xSemaphoreTake(…, 0)`). A telemetria `att` folyamában a csúcs környékén 36 ms-os küldési késés látszik
  (t_us 44,51 s), ami ugyanerre utal.
- A le-/visszacsatlakozások most csak **2–8 ms**-os csúcsokat okoztak (+5,66 s: 7,9 ms; +11,66 s: 5,3 ms; +52–53 s:
  2,5–4,2 ms), naplózás nélkül.
- **Következtetés:** a naplózás javítása megszüntette a csatlakozáshoz kötött STALE-t, de a Core 0-n a Wi-Fi miatt
  a feldolgozó **bármikor** kiszorulhat 15 ms-ig. Ez 4,6 ms-ra van a 20 ms-os STALE-határtól. Ezt a 2. feladat
  (feldolgozó a Core 1-re) szünteti meg; az összehasonlításban a `ctrl_step` max kiemelt szempont.

**Mellékmegfigyelés – boot közbeni WARN-áradat és 33 eldobott minta:** a mérés indításakor a soros port resetelte a
lapot, a laptop pedig még a régi kapcsolatot használta. Az AP 1,06–1,54 s között **85 db**
`W wifi:no need to send deauth when softap is sending deauth` sort írt **szinkron**, a `wifi` taszkból (prio 23):
≈5 kB ≈ 0,45 s, amíg a Core 0 foglalt. Közben a 256 mélységű IMU-sor megtelt → **33 minta eldobva** (drops 33 a
boot óta, a mérési ablakban 0). Ez a giroszkóp kalibrációja alatt volt, még a szabályozó indulása előtt (a
kalibráció átlagol, ezért nem hamisult meg). A WARN szint a felhasználó kérése; a 2. feladat után a feldolgozó
a Core 1-en van, ott ez sem érinti. Ha mégis zavarna: `wifi` → `ESP_LOG_ERROR`.

## 2026-12-11 – 22. lépés: kísérlet – a feldolgozó a Core 1-en (prio 15), menuconfigban kapcsolható

**Fájlok:** `main/Kconfig.projbuild`, `main/proc_task.h`, `main/proc_task.c`, `main/log_task.h`, `main/log_task.c`,
`main/telemetry.h`, `main/telemetry.c`, `tools/meres_5perc.py`, `sdkconfig`, `DEVLOG.md`

**Miért:** a 21. lépés mérésében a feldolgozó (Core 0, prio 5) `ctrl_step`-je stabil Wi-Fi kapcsolat mellett is
15,4 ms-ig kiszorult. Ez 4,6 ms-ra van a 20 ms-os STALE-határtól. A Core 1-en csak az IMU taszk fut (3,5%).

**Változások:**
- `Kconfig`: új választás, **Drone RTOS → Feldolgozó taszk elhelyezése**: `PROC_ON_CORE0` (Core 0, prio 5, a régi) vagy
  `PROC_ON_CORE1` (Core 1, prio 15, az IMU (20) alatt). A `proc_task.h` ebből állítja a magot és a prioritást.
- Új mérőszám: **minta kora** a `ctrl_step` hívásakor (`now − s.t_us`, ablakonkénti max). Ez közvetlenül a
  STALE-határhoz mért tartalék, és benne van a kiszorítás is, akár a `ctrl_step` előtt, akár közben történt. Megjelenik
  a `PROC` sorban (`minta kora max … us`), a `tim` csomagban (`age_max`, mellette `cs_max` = ctrl_step max és
  `estops`), és a `meres_5perc.py` összesítőjében. A telemetria a teljes `log_status_t`-t kapja (egy paraméter
  helyett öt), a küldőpuffer 512 → 640 B.
- A Core 1-es elrendezésben a feldolgozót az IMU taszk (prio 20) és a megszakítások előzhetik meg. Az IMU-t a
  feldolgozó nem késleltetheti: alacsonyabb a prioritása, és csak rövid kritikus szakaszai vannak (queue, postaládák).
  A naplózás és a telemetria-küldés a Core 0-n marad (a naplózó taszkon és a postaládákon át).

**Összehasonlítás, kliens nélkül** (65 s, 500 Hz, Wi-Fi AP be, sysmon LIGHT 10 s, 57 db 1 s-os ablak; a bootolás
utáni 8 s kihagyva):

| mennyiség | Core 0, prio 5 | **Core 1, prio 15** |
|---|---|---|
| IMU eltérés min / max | −24 / +24 µs | −20 / +20 µs |
| IMU late (> 2 µs) | 3,5/s | 4,2/s |
| ISR → taszk latencia átl / max | 12,99 / 36 µs | 13,02 / 33 µs |
| missed / drops | 0 / 0 | 0 / 0 |
| szűrő átl / max | 8,02 / 580 µs | **6,05 / 8,0 µs** |
| PID + keverő átl / max | 5,07 / 855 µs | **3,83 / 3,9 µs** |
| ctrl_step max | 1462 µs | **38 µs** |
| **minta kora max** (STALE-határ 20 000 µs) | 1225 µs (ablakonkénti medián 555) | **99 µs** (medián 90) |
| Core 0 / Core 1 terhelés | 12,4 / 3,5 % | 10,0 / 6,2 % |
| proc CPU, min. szabad stack | 2,94 %, 2704 B | 2,83 %, 2624 B |
| vészleállítás | 0 | 0 |

- Az **IMU időzítése nem változott** (a különbségek az ablakok közötti szórásban vannak). A feldolgozó nem zavarja az
  IMU-t, ahogy a prioritásokból várható.
- A feldolgozás a Core 1-en **determinisztikus**: a szűrő max 8 µs (átl. 6), a PID+keverő 3,83–3,9 µs, szórás
  nélkül. Ez éppen a run time stats nélküli, IRAM-ból mért érték (19. lépés). **A 19. lépés „cache-hatása”
  (PID átl. 4 → 8,5 µs) tehát nem a run time stats-ból jött, hanem abból, hogy a Core 0 flash-cache-ét a Wi-Fi és a
  naplózás kódja folyamatosan kiszorította.** A Core 1 cache-ében csak az IMU és a feldolgozó kódja van.
- A minta kora a Core 0-n már kliens nélkül is 0,5–1,2 ms (a `log`, `wifi` és `esp_timer` taszkok, valamint a
  megszakítások miatt). A Core 1-en 90–99 µs: ISR latencia 13 + SPI 37 + szűrő + magon belüli queue-átadás.
- Core 1 terhelés 3,5 → 6,2%, Core 0 12,4 → 10,0%. Mindkét mag bőven tartalékkal fut.

**Kliens mellett (Wi-Fi + le-/visszacsatlakozás):**

| mennyiség | Core 0, prio 5 (21. lépés, `meres_21`) | Core 1, prio 15 |
|---|---|---|
| IMU eltérés, late | ±42 µs, 23,1/s | ±46 µs, 15,0/s |
| ISR → taszk latencia átl / max | 13,36 / 55 µs | 13,19 / 59 µs |
| szűrő / PID / ctrl_step max | 4362 / 4013 / **15 390 µs** | **8,0 / 3,9 / 51 µs** |
| minta kora max (STALE-határ 20 ms) | (nem mértük; ≥ 15,4 ms) | **130 µs** |
| Core 0 / Core 1 terhelés | 27,0 / 3,5 % | 22,7 / 6,3 % |
| vészleállítás / log drop | 0 / 0 | 0 / 0 |

(`tools/meres_22*`, a felhasználó futtatta: 120 s, Wi-Fi kliens, le- és visszacsatlakozással.)

**Döntés: alapértelmezés a Core 1, prio 15** (a kliensmérés megerősítette). Kliens mellett a `ctrl_step` max
15,4 ms → 51 µs, a STALE-tartalék ≈4,6 ms → ≈19,9 ms. Indoklás:
1. A szabályozó hurok az egyetlen időkritikus fogyasztó; a Core 1-en semmi sem előzheti meg, ami nem a mintavételhez
   tartozik. A Wi-Fi meghajtó (prio 23), az lwIP és a naplózás a Core 0-n marad.
2. A minta kora 12-szer kisebb, és ami fontosabb: nem függ a Wi-Fi forgalomtól. A STALE vészleállítás így valódi
   hibát jelez (IMU/SPI leállás), nem hálózati terhelést.
3. Az IMU időzítését nem rontja, a CPU-költség ugyanaz, csak a másik magon.
4. Ellenérv: a Core 1 terhelése nő, és egy jövőbeli Core 1-es, a feldolgozónál magasabb prioritású taszk már
   befolyásolná a szabályozót (ezt mutatja be a 3. feladat STRESS módja).

## 2026-12-11 – 23. lépés: bemutató mód (STRESS_LOW / STRESS_HIGH / STRESS_OFF), menuconfigban kapcsolható

**Fájlok:** `main/demo.h`, `main/demo.c` (új), `main/Kconfig.projbuild`, `main/CMakeLists.txt`, `main/main.c`,
`main/telemetry.c`, `main/sysmon.c`, `tools/telemetry_plot.py`, `docs/bemutato.md` (új), `sdkconfig`, `DEVLOG.md`

**Mit csinál:**
- `CONFIG_DEMO_MODE` (Kconfig, **alapból KI**; a bemutatóhoz a `sdkconfig`-ban most be van kapcsolva). Bekapcsolva
  egy `stress` taszk indul a Core 1-en, amely parancsra terhel:
  - `STRESS_LOW`: prio 10 (az IMU (20) és a feldolgozó (15) alatt), 9 ms busy-wait + 1 tick alvás (≈90%, az IDLE1
    is fut, így a task watchdog nem jelez).
  - `STRESS_HIGH`: kb. 10 ms-onként véletlen fázis (0–2 ms várakozás prio 10-en), majd **1,5 ms busy-wait prio
    21-en** (`vTaskPrioritySet`), utána vissza prio 10-re. A véletlen fázis miatt a blokk a 2 ms-os IMU-mintákat
    változó mértékben késlelteti (fix fázisnál a tick és a gptimer közös órája miatt mindig ugyanazt a pontot érné).
  - `STRESS_OFF`: leállítás; bármelyik mód **10 s után magától leáll** (`demo: … letelt -> automatikus leállítás`).
  - Állapot: `_Atomic` mód + határidő; a parancs (telemetria vagy soros taszk, Core 0) átírja, és
    `xTaskNotifyGive`-val felébreszti a taszkot. Naplózás `log_postf`-fel (nem blokkol).
- Parancsút: UDP (a telemetria fogadó ciklusa, `STRESS_*` → `demo_command`), és **tartalékként a soros konzol**
  (`democmd` taszk, Core 0, prio 1: ROM-os, nem blokkoló FIFO-olvasás 50 ms-onként, UART driver nélkül).
- `tim` csomag: `mode`, `mode_left`. A sysmon LIGHT listája: `stress`, `democmd`.
- `telemetry_plot.py`: billentyűk **L/1** LOW, **H/2** HIGH, **O/0** OFF, **S** STATS (a matplotlib saját
  billentyűi ki vannak kapcsolva, pl. az `l` = log skála, az `s` = mentés). Felső sor nagy betűvel:
  `MÓD: … | IMU jitter max … µs late …/s lat max … µs`, zöld/narancs/piros.
- Forgatókönyv: `docs/bemutato.md`.

**Mérés** (a parancsokat soros porton küldtem, Wi-Fi AP be, kliens nélkül, feldolgozó a Core 1-en; 1 s-os ablakok):

| állapot | ablak | IMU jitter min / max | late | ISR→taszk lat átl / max | missed | minta kora max | ctrl_step max | Core 1 terhelés |
|---|---|---|---|---|---|---|---|---|
| nincs terhelés (OFF) | 12 | −21 / +21 µs | 3,1/s | 13,0 / 34 µs | 0 | 99 µs | 52 µs | 6,2–7,3 % |
| STRESS_LOW | 9 | −21 / +21 µs | 3,2/s | 13,0 / 34 µs | 0 | 100 µs | 54 µs | **91,7 %** (stress 85%) |
| STRESS_HIGH | 14 | **−1512 / +1512 µs** | **153/s** | **124 / 1523 µs** | 0 | 104 µs | 58 µs | ≈20 % |

- **LOW:** az IMU időzítése bitre ugyanaz, mint terhelés nélkül, pedig a Core 1 92%-on fut. A prioritásos preemptív
  ütemezés pontosan ezt garantálja.
- **HIGH:** a jitter a blokkhosszig (1,5 ms) nő, a LED 0,7 s-on belül gyors villogásra vált (`led: HIBA … eltérés>100us
  +102`), STRESS_OFF után 3 s-mal visszaáll. Minta nem vész el (a blokk < 2 ms periódus), vészleállítás 0.
- **Vészleállítás HIGH alatt:** a feldolgozó a blokkok között fut; a minta kora 104 µs, ami messze a 20 ms-os
  STALE-határ alatt van. A TILT-ág ugyanígy lefut (a dőlés élőben, a bemutatón látszik).
- Önleállítás mindkét módban 10,0 s után ✔, kézi `STRESS_OFF` ✔, `STATS` ✔.
- A grafikont kamu drónnal (UDP, localhost) teszteltem: a billentyűk elküldik a parancsot, a felirat megjelenik.
  Valódi Wi-Fi-n a bemutatón derül ki.

## 2026-12-11 – 24. lépés: motorláb-azonosító diagnosztikai mód (kimenetet hajt, szigorú határokkal)

**Fájlok:** `main/diag_motor.h`, `main/diag_motor.c` (új), `main/Kconfig.projbuild`, `main/CMakeLists.txt`,
`main/main.c`, `DEVLOG.md`

**Körülmények (a felhasználó):** az ESP USB-ről megy, a motorok tápja labortáp (3,7 V, 0,5 A áramkorlát); a
légcsavarok **fent vannak**, a drón az asztalhoz rögzítve.

**Mit csinál:** `CONFIG_DIAG_MOTOR_ID` (alapból KI). Az `app_main` **legelső** lépéseként fut, és nem tér vissza (a
normál firmware nem indul). A GPIO 12–15 0 szintű kimenet, belső lehúzóval is.
- Parancsok soros konzolon: `PULSE <láb>`, majd 15 s-on belül `IGEN <láb>` (két lépés, a lábnak egyeznie kell);
  `STOP` (azonnal minden 0, a függő kérés törlődik), `MEGSE`, `ALLAPOT`. Csak a 12–15-ös láb fogadható el.
- Impulzus: **10%** (102/1024), 10 kHz, egyetlen láb. **A végét a LEDC hardver zárja le:** egylépéses fade
  10% → 0, 950 periódus (95 ms) után. Ha a CPU közben lefagy, a kimenet akkor is 0-ra megy. Mellette szoftveres őr
  98 ms-nál, utána `ledc_stop` és a láb vissza 0 szintű GPIO-ra. Impulzus közben bármely karakter (a sorvége
  kivételével) azonnal megszakítja. `esp_register_shutdown_handler` → szoftveres újraindításkor is 0.
- Hibák a próbák közben (motortáp nélkül): (1) az `IGEN` sor végi `\n` megszakította az impulzust 0,3–6 ms után →
  a CR/LF már nem szakít meg; (2) a hardveres lezárás csak az első impulzusnál működött, mert a fade a 10% beíródása
  előtt indult → 300 µs várakozás a beírás után, és a kitöltés visszaolvasása.

**Ellenőrzés motortáp nélkül (0 V):** mind a 4 lábon impulzus: kitöltés induláskor és 50 ms-nál 102, **hardveres
lezárás 95,4–95,6 ms-nál**, összesen 98,1–98,2 ms, utána mind a 4 láb 0. Megszakítás billentyűvel 1,1 ms után ✔,
STOP ✔ (utána az `IGEN` elutasítva), hibás láb (`PULSE 2`) elutasítva ✔, eltérő láb a megerősítésben elutasítva ✔,
15 s-os lejárat ✔.

## 2026-12-11 – 25. lépés: motorlábak azonosítva, keverő beállítva; az USB is táplálja a motorokat

**Fájlok:** `main/control.h`, `main/Kconfig.projbuild`, `sdkconfig`, `docs/rendszerleiras.md` (3.9, 4, 5, 7),
`DEVLOG.md`

### ⚠ Biztonsági tény: a motorok az USB-ről is áramot kapnak
A 24. lépés „motortáp nélküli” próbáin (labortáp kikapcsolva, **sőt leválasztva**) a motorok **megfordultak**, a
légcsavarok fent voltak (a drón rögzítve). A motorág tehát az USB-ről is kap tápot, valószínűleg a **B5819W**
diódákon át jut az USB 5 V a VBAT-ágra. Az én tervem („motortáp ki → biztonságos próba”) erre hibás feltevésre
épült. A próbák csak azért nem okoztak gondot, mert az impulzusok rövidek (≤ 100 ms) és 10%-osak voltak, és a drón
rögzítve volt. Mostantól:
- a „nincs akku / labortáp ki” **nem biztonsági állapot**; amíg az USB be van dugva, van motorfeszültség;
- csak a firmware-szintek védenek (lábak 0-n, `MOTOR_ALLOW_ARM=n`, ARMED KI). Kimenetet hajtó kísérlet csak
  rögzített drónnal, kezek távol, rövid, hardveresen lezárt impulzussal; ha lehet, légcsavar nélkül vagy kihúzott
  motorcsatlakozóval;
- flasheléskor és bootoláskor, a `motor_init()` előtt csak a gate-ek külső 10 kΩ-os lehúzói tartják 0-n a
  MOSFET-eket.
A rendszerleírás 4. fejezetébe figyelmeztetésként bekerült.

### Tesztsorrend a naplóból (megerősítve)
| futás | impulzusok sorrendben | hossz |
|---|---|---|
| `run_diag` | 12, 13, 14, 15, 12 | 0,3–6,5 ms (a sorvége megszakította, alig látható) |
| `run_diag2` | **12, 13, 14, 15, 12** | 100,1 / 100,1 / 100,2 / 100,2 ms, az utolsó 12-es 6,2 ms (megszakítás-teszt) |
| `run_diag3` | **12, 13, 14, 15, 12** | 98,1–98,2 ms, hardveres lezárás 95,4–95,6 ms-nál |
| `run_diag4` | 13 | 1,1 ms (megszakítás-teszt) |

(Megjegyzés: a `run_diag2` 13–15-ös impulzusai 0,1–0,2 ms-mal túllépték a 100 ms-ot, ezért lett az őr 98 ms.)

A felhasználó által látott sorrend (az orr, a 机头, tőle elfelé): **bal hátsó → jobb hátsó → bal első → jobb első →
bal hátsó**. Ez megegyezik a 12 → 13 → 14 → 15 → 12 sorrenddel:

| GPIO | hely | motor (`CTRL_MOTOR_LAYOUT`) | mért forgás (felülről) | tervezett (quad-X) |
|---|---|---|---|---|
| 15 | elöl-jobb | M1 | CW | CW |
| 13 | hátul-jobb | M2 | CCW | CCW |
| 12 | hátul-bal | M3 | **CCW** | **CW** ✗ |
| 14 | elöl-bal | M4 | CCW | CCW |

**Forgásirány:** quad-X-hez az átlós pároknak azonosan kell forogniuk (elöl-bal = hátul-jobb, elöl-jobb = hátul-bal).
A mért 3 CCW + 1 CW esetén az egyetlen olyan javítás, amely egy motort érint, a **hátul-bal (GPIO12, M3) megfordítása**
(ennek a vezetékei láthatóan cserélve vannak). **Nyitott, repülés előtt kötelező:** a hátul-bal motor bekötését
megfordítani, és rögzített, rövid próbán ellenőrizni (a légcsavar típusával együtt). A keverő a tervezett irányokkal
számol (új `rot` mező, a yaw-keveréshez; most még nem használt).

**Beállítás:** `sdkconfig`: `MOTOR_GPIO_1=15`, `_2=13`, `_3=12`, `_4=14`; `MOTOR_ALLOW_ARM` továbbra is **n**, az ARMED
KI. A `motor_init()` (az `app_main` első lépése) mostantól 0 kitöltésű, 20 kHz-es PWM-mel aktívan 0-n tartja a 4
gate-et. Kconfig-promptok: a motorhely és az azonosított láb. A `DIAG_MOTOR_ID` kikapcsolva, a `DEMO_MODE` bekapcsolva
(bemutatóhoz).

**Nyitott még:** az MPU x tengelye valóban a 机头 felé néz-e. Száraz ellenőrzés: jobbra döntésnél a jobb oldali
motorok (M1, M2) parancsa nőjön a grafikonon. Ehhez nem kell motor.

**Visszaflashelve a bemutató firmware** (bemutató mód be, feldolgozó a Core 1-en, motorlábak beállítva), 30 s-os
ellenőrzés: `motor: PWM mód: M1..M4 = GPIO15/13/12/14, 20000 Hz, minden kitöltés 0, ARMED KI (élesítés letiltva)`,
a PWM végig 0,00 (DISARMED), IMU ±19 µs, late 4,8/s, lat 13,0/32 µs, missed/drops 0, szűrő max 13,9 µs, PID 3,8 µs,
minta kora max 112 µs, vészleállítás 0.

## 2026-12-11 – 26. lépés: tilt-demo mód – dőlésre reagáló motorok (külön mód, a PID mellett)

**Fájlok:** `main/tilt_demo_core.h/.c` (új, tiszta logika), `main/tilt_demo.h/.c` (új), `main/motor.h/.c`,
`main/proc_task.c`, `main/telemetry.c`, `main/demo.c`, `main/main.c`, `main/Kconfig.projbuild`,
`main/CMakeLists.txt`, `tools/telemetry_plot.py`, `tools/test_tilt_demo.c` (új), `docs/tilt_demo.md` (új),
`docs/rendszerleiras.md`, `sdkconfig`, `DEVLOG.md`

**Cél (a felhasználó):** nem kell valódi szabályozás, csak egy látványos bemutató valódi motorforgással. A
légcsavarok fent vannak, a drónt kézben tartja. A meglévő PID, keverő és vészleállítás nem módosulhat.

**Felépítés:**
- `CONFIG_TILT_DEMO` (alapból **n**; a bemutatóhoz a `sdkconfig`-ban **y**). Kikapcsolva minden új kód kiesik
  (`#if`); a telemetria `ctl` csomagjában ilyenkor `"td":"OFF"` jelenik meg, más eltérés nincs.
- **`control.c` (PID, keverő, vészleállítás) érintetlen.** A tilt-demo a feldolgozóban a `ctrl_step` **után** fut
  (`tilt_demo_step`), a keverő geometriáját (`CTRL_MOTOR_LAYOUT`) csak olvassa.
- Kitöltés: a sarok lesüllyedése `roll·(−sy) + pitch·sx` (a keverővel azonos előjel-konvenció: roll > 0 = jobb oldal
  le, pitch > 0 = orr le). 5° holtsáv, 30°-nál 20%, felül 20%-nál levágva (NaN → 0).
- **Motor driver:** külön kimeneti út (`motor_demo_arm/_set/_is_armed`, saját atomic flag). A PID élesítése
  (`motor_arm`, `MOTOR_ALLOW_ARM=n`) továbbra is tiltva. Amíg a demó él, a `motor_set()` (PID) nem ír a kimenetre. A
  `motor_disarm()` (a fő vészleállítás is) a demót is leállítja. A driver a demó kitöltését **20%-nál külön is
  levágja.**
- **Élesítés kétlépcsős** (UDP): `TD_ARM_REQ` (T billentyű), majd 5 s-on belül `TD_ARM_CONFIRM` (Y). Feltétel
  mindkét lépésnél: |roll|, |pitch| < 5°, |szögsebesség| < 20 °/s, friss IMU, friss laptop-parancs, a fő szabályozó
  nincs vészleállításban. Soros porton csak a `TD_DISARM` fogadható el, élesítés nem.
- **DISARM** (minden ágon `motor_disarm` → mind a 4 kimenet 0): bármely billentyű (`TD_DISARM`, háromszor küldve),
  300 ms-nál régebbi laptop-parancs (a kliens 100 ms-onként `TD_HB`-t küld), dőlés > 60°, 30 s, IMU-kiesés, a fő
  szabályozó vészleállítása, ismeretlen `TD_` parancs, a driver és a demó állapotának eltérése. Induláskor
  (`motor_init`) mindig DISARMED. **Független őr:** `esp_timer` 20 ms-onként (Core 0). Ha a feldolgozó 50 ms óta nem
  futott, vagy elmaradt a heartbeat, vagy letelt a 30 s, DISARM-ol.
- Párhuzamosság: az állapotot `portMUX` spinlock védi (parancs: telemetria taszk, Core 0; lépés: feldolgozó,
  Core 1; őr: `esp_timer` taszk). A spinlock alatt nincs naplózás és nincs motorhívás.
- Grafikon: fent nagy betűkkel `DISARMED / PENDING / ARMED` + M1–M4 tényleges kitöltése (zöld, narancs, piros). Alatta
  az üzenet (pl. elutasítás oka), a hátralévő idő és a dőlésből számolt kitöltés (DISARMED-ben is → **száraz
  ellenőrzés** élesítés nélkül). Billentyűk: T, Y; **minden más billentyű → TD_DISARM**, DISARMED-ben utána a régi
  funkció (L/H/O/S); ARMED alatt csak STOP.

**Ellenőrzés (motor nélkül, mert a motorok az USB-ről is kapnak tápot):**
- **Host egységteszt** (`tools/test_tilt_demo.c`, a firmware-rel azonos `tilt_demo_core.c`): holtsáv, oldalak
  (jobbra M1+M2, balra M3+M4, előre M1+M4, hátra M2+M3), 17,5°-nál 10%, 20%-os plafon, NaN, élesítési feltételek
  (heartbeat, vízszint, nyugalom, IMU, fő vészleállítás), megerősítés kérés nélkül / késve / ferdén, lejárt kérés,
  heartbeat 299,999 ms OK / 300,001 ms DISARM, > 60°, IMU-kiesés, fő vészleállítás, 30 s → **MIND OK**.
- Fordítás `TILT_DEMO=n` és `=y` mellett hiba és figyelmeztetés nélkül.
- Kliens (kamu drónnal, localhost): T → `TD_ARM_REQ`, Y → `TD_ARM_CONFIRM`, ARMED alatt L / Shift → csak
  `TD_DISARM` ×3, DISARMED-ben L → `TD_DISARM` ×3 + `STRESS_LOW`; heartbeat 100 ms-onként, legnagyobb kihagyás 146 ms.
- Élesítéssel járó próbát **én nem futtatok**: a motorok forognának. A forgatókönyv: `docs/tilt_demo.md` (flashelés,
  labortáp, **száraz ellenőrzés** élesítés nélkül, majd élesítés).

**Nyitott:** az MPU tengelyeinek iránya a 机头-hoz képest. A száraz ellenőrzés ezt mutatja meg; ha nem stimmel, nem
szabad élesíteni.

---

## 2026-12-11 – 27. lépés: takarítás a beadáshoz, README, rendszerleírás Mermaid-ábrákkal

**Mentés előtte:** a teljes fejlesztési állapot a **`fejlesztes-teljes`** annotált git tagben van (`fc3a4c8`).
A takarítás új commitban történt, a történet megmaradt.

**Kikerült (a tagben megvan):**
- `main/diag_gpio.*` (GPIO-lábvizsgálat), `main/diag_motor.*` (motorláb-azonosító mód), az SPI-benchmark
  (`main.c`), a `DIAG_GPIO_SCAN`, `DIAG_MOTOR_ID`, `PROC_LAYOUT` és `SYSMON_METHOD` Kconfig-opciók; a sysmon FULL
  (`uxTaskGetSystemState`) ága; a `CMakeLists.txt`-ből az `esp_adc` függőség.
- Nyers mérési adatok: `tools/meres_5perc|21|22.{jsonl,_serial.log,_meta.json}`, `tools/meres_C.jsonl`
  (a `.gitignore` ezentúl kizárja: `tools/*.jsonl`, `tools/*_meta.json`, `*.log`).
- Szerkesztő-/konténerbeállítások a repóból (`.vscode/`, `.devcontainer/`, `.clangd`; helyben megmaradtak,
  `.gitignore`-ban).

**Változott:**
- `main/proc_task.h`: a feldolgozó fixen **Core 1, prio 15** (a 22. lépés mérése alapján).
- `main/sysmon.*`, `main/telemetry.c`: csak LIGHT lekérdezés; a `sys` csomag `method` mezője fixen `"light"`.
- `main/tilt_demo.c`: ha a független őr (`esp_timer`) nem indul, a tilt-demo **nem élesíthető** (eddig csak
  naplózott volna).
- `sdkconfig.defaults`: a bemutatóhoz szükséges beállítások (motorlábak 15/13/12/14, `DEMO_MODE`, `TILT_DEMO`,
  `MOTOR_ALLOW_ARM` nincs beállítva, 4 MB flash, `tcpip` Core 0, 4 KB stack). Ellenőrizve: a defaults-ból generált
  `sdkconfig` azonos a használttal.
- Elavult kommentek javítva (`main.c` queue-méretezés, `log_task.h`, `telemetry.h` prioritások).
- **Új:** `README.md` (cél, hardver, taszkok, architektúra, egy minta útja, fordítás, bemutatók, mérések,
  biztonság, korlátok). **`docs/rendszerleiras.md` átírva** a letisztított kódhoz, Mermaid-ábrákkal: architektúra a
  szinkronizációs eszközökkel, indítás hibaágakkal, egy minta útja hibaágakkal, háttértaszkok.

**Ellenőrzés (flashelés NÉLKÜL – motortáp és légcsavarok miatt):**
- `idf.py fullclean build`: hiba és figyelmeztetés nélkül; app 0xd1810 B, a partíció 18%-a szabad.
- `tools/test_tilt_demo.c` host-teszt: **MIND OK**. `py_compile` a Python eszközökre: OK.
- A lapon továbbra is a 26. lépés firmware-je fut (funkcionálisan azonos; a kivett részek ott sem voltak aktívak,
  az egyetlen viselkedésbeli eltérés az őr-indítási hiba kezelése).

---

## 2026-12-11 – 28. lépés: beadandó dokumentum és nyilvános repó

**Fájlok:** `docs/beadando.md` (új), `README.md`, `docs/rendszerleiras.md`, `DEVLOG.md`

- `docs/beadando.md`: önmagában megálló beadandó (címlap, cél, hardver, architektúra és két működési ábra
  Mermaidben, taszkok, szinkronizáció, bemutató módok, mérések és értékelés, biztonság, korlátok,
  továbbfejlesztés, a fejlesztés fő hibái és javításaik).
- Nyilvános repó: **https://github.com/M8gr8/drone-rtos-esp32-beadando**, benne csak a letisztított állapot egyetlen
  commitban (a szerző a GitHub noreply címe). A teljes történet és a `fejlesztes-teljes` tag a privát
  `drone-rtos-esp32` repóban maradt.
- Firmware nem változott; nem flashelve.

---

## 2026-12-11 – 29. lépés: beadandó PDF (Mermaid → SVG, md-to-pdf)

**Fájlok:** `docs/img/abra1–3.mmd` + `.svg`, `docs/img/mermaid-config.json`, `docs/img/pdf.css`,
`docs/beadando.md`, `docs/Fonyodi_Mate_BeagyII_drone_rtos.pdf`; a `~szám` → `≈szám` csere a Markdown-fájlokban.

- A 3 ábra forrása külön `.mmd` fájlba került, és át lett rendezve, hogy egy A4-es oldalra férjen: architektúra
  (TB, a közös állapot középen, 987×1405), indítás (`app_main` + a proc és a telem taszk egymás mellett,
  1090×1135), egy minta útja (az ISR/imu és a proc két oszlopban, 1145×1008). Renderelés:
  `mmdc -i abraN.mmd -o abraN.svg -t default -b white -c mermaid-config.json` (sortörés 260 px).
- A `beadando.md`-ben a Mermaid-blokkok helyén a képek vannak.
- PDF: `md-to-pdf beadando.md --stylesheet img/pdf.css --document-title "…" --pdf-options '{"format":"A4","margin":…20mm…}'`,
  11 pt, ábra/táblázat/kód nem törik, a cím és a bevezető mondat nem szakad el attól, amit bevezet.
  **10 oldal.**
- **Talált hiba:** a `~13 µs … ~40 µs` párokat a Markdown (GFM, a GitHub is) áthúzásként jelenítette meg.
  Javítás: minden szám előtti egyes `~` → `≈` (README, docs, DEVLOG).
- Eszközök: hordozható Node a scratchpadben (a rendszerre semmi nem települt), `@mermaid-js/mermaid-cli`,
  `md-to-pdf`. Firmware nem változott; nem flashelve.

---

## Összefoglaló

**Mi készült el:** egy kétmagos FreeRTOS firmware, ahol a Core 1 a valós idejű lánc (gptimer ISR → task
notification → IMU taszk prio 20 → queue → feldolgozó prio 15), a Core 0 a kommunikáció és a megfigyelés (Wi-Fi
telemetria, naplózó taszk, LED, CPU-statisztika). Az IMU 500 Hz-en, SPI-on, 14 bájtos burstben olvasódik; a
komplementer szűrő roll/pitch szöget becsül; a szabályozó vészleállítással (TILT > 60°, STALE > 20 ms), PID-del és
quad-X keverővel számol, de a PID élesítése tiltva. Két bemutató mód: CPU-terhelés a prioritások szemléltetésére
(L/H/O/S) és a dőlésre reagáló tilt-demo (T → Y, max. 20%, sokszoros DISARM-védelem).

**Fő eredmények:** IMU-eltérés Wi-Fi nélkül ±1 µs, teljes terhelés mellett ±46 µs, sosem 100 µs fölött; 0
tickvesztés és eldobott minta egyetlen mérésben sem; a feldolgozó Core 1-re költözésével a `ctrl_step`
legrosszabb ideje 15,4 ms-ról 51 µs-ra, a minta kora 130 µs-ra csökkent, vészleállítás nélkül Wi-Fi
újracsatlakozások mellett is.

**Fontos tanulságok:**
1. A szinkron soros kiírás a hívó taszkot blokkolja → külön, alacsony prioritású naplózó taszk kell (15. lépés).
2. A Wi-Fi indítása és eseményei a Core 0-t több tíz ms-ra is lefoglalhatják → a valós idejű lánc a
   Core 1-re került (10., 21–22. lépés).
3. Az `uxTaskGetSystemState()` SMP-n hosszan fogja a kernel zárat → a CPU-statisztika rövid zárakkal készül
   (19. lépés).
4. **A motorok az USB-ről is kapnak tápot** → a „motortáp ki” nem biztonsági állapot; minden kimenetet hajtó
   próbát csak megerősítéssel, hardveresen lezárt impulzusokkal és rögzített drónnal szabad végezni (25. lépés).

**Nyitott:** a hátul-bal motor (M3) fordított forgásiránya, az MPU tengelyeinek igazolása (tilt-demo száraz
ellenőrzés), akku és repülés, PID-hangolás.
