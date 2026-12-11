# drone_rtos – rendszerleírás

ESP32 mini drón, FreeRTOS alapú többtaszkos firmware (BeágyII házi feladat).
A dokumentum a rendszer **jelenlegi, letisztított** állapotát írja le: mi a feladata az egyes moduloknak, hogyan
működnek, hogyan kommunikálnak egymással, és mire hogyan reagálnak. A lépésenkénti fejlesztést, a döntések
indoklását és a nyers méréseket a `DEVLOG.md` tartalmazza. A fejlesztés közbeni diagnosztikai kód a
`fejlesztes-teljes` git tagben maradt meg (lásd 3.14).

---

## 1. Áttekintés

| | |
|---|---|
| Mikrovezérlő | ESP32-WROOM-32 (rev v1.1, 2 mag, 240 MHz, 4 MB flash) |
| Szoftver | ESP-IDF v6.1.1, FreeRTOS (SMP, `CONFIG_FREERTOS_HZ=100` → 10 ms tick) |
| IMU | MPU-6500 (WHO_AM_I = 0x70; gyorsulásmérő + giroszkóp), SPI-on |
| Motorok | 4 db coreless motor, AO3416 N-MOSFET-ekkel, a gate-eken 10 kΩ lehúzó; GPIO 15 / 13 / 12 / 14 |
| Táp | USB (fejlesztés), labortáp a motorágra; akku nincs. **Az USB is táplálja a motorokat** (4. fejezet) |
| Kommunikáció | USB-soros konzol (CH340, 115200 baud) és Wi-Fi SoftAP + UDP telemetria |

**A rendszer feladata:** az IMU mintavételezése szigorú, timer-vezérelt ütemezéssel (500 Hz), a dőlésszög becslése,
egy roll/pitch szögszabályozó (PID + keverő + vészleállítás) futtatása, naplózás soros porton és Wi-Fin, valamint az
időzítés és a CPU-terhelés folyamatos mérése. A PID kimenete **nem jut a motorokra** (élesítése tiltva,
`MOTOR_ALLOW_ARM=n`). Két bemutató mód van: a **bemutató mód** (CPU-terhelés és prioritások, motor nélkül) és a
**tilt-demo** (dőlésre reagáló motorok, max. 20%, kétlépcsős élesítés a laptopról).

---

## 2. Architektúra

### 2.1 Taszkok, magok, prioritások

A **Core 1** a valós idejű lánc: időzítő-megszakítás → IMU taszk → feldolgozó. A **Core 0**-n fut minden, ami
csak megfigyel vagy kommunikál (Wi-Fi, telemetria, naplózás, LED, CPU-statisztika). Így a Wi-Fi meghajtó hosszú,
magas prioritású futásai nem érik el a mintavételt és a szabályozót.

| taszk / ISR | mag | prioritás | ütem | feladat |
|---|---|---|---|---|
| gptimer ISR | 1 | megszakítás | 2000 µs | időbélyeg + az IMU taszk ébresztése |
| `imu` | 1 | **20** | 500 Hz (ISR ébreszti) | SPI olvasás, időzítésmérés, minta → queue |
| `proc` (feldolgozó) | 1 | **15** | mintánként (500 Hz) | kalibráció, dőlésszög, vészleállítás, PID, keverő, tilt-demo lépés |
| `stress` (bemutató mód) | 1 | 10 (HIGH-ban rövid ideig 21) | csak parancsra | szándékos CPU-terhelés a prioritások bemutatásához |
| `telem` | 0 | 4 | 50 Hz | Wi-Fi SoftAP, UDP telemetria, parancsok fogadása |
| `log` | 0 | 2 | eseményvezérelt | minden soros kiírás a valós idejű láncból |
| `led` | 0 | 1 | 10 Hz | heartbeat / hibajelzés (GPIO2) |
| `sysmon` | 0 | 1 | 10 s-onként vagy `STATS` kérésre | taszkonkénti CPU %, szabad stack, magterhelés |
| `democmd` (bemutató mód) | 0 | 1 | 50 ms | soros konzolos tartalék parancsút |
| tilt-demo őr (`esp_timer` callback) | 0 | 22 (`esp_timer` taszk) | 20 ms | független DISARM-őr |
| rendszer: `ipc0/1` 24, `wifi` 23, `esp_timer` 22, `sys_evt` 20, `tcpip` 18 | 0 (`ipc1`: 1) | – | – | ESP-IDF / Wi-Fi / lwIP (a `tcpip` Core 0-ra rögzítve) |

A prioritások logikája: ami a minta útjában van, az magasabb (`imu` 20 > `proc` 15), ami csak megfigyel, az
alacsonyabb (`telem` 4 > `log` 2 > `led`, `sysmon` 1). A hálózat és a soros kiírás így soha nem előzheti meg a
szabályozást. A feldolgozó azért van a Core 1-en, mert a Core 0-n (prio 5) a Wi-Fi-események ideje alatt a
`ctrl_step` akár 15,4 ms-ot is késett; a Core 1-en a legrosszabb 51 µs volt (6.2).

### 2.2 Architektúra és szinkronizáció

Az éleken a szinkronizációs eszköz szerepel. Folytonos nyíl: adat- vagy jelzésút, szaggatott: közös állapot elérése.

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
        DCMD["democmd<br/>prio 1"]
        WD(["tilt-demo őr<br/>esp_timer 20 ms"])
    end
    MOTOR[("motor driver<br/>LEDC 4 csatorna")]
    TDS[("tilt-demo állapot")]
    STATS[("IMU statisztika<br/>és health")]
    LAPTOP{{"laptop<br/>telemetry_plot.py"}}
    UART{{"soros konzol"}}

    ISR -->|"task notification<br/>+ atomic időbélyeg"| IMU
    IMU -->|"queue 256<br/>send 0 timeout"| PROC
    IMU -.->|"spinlock"| STATS
    STATS -.->|"spinlock"| PROC
    STATS -.->|"spinlock"| LED
    PROC -->|"mailbox<br/>overwrite / peek"| TELEM
    PROC -->|"queue 16<br/>send 0 timeout"| LOG
    PROC -.->|"mutex + atomic ARMED"| MOTOR
    PROC -.->|"spinlock"| TDS
    TELEM -.->|"spinlock"| TDS
    WD -.->|"spinlock"| TDS
    WD -.->|"motor_disarm"| MOTOR
    TELEM -->|"task notification<br/>STATS"| SYSMON
    SYSMON -.->|"spinlock<br/>utolsó jelentés"| TELEM
    TELEM -->|"task notification<br/>STRESS_*"| STRESS
    DCMD -->|"task notification"| STRESS
    TELEM <-->|"UDP"| LAPTOP
    LOG --> UART
    SYSMON --> UART
