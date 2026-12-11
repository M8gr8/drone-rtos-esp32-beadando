# Bemutató-forgatókönyv (bemutató mód, ≈5 perc)

**Feltétel:** a firmware `CONFIG_DEMO_MODE=y`-nal fut (menuconfig: *Drone RTOS → Bemutató mód*; alapból KI).
Akku nincs, ARMED tiltva: a motorok semmilyen módban nem kapcsolnak be.

## Előkészítés (a bemutató előtt)

1. Lap USB-n (táp). Bootolás után a kék D2 LED **lassan villog (1 Hz)** → az IMU időzítése rendben.
2. A Mac Wi-Fi-je: **`drone_rtos`**, jelszó **`drone1234`**.
3. Terminálban, a projekt gyökerében:
   ```
   .venv/bin/python tools/telemetry_plot.py
   ```
4. Kattints a grafikon ablakába (a billentyűk csak akkor jutnak el oda, ha az ablak aktív).

## Billentyűk (a grafikon ablakában)

| billentyű | parancs | mit csinál a drón |
|---|---|---|
| **L** vagy **1** | `STRESS_LOW` | CPU-terhelő taszk a Core 1-en, **prio 10**: az IMU (20) és a feldolgozó (15) alatt, ≈90% terhelés |
| **H** vagy **2** | `STRESS_HIGH` | ugyanez **prio 21**-en, az IMU fölött: **1,5 ms-os blokkok** kb. 10 ms-onként, véletlen fázissal |
| **O** vagy **0** | `STRESS_OFF` | leállítás |
| **S** | `STATS` | azonnali CPU-táblázat (taszkonként %, stack) a **terminálban** |

Bármelyik STRESS mód **10 s után magától leáll**. A felső sor másodpercenként frissül:
`MÓD: … | IMU jitter max … µs  late …/s  lat max … µs`.
Színek: zöld = OFF és rendben, narancs = STRESS fut, de az IMU rendben van, piros = 100 µs feletti eltérés.

## Menet

| # | lépés | mit mondj | mit kell látni (mért értékek, 23. lépés) |
|---|---|---|---|
| 1 | Nyugalmi állapot | „Az IMU taszk a Core 1-en, prio 20-on fut, egy hardveres timer megszakítás ébreszti 2 ms-onként (task notification). A feldolgozó is a Core 1-en van (prio 15), a Wi-Fi és a naplózás a Core 0-n.” | felirat **zöld**: `MÓD: OFF`, jitter ≈20–50 µs, late 3–25/s, lat max ≈35–60 µs; LED 1 Hz; a görbe a lap dőlését követi (billentsd meg kézzel) |
| 2 | **S** | „Ez a CPU-statisztika, menet közben, a FreeRTOS run time stats-ból.” | terminál: Core 0 ≈10–25%, Core 1 ≈6% (imu ≈3,4%, proc ≈3%) |
| 3 | **L**, majd 2–3 s múlva **S** | „Most egy terhelő taszk a Core 1 maradék idejét elveszi, de alacsonyabb prioritással. A preemptív ütemező miatt az IMU és a feldolgozó ilyenkor is azonnal fut.” | felirat **narancs**: `MÓD: LOW (10 s)`, a jitter és a late **nem változik** (±12–21 µs); LED marad 1 Hz; a terminálban **Core 1 ≈92%**, `stress` ≈85% |
| 4 | várj 10 s-ot | „A terhelő taszk biztonsági okból legfeljebb 10 s-ig fut.” | a felirat visszavált `MÓD: OFF`-ra |
| 5 | **H** | „Most ugyanez a taszk az IMU-nál magasabb prioritáson fut, rövid, 1,5 ms-os blokkokban. Ezalatt az IMU taszk nem kapja meg a CPU-t: a megszakítás megjön, de a taszk csak a blokk végén fut.” | felirat **piros**: `MÓD: HIGH`, **jitter ≈1500 µs**, **late ≈150/s**, **lat max ≈1520 µs**; 1 s-on belül a **LED gyorsan villog (5 Hz)**; minta nem vész el (missed 0) |
| 6 | HIGH alatt döntsd meg a lapot 60° fölé | „A vészleállítás ekkor is működik: a feldolgozó a blokkok között fut, egy blokk 1,5 ms, a STALE-határ 20 ms.” | jobb oldali panel címe piros **`ESTOP:TILT`**, visszadöntve (< 55°) megszűnik; ARMED KI marad |
| 7 | **O** (vagy várj a 10 s-ra) | „Leállítottam, a rendszer magától helyreáll.” | felirat **zöld**, jitter vissza ≈20–50 µs-ra; a LED 3 s hibamentes működés után visszaáll 1 Hz-re |

**Tanulság, egy mondatban:** egy alacsonyabb prioritású terhelés (LOW) a valós idejű taszkot nem zavarja, akármekkora
is; egy magasabb prioritású (HIGH) viszont a saját blokkhosszával késlelteti. Ezért van az IMU a saját magján,
majdnem a legmagasabb prioritáson, és ezért nem futhat semmi felette hosszan.

## Ha valami nem megy

- **Nincs adat a grafikonon:** a Mac biztosan a `drone_rtos` hálózaton van? A szkript 1 s-onként HELLO-t küld, a drón
  arra kezd küldeni. Ha a laptop közben lecsatlakozott, csatlakozz vissza, a szkript magától folytatja.
- **A billentyű nem csinál semmit:** kattints a grafikon ablakába. A terminálban megjelenik `>>> STRESS_HIGH`, ha a
  parancs elment.
- **Wi-Fi nélküli tartalék:** soros terminálban (`idf.py -p /dev/cu.usbserial-110 monitor`, ez újraindítja a lapot)
  gépeld be: `STRESS_HIGH` + Enter (ugyanígy `STRESS_LOW`, `STRESS_OFF`, `STATS`). A naplóban:
  `demo: parancs: STRESS_HIGH -> mód HIGH`, és a LED ugyanúgy villog.