```

### 2.3 Szinkronizációs eszközök

| eszköz | API | ki → ki (mag) | mire | miért pont ez |
|---|---|---|---|---|
| **Task notification** | `vTaskNotifyGiveFromISR` / `ulTaskNotifyTake` | gptimer ISR → `imu` (1 → 1) | 500 Hz-es ébresztés | A leggyorsabb, legkisebb overheadű ISR → taszk jelzés, nincs külön kernelobjektum. Számlálóként működik: ha a taszk 1-nél nagyobb értéket kap, közben tick veszett el (`missed`). Egy fogadó van, így a notification egy-címzettes korlátja nem számít. |
| **Atomic** (32 bit) | `_Atomic uint32_t s_isr_t32` (relaxed) | gptimer ISR → `imu` (1 → 1) | az ISR időbélyege a latenciaméréshez | Egyetlen igazított 32 bites írás/olvasás (`s32i`/`l32i`), nem szakadhat. A notification értékébe nem kerülhet, mert ott a számláló szerepet venné el. (Korábban `volatile int64_t` volt, lásd 2.4.) |
| **Queue, 256 elem** | `xQueueSend(…, 0)` / `xQueueReceive(…, timeout)` | `imu` → `proc` (1 → 1) | IMU minták | Minden minta kell, sorrendben (a szűrő integrál): FIFO, érték szerinti másolással. A küldő 0 timeouttal hív, a valós idejű taszk sosem blokkol; tele sornál eldob és számol (`drops`). A fogadó timeoutja egyben a STALE vészleállítás időzítője (20 ms + 1 tick). |
| **Mailbox** (1 elemes queue) | `xQueueOverwrite` / `xQueuePeek` | `proc` → `telem` (1 → 0) | `att` 50 Hz, `ctl` 10 Hz, `tim` 1 Hz | Csak a **legfrissebb** állapot érdekes. Az overwrite sosem blokkol és sosem telik be, a lassabb hálózati fogyasztó nem foghatja vissza a feldolgozót. Az új adatot sorszám (`seq`) jelzi. |
| **Queue, 16 elem** | `xQueueSend(…, 0)` / `xQueueReceive(…, portMAX_DELAY)` | `proc`, `control.c`, `demo.c`, `tilt_demo.c`, Wi-Fi esemény-handler → `log` | soros kiírás | Minden üzenet kell (eseményeknél nem elég a legfrissebb), de a küldő nem várhat: tele sornál eldob és számol (`log drop`). A naplózó blokkolva vár, CPU-t nem fogyaszt. |
| **Spinlock** (`portMUX_TYPE`) | `taskENTER_CRITICAL(&mux)` | `imu` → `proc`, `led` (1 → 1, 0) | 1 s-os időzítési statisztika, `imu_health_t` | Több mezős struktúra, amelyet két mag ér el. A `vTaskSuspendAll` csak a saját magot védi, ezért spinlock kell. A szakasz egy struktúramásolás (< 1 µs). Mutex nem jó, mert az IMU taszk nem blokkolhat. |
| **Spinlock** | `taskENTER_CRITICAL(&s_mux)` | `telem` (parancs), `proc` (lépés), `esp_timer` (őr) → tilt-demo állapot | élesítési állapotgép | Három taszk két magon ír ugyanabba a kis állapotba. A zár alatt nincs naplózás és nincs motorhívás, csak állapotátmenet; a motor- és naplóhívás a zár után történik. |
| **Spinlock** | `taskENTER_CRITICAL` | `sysmon` → `telem` (0 → 0) | a legutóbbi CPU-jelentés (`s_last`, ≈700 B) | Több mezős struktúra, amelyet a telemetria bármikor kiolvas. A másolás ≈2–3 µs, helyi zár, a Core 1-et nem érinti. |
| **Mutex** | `xSemaphoreTake/Give` | `motor_set`, `motor_demo_set` (`proc`), `motor_disarm` (bármely taszk), `motor_get` | `s_cmd`, `s_out` + LEDC regiszterírás | Több lépéses művelet (4 csatorna), amelyet egy másik taszk `motor_disarm()`-ja nem szakíthat félbe. A mutex **prioritásöröklést** ad. A `motor_set()` 0 timeouttal próbál (a szabályozó sosem vár), a `motor_disarm()` `portMAX_DELAY`-jel (a leállítás mindig végigmegy). |
| **Atomic** | `atomic_bool s_armed`, `s_demo_armed` | bármely taszk → `motor_set`, `motor_demo_set` | ARMED flagek | A disarm **a mutex előtt** törli, így a következő írás már 0-t ad ki, akkor is, ha a disarm még a mutexre vár. Az `atomic_exchange` egy lépésben adja a régi értéket (csak valódi átmenetnél naplózunk). |
| **Atomic** | `atomic_uint s_dropped`; `s_mode`, `s_deadline` (demo); `s_last_step` (tilt-demo) | több író / olvasó | számlálók, mód, határidők | Egyetlen szó, több lehetséges író: az atomic olcsóbb és biztonságosabb, mint egy zár. |
| **Task notification** (kérés) | `xTaskNotifyGive` / `ulTaskNotifyTake(pdTRUE, periódus)` | `telem` → `sysmon`; `telem`, `democmd` → `stress` | „csináld most” | Adat nélküli jelzés. A sysmon ugyanazzal a hívással vár a periódusra és a kérésre is; több gyors kérés összevonódik. |
| **Kernel-belső zárak** | queue-k belső spinlockja, ESP-IDF log zár | – | `xQueueReset`, `ESP_LOG` több taszkból | A queue-műveletek magok között is szálbiztosak; az `ESP_LOG` sorosítja a soros kimenetet. |

**Nem használt eszközök és miért:**
- **Bináris szemafor:** helyette task notification (gyorsabb, kevesebb memória, egy címzett elég).
- **Számláló szemafor:** nincs erőforráskészlet; az események számát a notification számláló adja.
- **Event group:** nincs olyan taszk, amely több feltétel kombinációjára várna.
- **`volatile` mint szinkronizáció:** csak egy helyen maradt (`s_sta_count`, egyetlen író, egy gépi szó, 2.4).

### 2.4 Közös változók

Tervezési elv: **minden adatnak egy tulajdonosa van**. Más taszk csak másolatot kap (queue/mailbox érték szerint),
vagy a tulajdonos modul zárral védett függvényén át éri el.

| változó | modul | író(k) | olvasó(k) | védelem |
|---|---|---|---|---|
| `s_stats_pub`, `s_stats_new`, `s_health` | `imu_task.c` | `imu` | `proc`, `led` | spinlock |
| `s_isr_t32` | `imu_task.c` | gptimer ISR | `imu` | atomic 32 bit |
| `s_armed`, `s_demo_armed` | `motor.c` | `motor_arm/disarm`, `motor_demo_arm` | `motor_set`, `motor_demo_set`, telemetria | atomic |
| `s_cmd[4]`, `s_out[4]` | `motor.c` | `motor_set`, `motor_disarm` | `motor_get` | mutex |
| `s_core` (tilt-demo állapotgép) | `tilt_demo.c` | `telem`, `proc`, őr | ugyanők | spinlock |
| `s_last_step` | `tilt_demo.c` | `proc` | őr | atomic |
| `s_mode`, `s_deadline` | `demo.c` | `telem`, `democmd`, `stress` | `stress`, telemetria | atomic |
| `s_dropped` | `log_task.c` | `log_post_*` hívói | `log`, `proc` | atomic |
| `s_last`, `s_have_last` | `sysmon.c` | `sysmon` | `telem` | spinlock |
| `s_sta_count` (`volatile int`) | `telemetry.c` | Wi-Fi esemény-handler (`sys_evt`) | `telem` | nincs: egy író, 32 bites igazított int, csak kliensszám-jelző |
| queue-/taszk-handle-ök | több | `app_main` / `*_start` | taszkok, ISR | a használó taszk indítása előtt íródnak |
| `s_dev[]` (SPI device) | `mpu_spi.c` | `mpu_spi_init` | csak `imu` | tulajdonjog: init után kizárólag az IMU taszk (szoftveres CS, nem szálbiztos) |
| `s_st`, szűrőállapot, `seq` számlálók | `control.c`, `attitude.c`, `telemetry.c` | `proc` / `telem` | ugyanaz a taszk | egytaszkos; más taszk csak másolatot kap |

**Talált és javított gyenge pont – ISR időbélyeg (DEVLOG 18):** az ISR korábban `volatile int64_t`-be írt; a 32
bites ESP32-n ez két utasítás, elvben „szakadt” értéket adhatott volna (a gyakorlatban nem fordult elő, és csak a
latencia-statisztika sérült volna). Javítva: `_Atomic uint32_t`, az `esp_timer` alsó 32 bitjével; a latencia
`(uint32_t)most − s_isr_t32`, ami az átfordulásnál is helyes.

**Összegzés:** két magon közösen elért, több mezőből álló adat csak spinlockkal vagy kernel-queue-n át cserél
gazdát; a motorállapotot mutex + atomic védi. Versenyhelyzet, amely a szabályozást vagy a biztonsági funkciókat
befolyásolná, nincs.

### 2.5 Indítás (`app_main`) és hibaágai

```mermaid
flowchart TD
    A(["reset / bekapcsolás"]) --> B["motor_init<br/>4 kimenet 0, ARMED KI, tilt-demo DISARMED"]
    B --> C["mpu_spi_init + mpu6500_init<br/>WHO_AM_I ellenőrzés"]
    C -->|"hiba"| R(["ESP_ERROR_CHECK: abort → újraindulás<br/>a motorok 0-n maradnak"])
    C -->|"OK"| D["IMU queue 256 elem"]
    D -->|"nincs memória"| R
    D --> E["log_task_start<br/>telem_init (mailboxok)"]
    E -->|"hiba"| R
    E --> F["tilt_demo_init<br/>DISARMED + 20 ms-os őr"]
    F -->|"az őr nem indul"| F2["naplóz; a tilt-demo nem élesíthető"]
    F --> G["proc_task_start (Core 1, prio 15)"]
    F2 --> G
    G --> H["imu_task_start (Core 1, prio 20)<br/>a taszk maga indítja a gptimert"]
    H --> I["led_task_start"]
    G -->|"hiba"| R
    H -->|"hiba"| R
    I --> J["telem_start, sysmon_start, demo_start"]
    J -->|"bármelyik hibás"| J2["ESP_LOGE, folytatás nélküle"]
    J --> K(["fut"])
    J2 --> K

    G -.-> P1["proc: giroszkóp-kalibráció<br/>1000 minta"]
    P1 -->|"szórás > 0,5 °/s"| P2["újra, max. 3×<br/>utána figyelmeztetéssel elfogad"]
    P1 -->|"500 ms nincs minta"| P3["figyelmeztetés, vár tovább"]
    P1 --> P4["xQueueReset → szabályozás indul"]
    P2 --> P4
    J -.-> T1["telem taszk: Wi-Fi SoftAP"]
    T1 -->|"Wi-Fi vagy socket hiba"| T2["vTaskDelete: telemetria nélkül,<br/>IMU, szabályozó, soros napló fut"]
```

Indoklás:
- A `motor_init()` az **első** lépés: bármely későbbi hiba (és az azt követő újraindulás) idején a kimenetek már
  definiáltan 0-n vannak. Előtte (boot alatt) csak a gate-ek külső 10 kΩ-os lehúzói tartják őket 0-n.
- A hálózat, a CPU-statisztika és a bemutató mód **nem kritikus**: ha nem indulnak, a valós idejű lánc fut tovább.
- A kalibráció végi `xQueueReset` eldobja a kalibráció naplózása alatt felgyűlt mintákat, így a szabályozó friss
  adattal indul.

### 2.6 Egy minta útja (2 ms) és a hibaágak

```mermaid
flowchart TD
    T0(["gptimer alarm, Core 1"]) --> T1["ISR: időbélyeg (atomic)<br/>vTaskNotifyGiveFromISR"]
    T1 --> I1["imu: ulTaskNotifyTake"]
    I1 -->|"érték > 1"| M1["missed++ (elveszett tick)"]
    I1 --> I2["SPI 14 B burst, 10 MHz"]
    M1 --> I2
    I2 -->|"SPI hiba"| E1["spierr++, minta eldobva"]
    I2 --> I3["időzítés-statisztika<br/>1 s-onként spinlockkal publikálva"]
    I3 --> I4["xQueueSend, 0 timeout"]
    I4 -->|"tele"| E2["drops++, minta eldobva<br/>az IMU nem vár"]
    I4 --> P0["proc: xQueueReceive<br/>timeout 20 ms + 1 tick"]
    P0 -->|"timeout"| S1["ctrl_on_no_data → ESTOP STALE"]
    P0 --> P1["komplementer szűrő<br/>rés > 20 ms: újraindul a gyorsulásból"]
    P1 --> P2["att mailbox (overwrite)"]
    P2 --> C1{"ctrl_step:<br/>minta kora > 20 ms?"}
    C1 -->|"igen"| S1
    C1 -->|"nem"| C2{"roll vagy pitch > 60°?<br/>(55° alatt szűnik)"}
    C2 -->|"igen"| S2["ESTOP TILT"]
    C2 -->|"nem"| C3["PID roll/pitch → quad-X keverő"]
    S1 --> D1["motor_disarm: ARMED KI, 4 kimenet 0<br/>integrátorok törölve, esemény a naplóba"]
    S2 --> D1
    C3 --> C4["motor_set: ARMED nélkül 0 a kimenet<br/>(MOTOR_ALLOW_ARM=n)"]
    D1 --> TD["tilt_demo_step<br/>(csak CONFIG_TILT_DEMO)"]
    C4 --> TD
    TD --> O1["minden 50. minta (10 Hz):<br/>ctl mailbox + napló-pillanatkép (queue 16)"]
    O1 --> O2["minden 500. minta (1 Hz):<br/>TIMING / PROC összesítő"]
```

Szövegesen: a gptimer 2000 µs-onként megszakítást kér a Core 1-en. Az ISR eltárolja az időbélyeget és jelez az IMU
taszknak, amely ≈13 µs múlva fut (Wi-Fi mellett max. ≈60 µs). A taszk egyetlen 14 bájtos SPI-burstben kiolvassa a
gyorsulást, a hőmérsékletet és a szögsebességet (≈40 µs), frissíti az időzítési statisztikát, majd a mintát
(`t_us` + nyers értékek) érték szerint a queue-ba teszi, és visszaalszik. Ekkor a Core 1-en a feldolgozó
következik: a szűrő (≈6 µs) a minták időbélyegéből számolt `dt`-vel frissíti a roll/pitch becslést, a mailboxba
teszi a telemetriának, majd a `ctrl_step` (≈4 µs) **először a biztonsági feltételeket** nézi (minta kora, dőlés),
csak utána számol PID-et és keverőt. A minta a megszakítástól a `ctrl_step`-ig a 22. mérésben legfeljebb
**130 µs** alatt jutott el (a STALE-határ 20 000 µs). Ha a tilt-demo élesítve van, a feldolgozó ugyanebből a
dőlésből számolja és írja ki a demó kitöltéseit; a PID kimenete ilyenkor sem jut a motorokra.

### 2.7 Háttértaszkok

```mermaid
flowchart LR
    subgraph T["telem, Core 0, prio 4, 50 Hz"]
        T1["UDP fogadás:<br/>HELLO, STATS, STRESS_*, TD_*"] --> T2["att / ctl / tim / sys<br/>JSON küldés a kliensnek"]
    end
    subgraph L["log, Core 0, prio 2"]
        L1["xQueueReceive<br/>portMAX_DELAY"] --> L2["formázás + szinkron UART"]
    end
    subgraph LE["led, Core 0, prio 1"]
        LE1["10 Hz lépés, 1 s-os kiértékelés<br/>(health, spinlock)"] --> LE2["1 Hz villogás: rendben<br/>5 Hz: hiba + 3 s"]
    end
    subgraph S["sysmon, Core 0, prio 1"]
        S1["ulTaskNotifyTake<br/>timeout 10 s"] --> S2["LIGHT lekérdezés,<br/>táblázat + sys csomag"]
    end
    subgraph D["bemutató mód"]
        D1["democmd: soros sor<br/>50 ms-onként"] --> D2["stress, Core 1<br/>LOW prio 10 / HIGH 21<br/>10 s után OFF"]
    end
    subgraph W["tilt-demo őr, esp_timer 20 ms"]
        W1["proc 50 ms óta nem lépett?<br/>heartbeat > 350 ms?<br/>ARMED > 30 s?"] -- "igen" --> W2["motor_disarm"]
    end
    T1 -->|"notification"| S1
    T1 -->|"notification"| D2
```

---

## 3. Modulok

### 3.1 IMU SPI kommunikáció (`mpu_spi.c`, `mpu6500.c`)

- Lábak: SCLK = IO18, MOSI = IO23, MISO = IO19, CS = IO5; SPI mode 3.
- Egy buszon **két device**: SLOW (1 MHz, konfigurációs regiszterek, az adatlap szerint) és FAST (10 MHz,
  adatolvasás). Két device nem kaphatja ugyanazt a hardveres CS-t, ezért a CS **szoftveres**; a modul emiatt nem
  szálbiztos, init után kizárólag az IMU taszk használja.
- MPU init: reset, I2C tiltása, WHO_AM_I (0x70/0x71/0x73 elfogadva), PLL órajel, DLPF 41 Hz, ±1000 °/s, ±4 g.
- Mintaolvasás: **egyetlen 14 bájtos burst** 0x3B-től → konzisztens pillanatkép, egy tranzakció.
- **Hiba:** hibás WHO_AM_I → init hiba → újraindulás. Futás közbeni SPI-hiba → minta eldobva, `spierr` (LED jelzi).
- **Mérés:** 14 B burst 1 MHz-en 150,3 µs, 10 MHz-en 36,4 µs (4,1×; 10 MHz-en a driver- és CS-overhead dominál).

### 3.2 Timer-vezérelt IMU taszk (`imu_task.c`)

- 10 ms-os tick mellett a `vTaskDelayUntil` legfeljebb 100 Hz-et adna, ezért **gptimer** adja az ütemet. A
  callback ISR-ben fut, és mivel a timert az IMU taszk hozza létre, a megszakítás is a Core 1-en van.
- Ütem: `ulTaskNotifyTake` → időbélyeg → SPI burst → statisztika → `xQueueSend(…, 0)`. Frekvencia:
  `IMU_RATE_HZ` (100–8000 Hz; 4 kHz-ig mérve működik).
- **Reakciók:** elveszett tick → `missed`; tele queue → `drops` (az IMU sosem blokkol); SPI hiba → `spierr`.
- Az indulási naplóüzenet a timer indítása *előtt* íródik ki (különben az első periódust ≈1,6 ms-mal eltolná).

### 3.3 Feldolgozó taszk (`proc_task.c`)

1. Induláskor giroszkóp-kalibráció (3.4), majd `xQueueReset`.
2. Mintánként: szűrő → `att` mailbox → `ctrl_step()` (vészleállítás + PID + keverő) → `tilt_demo_step()`.
3. 10 Hz-en állapot-pillanatkép a naplózónak és a telemetriának; 1 Hz-en időzítési/terhelési összesítő
   (szűrőidő, PID-idő, teljes `ctrl_step` ideje és a minta kora a `ctrl_step` hívásakor, CPU-ciklusszámlálóval).
- **Hiba:** 20 ms + 1 tick alatt nem jön minta → STALE vészleállítás (3.10). Kalibráció alatt 500 ms timeout,
  figyelmeztetés.

### 3.4 Dőlésszög-becslés (`attitude.c`)

- **Gyro nullpont-kalibráció:** 1000 minta (2 s) átlaga és szórása; szórás > 0,5 °/s → a lap mozgott → újra
  (max. 3), utána figyelmeztetéssel elfogad.
- **Komplementer szűrő** (500 Hz): `szög = α·(szög + ráta·dt) + (1−α)·szög_gyorsulásból`, α = 0,98 (τ ≈ 0,1 s).
  `roll_acc = atan2(ay, az)`, `pitch_acc = atan2(−ax, √(ay² + az²))`. Rés > 20 ms vagy első minta → újraindulás a
  gyorsulásból. A bias-korrigált szögsebességet a PID D-tagja kapja. Csak `float` (egyszeres pontosságú FPU).
- **Ismert korlát:** Euler-szögek → a roll érzékenysége nagy pitch mellett ≈1/cos(pitch)-szel nő (30°: 1,2×). A
  használt tartományban (< 60°, a vészleállítás határa) elfogadható.
- **Mérés:** szűrőidő ≈6 µs/minta; zaj: szűrt 0,015° vs. csak gyorsulásból 0,065° szórás; sodródás 60 s alatt
  < 0,02°.

### 3.5 Időzítésmérés (`imu_task.c`, kiírás: `log_task.c`)

Az IMU taszk 1 s-os ablakonként (500 periódus) gyűjti: periódus min/max/átlag; eltérés a névlegestől; `late`
(|eltérés| > 2 µs) és `late_fault` (> 100 µs, ez már hiba); ISR → taszk latencia; SPI-idő; `missed` / `drops` /
`spierr`. Az ablak végén spinlockkal publikálja; a feldolgozó kiegészíti a saját idejeivel. Kimenet: 1 Hz-en
`TIMING` és `PROC` sor a soros porton, `tim` csomag a telemetriában.

**A Wi-Fi hatása az IMU időzítésére:**

| | Wi-Fi KI | SoftAP, kliens nélkül | kliens + 50 Hz UDP |
|---|---|---|---|
| eltérés min/max | ±1 µs | −23 / +22 µs | −48 / +50 µs |
| > 100 µs | 0 | 0 | 0 |
| latencia max | 12 µs | 35 µs | 62 µs |
| tickvesztés / eldobás | 0 / 0 | 0 / 0 | 0 / 0 |

A maradék néhány µs-os jitter oka a FreeRTOS tick- és a timer-megszakítás ütközése (azonos szint); 0,3%-os
hatás, elhanyagolható.

### 3.6 LED (`led_task.c`)

GPIO2 (a fejlesztőkártya kék D2 LED-je), 100 ms-os lépések, másodpercenkénti kiértékelés. Hiba az utolsó 1 s-ban:
100 µs-nál nagyobb időzítési eltérés, eldobott minta, SPI hiba, tickvesztés, vagy egyetlen minta sem jött.
**Normál: 1 Hz-es lassú villogás; hiba: 5 Hz**, ami az utolsó hiba után még 3 s-ig marad. A 100 µs-os küszöb a
mért legrosszabb Wi-Fi-s eltérés (≈60 µs) fölött van, de valódi zavart jelez (hibainjektálással ellenőrizve:
150 µs jelez, 50 µs nem).

### 3.7 Wi-Fi telemetria (`telemetry.c`, `tools/telemetry_plot.py`)

- SoftAP: SSID `drone_rtos`, WPA2, jelszó `drone1234`, 6-os csatorna, UDP 5005, 50 Hz (menuconfigban állítható).
  A drón címe 192.168.4.1. Az lwIP `tcpip` taszk a Core 0-ra rögzítve, a Wi-Fi napló WARN szintű.
- **Feliratkozás:** a kliens másodpercenként `HELLO`-t küld; a drón a küldő címére válaszol. 3 s HELLO nélkül
  vagy Wi-Fi kliens nélkül a küldés szünetel.
- **Csomagok (JSON):** `att` 50 Hz (roll, pitch); `tim` 1 Hz (időzítés, szűrő- és PID-idő, UDP számlálók); `ctl`
  10 Hz (ARMED, ESTOP ok, `u_roll`/`u_pitch`, integrátorok, 4 kívánt kitöltés és 4 tényleges kimenet, tilt-demo
  állapot); `sys` ≈10 s-onként vagy kérésre (CPU-táblázat).
- **Parancsok (UDP):** `STATS`, `STRESS_LOW/HIGH/OFF`, `TD_HB`, `TD_ARM_REQ`, `TD_ARM_CONFIRM`, `TD_DISARM`.
- **A feldolgozó soha nem vár a hálózatra** (mailbox).
- Python kliens: élő roll/pitch grafikon, M1–M4 oszlopok, ARMED/ESTOP és bemutató állapot, csomagvesztés `seq`
  alapján, JSONL-naplózás (`--log`), `--stats N`.
- **Hiba:** ha a Wi-Fi vagy a socket nem indul, a taszk naplóz és kilép; minden más fut tovább.

### 3.8 Naplózó taszk (`log_task.c`)

A konzol 115200 baud-on **szinkron**: egy 200 karakteres sor ≈17 ms-ig blokkolja a *hívó* taszkot. Amikor a
feldolgozó közvetlenül írt ki, a frissességi vészleállítás 20 s alatt 792-szer jelzett hamisan. Ezért a valós idejű
lánc csak üzenetet tesz egy 16 elemes queue-ba (0 timeouttal), és ez a prio 2-es taszk formáz és ír ki; amíg a
UART-ra vár, minden fontosabb taszk megelőzi. Tele sornál az üzenet eldobódik (`log drop`, a PROC sorban látszik).
A Wi-Fi esemény-handler is ezen át naplóz.

### 3.9 Motor driver (`motor.c`)

LEDC, 20 kHz, 10 bit, 4 csatorna; regiszterírás csak változáskor. Lábak: M1 = GPIO15 (elöl-jobb), M2 = GPIO13
(hátul-jobb), M3 = GPIO12 (hátul-bal), M4 = GPIO14 (elöl-bal); „elöl” = a NYÁK 机头 nyila.

**Biztonsági rétegek:**
1. Motorlábak menuconfigban, Kconfig-alapérték −1 (a projekt `sdkconfig.defaults`-a állítja be a fenti lábakat).
   Amíg nincs 4 érvényes láb: **száraz mód**, egyetlen GPIO sem konfigurálódik. Tiltott lábak: strapping 0, UART,
   LED, IMU SPI, flash, csak-bemenet lábak, duplikátumok.
2. `MOTOR_ALLOW_ARM = n`: a `motor_arm()` (PID-élesítés) mindig elutasít.
3. ARMED flag (atomic, alapból KI): ARMED nélkül a `motor_set()` csak eltárolja a kívánt kitöltést, a kimenet 0.
4. `motor_disarm()`: bármely taszkból; előbb a flageket törli (PID és tilt-demo is), majd mutex alatt 0-t ír.
5. Külön tilt-demo kimeneti út (`motor_demo_arm/_set`, saját atomic flag), a driverben **20%-os plafonnal**. Amíg
   a demó élesítve van, a `motor_set()` (PID) nem ír a kimenetre.

### 3.10 PID, keverő, vészleállítás (`control.c`)

Mintánként (500 Hz), szigorú sorrendben:
1. **Vészleállítás a PID előtt:** **TILT** = |roll| vagy |pitch| > 60° (55° alatt szűnik); **STALE** = a minta kora
   > 20 ms, vagy 20 ms + 1 tick alatt nem jött minta. Reakció: `motor_disarm()`, parancs 0, integrátorok törölve,
   esemény a naplóba (csak belépéskor). A feltétel megszűnése után **ARMED KI marad**.
2. **PID tengelyenként,** alapjel 0°: `u = Kp·e + Ki·∫e dt − Kd·ráta` (D a mért szögsebességből, nincs
   „derivative kick”). Kp 0,004/°, Ki 0,002/(°·s), Kd 0,0008/(°/s); integrátor ±0,05, kimenet ±0,20;
   `dt` > 20 ms esetén nincs integrálás. Hangolni csak repülő drónnal lehetne.
3. **Quad-X keverő:** `kitöltés_i = gáz + u_roll·sy_i − u_pitch·sx_i` (0…1). Élesítés nélkül 0,30-as
   megjelenítési gázzal számol, hogy a motoronkénti különbség látsszon. Előjelek: roll > 0 = jobb oldal le,
   pitch > 0 = orr le. Yaw szabályozás nincs.
4. `motor_set()`.

**Mérés:** PID + keverő min 3,83 / átlag ≈4 µs. Hibainjektálással (a tesztkód nincs a repóban): 70° → TILT
ugyanabban a mintában; 100 ms IMU-kiesés → STALE 28,6 ms után; 50 ms-ig álló feldolgozó → STALE.

### 3.11 CPU-statisztika (`sysmon.c`)

- FreeRTOS run time stats (`esp_timer`, µs); két lekérdezés különbségéből taszkonkénti CPU % és
  `100 − IDLEx %` magterhelés, valamint szabad stack (high water mark).
- Core 0, prio 1, `ulTaskNotifyTake(pdTRUE, 10 s)`: periodikusan vagy `STATS` kérésre fut. Kimenet: táblázat a
  soros naplóba és `sys` csomag a telemetriába.
- **LIGHT lekérdezés:** név szerinti taszklista; taszkonként `xTaskGetHandle` + `vTaskGetInfo(…, pdFALSE, …)` (rövid
  zárak, stack-vizsgálat nélkül) + `uxTaskGetStackHighWaterMark2` (zár nélkül). Hatása az IMU-ra ≤ ±15 µs.
- **Miért nem `uxTaskGetSystemState()`:** az IDF SMP FreeRTOS-ában ≈1,9 ms-ig fogja a globális kernel zárat, ami
  alatt a Core 1-en az IMU is várakozik; mérve 300–1410 µs eltérést okozott minden lekérdezéskor. Ezért ez a
  módszer kikerült.
- A run time stats ára: +2 µs ISR → taszk latencia; elhanyagolható.

### 3.12 Bemutató mód (`demo.c`, `CONFIG_DEMO_MODE`)

A prioritásos ütemezés bemutatása **motor nélkül** (részletes forgatókönyv: `docs/bemutato.md`).

| billentyű (grafikon ablak) | parancs | hatás |
|---|---|---|
| L / 1 | `STRESS_LOW` | `stress` taszk a Core 1-en, prio 10, ≈90% terhelés (9 ms munka + 1 tick szünet) |
| H / 2 | `STRESS_HIGH` | ≈10 ms-onként véletlen fázissal 1,5 ms-os blokk **prio 21**-en (az IMU fölött) |
| O / 0 | `STRESS_OFF` | leállítás |
| S | `STATS` | azonnali CPU-táblázat |

Bármelyik STRESS mód 10 s után magától leáll. Wi-Fi nélküli tartalék: a soros konzolon begépelt sor (`democmd`).

**Mért hatás:** LOW alatt a Core 1 ≈92%-os, mégis változatlan az IMU jitter (±12–21 µs) – a magasabb prioritású
taszkok azonnal megelőzik. HIGH alatt a jitter ≈1500 µs, a latencia max ≈1520 µs, a LED 5 Hz-re vált, de minta nem
vész el, és a vészleállítás (TILT) is működik.

### 3.13 Tilt-demo (`tilt_demo.c`, `tilt_demo_core.c`, `CONFIG_TILT_DEMO`)

Bemutató, **nem szabályozás**: a lesüllyedő sarok motorjai a dőléssel arányosan pörögnek fel (részletek és
forgatókönyv: `docs/tilt_demo.md`). A PID, a keverő és a vészleállítás változatlanul fut mellette.

- Kitöltés motoronként: sarok-lesüllyedés = `roll·(−sy) + pitch·sx`; 5° holtsáv, 30°-nál 20%, **felső korlát 20%**
  (a driver külön is levágja), NaN → 0.
- **Élesítés kétlépcsős** (csak UDP-n): `TD_ARM_REQ` (T), majd 5 s-on belül `TD_ARM_CONFIRM` (Y). Feltétel:
  |roll|, |pitch| < 5°, |szögsebesség| < 20 °/s, friss IMU, friss laptop-parancs, nincs fő vészleállítás, és fut a
  független őr.
- **DISARM:** bármely billentyű (`TD_DISARM`, háromszor küldve; soros porton is elfogadva), 300 ms-nál régebbi
  laptop-parancs (a kliens 100 ms-onként `TD_HB`-t küld), dőlés > 60°, 30 s, IMU-kiesés, fő vészleállítás,
  ismeretlen `TD_` parancs, a driver és a demó állapotának eltérése. Induláskor mindig DISARMED.
- **Független őr:** `esp_timer`, 20 ms: ha a feldolgozó 50 ms óta nem lépett, ha a heartbeat 350 ms-nál régebbi,
  vagy letelt a 30 s → `motor_disarm`.
- A döntési logika (`tilt_demo_core.c`) hardverfüggetlen; host-egységteszt: `tools/test_tilt_demo.c`.

### 3.14 Fejlesztés közbeni eszközök (a `fejlesztes-teljes` tagben)

A beadott kódból kivettük a fejlesztés közben használt diagnosztikai módokat: a motor-gate lábak keresését
bemenetként (`diag_gpio`), a motorláb-azonosító impulzus-módot (`diag_motor`), az SPI-sebességmérést, a
feldolgozó helyének kapcsolóját (Core 0 / Core 1) és a CPU-statisztika FULL (`uxTaskGetSystemState`) módját,
valamint a nyers mérési adatokat (`*.jsonl`, soros naplók). Ezek a fejlesztői (privát) repó `fejlesztes-teljes`
tagjében maradtak meg (a nyilvános beadandó repó csak a letisztított állapotot tartalmazza), az eredményeik a `DEVLOG.md`-ben vannak. A jitter-vizsgálat (tick-fázis)
ideiglenes kódját már a fejlesztés közben, a 8. lépésben kivettük; az a git történetben van meg.

---

## 4. Biztonsági koncepció

> **FONTOS – az USB is táplálja a motorokat (DEVLOG 25).** A motorok leválasztott labortáp mellett, csak USB-ről
> is megfordultak (valószínű út: USB 5 V → B5819W Schottky-diódák → VBAT-ág). A „motortáp ki” **nem biztonsági
> állapot**; ha az USB be van dugva, a motoroknak van tápja. A légcsavarok fent vannak és nem vehetők le. Ezért
> **csak a firmware szintjei védenek**, és motort hajtó firmware-t csak rögzített drónnal, kezek a légcsavaroktól
> távol szabad futtatni. Boot alatt, a `motor_init()` előtt csak a gate-ek 10 kΩ-os lehúzói tartják 0-n a
> MOSFET-eket.

| szint | mit véd |
|---|---|
| `motor_init()` az első lépés | indulás és minden újraindulás után azonnal 0 kimenet, minden ARMED KI |
| Motorlábak menuconfigban (Kconfig-alapérték −1 = száraz mód) | érvénytelen lábkiosztásnál egyetlen GPIO sem lesz kimenet |
| `MOTOR_ALLOW_ARM = n` | a PID élesítése kódszinten elutasítva |
| ARMED flag alapból KI | ARMED nélkül a PID kimenete 0 |
| Vészleállítás (TILT, STALE) | dőlésnél vagy adatkiesésnél disarm (a tilt-demót is), újraélesítés kell |
| Naplózás leválasztva | a soros port nem késleltetheti a vészleállítást |
| Tilt-demo (külön kimeneti út) | kétlépcsős élesítés csak vízszintesen és nyugalomban; DISARM sok okból (3.13); 20%-os plafon kétszer (demó + driver); független őr |

---

## 5. Konfiguráció (`idf.py menuconfig` → *Drone RTOS*)

A Kconfig-alapértékek a biztonságos irányba állnak; a projekt `sdkconfig.defaults`-a ezekből a bemutatóhoz
szükségeseket kapcsolja be (oszlop: *projekt*).

| opció | Kconfig | projekt | jelentés |
|---|---|---|---|
| `IMU_RATE_HZ` | 500 | 500 | mintavételi frekvencia |
| `DEMO_MODE` | n | **y** | bemutató mód (STRESS_LOW/HIGH/OFF) |
| `TILT_DEMO` | n | **y** | tilt-demo (max. 20%, élesítés a laptopról) |
| `TELEM_ENABLE` | y | y | Wi-Fi telemetria |
| `TELEM_WIFI_SSID` / `_PASSWORD` / `_CHANNEL` | drone_rtos / drone1234 / 6 | = | SoftAP |
| `TELEM_UDP_PORT` / `TELEM_RATE_HZ` | 5005 / 50 | = | UDP |
| `MOTOR_GPIO_1..4` | −1 | **15 / 13 / 12 / 14** | motorlábak (−1 = száraz mód) |
| `MOTOR_PWM_FREQ_HZ` | 20000 | 20000 | PWM frekvencia |
| `MOTOR_ALLOW_ARM` | n | **n** | a PID élesítése |
| `SYSMON_ENABLE` | y | y | CPU-statisztika (bekapcsolja a FreeRTOS run time stats-ot) |
| `SYSMON_PERIOD_S` | 10 | 10 | lekérdezési periódus; 0 = csak `STATS` kérésre |

Ezen kívül a `sdkconfig.defaults`-ban: 4 MB flash, `tcpip` taszk a Core 0-n, 4 KB-os `tcpip` stack.

---

## 6. Mérési eredmények

### 6.1 Fő számok

| mennyiség | érték |
|---|---|
| SPI 14 B burst, 1 MHz / 10 MHz | 150,3 / 36,4 µs |
| IMU periódus-eltérés (Wi-Fi KI / AP / AP + kliens) | ±1 / ±23 / ±50 µs |
| ISR → taszk latencia | 11–13 µs átlag (Wi-Fi mellett max ≈60 µs) |
| Tickvesztés, eldobott minta, SPI hiba | 0 minden mérésben |
| Szűrőidő / minta | ≈6 µs |
| PID + keverő | 3,83 µs (min), ≈4 µs átlag |
| Szögzaj (szűrt / csak gyorsulásból) | 0,015° / 0,065° |
| Sodródás 60 s | < 0,02° |
| STALE reakció IMU-kiesésre | 28,6 ms (határ: 20–30 ms) |
| CPU-lekérdezés hatása (LIGHT / a kivett FULL) | ±15 µs / 300–1410 µs |

### 6.2 Összesítő mérések (teljes rendszer: Wi-Fi + kliens + telemetria + sysmon)

`tools/meres_5perc.py`: a soros napló és a telemetria egyszerre, Markdown összesítővel
(`tools/meres_*_osszesito.md`). Mindhárom mérésben a laptop csatlakozva volt, ARMED KI.

| mennyiség | 5 perc (20. lépés) | 21. lépés | **22. lépés (jelenlegi)** |
|---|---|---|---|
| feldolgozó helye | Core 0, prio 5 | Core 0, prio 5 | **Core 1, prio 15** |
| naplózás-javítás (Wi-Fi WARN, handler a naplózón át) | nincs | van | van |
| hossz / le- és visszacsatlakozás | 300 s / 1× | 120 s / 3× | 120 s / 3× |
| IMU eltérés min / max | −59 / +59 µs | −42 / +42 µs | −46 / +46 µs |
| > 100 µs / missed / drops / spierr | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| ISR → taszk latencia max | 72 µs | 55 µs | 59 µs |
| `ctrl_step` max (falióra) | – | 15 390 µs | **51 µs** |
| minta kora max (határ 20 000 µs) | – | – | **130 µs** |
| vészleállítás | 2 × STALE | 0 | **0** |
| Core 0 / Core 1 terhelés | 30,6 / 3,7% | 27,0 / 3,5% | 22,7 / 6,3% |
| `att` csomagvesztés | 0,007% | 0,225% | 0,055% |

**Értékelés:** a Core 1 időzítése minden mérésben hibátlan volt. Az első mérés két STALE vészleállítását a Wi-Fi
rendszertaszkok szinkron soros naplózása okozta (a feldolgozó a Core 0-n ≈20–30 ms-ra kiszorult). A naplózás
javítása után nem volt vészleállítás, de a `ctrl_step` még 15,4 ms-ot is késett; a feldolgozó Core 1-re költözése
ezt 51 µs-ra, a minta korát 130 µs-ra csökkentette (150× tartalék a STALE-határig). Ezért a Core 1 lett a
végleges hely.

### 6.3 CPU-terhelés és stack (22. mérés, átlag)

| taszk | mag | prio | CPU % | min. szabad stack |
|---|---|---|---|---|
| `telem` | 0 | 4 | 6,0 | 2184 B |
| `wifi` | 0 | 23 | 6,0 | 4276 B |
| `log` | 0 | 2 | 5,9 | 2592 B |
| `tcpip` | 0 | 18 | 3,6 | 3020 B |
| `sysmon` | 0 | 1 | 1,0 | 1948 B |
| `esp_timer`, `led`, `sys_evt`, `ipc0` | 0 | – | ≤ 0,2 | ≥ 572 B |
| **Core 0 összesen** | | | **22,7** | |
| `imu` | 1 | 20 | 3,4 | 2968 B |
| `proc` | 1 | 15 | 2,9 | 2448 B |
| **Core 1 összesen** | | | **6,3** | |

Minden saját taszkban ≥ 1,9 KB stack-tartalék van; az `ipc0/1` ≈0,5 KB-ja IDF-alapérték.

---

## 7. Ismert korlátok

- **Nincs akku, nincs repülés.** A PID erősítései kiinduló értékek, hangolni csak repülő drónnal lehetne; a PID
  élesítése tiltva (`MOTOR_ALLOW_ARM=n`).
- **A hátul-bal motor (M3, GPIO12) fordítva forog** (mért irányok felülről: elöl-bal CCW, elöl-jobb CW, hátul-bal
  CCW, hátul-jobb CCW). Quad-X-hez az átlós pároknak azonosan kell forogniuk; repülés előtt az M3 bekötését meg kell
  fordítani. A tilt-demóban ettől csak kisebb a hatás ezen a sarkon.
- **Az USB is táplálja a motorokat** (4. fejezet).
- **Az MPU tengelyeinek iránya** a 机头 nyílhoz képest csak a tilt-demo száraz ellenőrzésével igazolható (jobbra
  döntésnél az M1 + M2 kitöltése nőjön); ha nem stimmel, nem szabad élesíteni.
- **Yaw** szabályozás nincs; magnetométer nincs.
- **Gimbal lock:** Euler-szögek, nagy dőlésnél pontatlanok (3.4); Mahony/Madgwick szűrő lehetséges továbblépés.
- **CPU-statisztika:** a LIGHT mód csak a név szerinti listán szereplő taszkokat mutatja. A `SYSMON_ENABLE`
  kikapcsolása a Kconfig `select` miatt nem kapcsolja ki a run time stats-ot (külön kell).
- **Flashelés:** a CH340 átalakítóval időnként sérült a feltöltés; ilyenkor más kábel/port segít.

---

## 8. Fájlok

| fájl | tartalom |
|---|---|
| `main/main.c` | indítási sorrend |
| `main/mpu_spi.*`, `main/mpu6500.*` | SPI busz és MPU-6500 meghajtó |
| `main/imu_task.*` | gptimer ISR, IMU taszk, időzítésmérés |
| `main/proc_task.*` | feldolgozó taszk: kalibráció, szűrő, szabályozó és tilt-demo hívása |
| `main/attitude.*` | gyro kalibráció, komplementer szűrő |
| `main/control.*` | PID, keverő, vészleállítás |
| `main/motor.*` | LEDC motor driver, ARMED, tilt-demo kimeneti út |
| `main/log_task.*` | naplózó taszk |
| `main/telemetry.*` | Wi-Fi SoftAP + UDP telemetria és parancsok |
| `main/led_task.*` | heartbeat / hiba LED |
| `main/sysmon.*` | CPU-statisztika (LIGHT) |
| `main/demo.*` | bemutató mód (stressz-taszk, soros parancsok) |
| `main/tilt_demo.*`, `main/tilt_demo_core.*` | tilt-demo: taszkoldali keret + hardverfüggetlen döntési logika |
| `main/Kconfig.projbuild`, `sdkconfig.defaults` | menuconfig opciók, projekt-alapértékek |
| `tools/telemetry_plot.py`, `tools/requirements.txt` | telemetria-kliens, élő grafikon, billentyűparancsok |
| `tools/meres_5perc.py`, `tools/meres_*_osszesito.md` | összesítő mérés és eredményei |
| `tools/test_tilt_demo.c` | host-egységteszt a tilt-demo logikájához |
| `docs/bemutato.md`, `docs/tilt_demo.md` | bemutató forgatókönyvek |
| `DEVLOG.md` | lépésenkénti fejlesztési napló mérésekkel |
