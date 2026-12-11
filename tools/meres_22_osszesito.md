**Összesítő mérés** – 119 db 1 s-os IMU ablak, 12 CPU-lekérdezés

| terület | mennyiség | érték |
|---|---|---|
| IMU időzítés (Core 1) | periódus min / max | 1954 / 2046 µs |
| | eltérés min / max | -46 / +46 µs |
| | late (> 2 µs) | 1787 (15.0/s) |
| | LED hibajelzés (> 100 µs, drop, missed, SPI hiba) | 0× |
| | ISR → taszk latencia átl / max | 13.19 / 59 µs |
| | SPI olvasás átl / max | 40.5 / 53 µs |
| | missed / drops / spierr | 0 / 0 / 0 |
| Feldolgozás | szűrő átl / max | 6.05 / 8.0 µs |
| | PID+keverő min / átl / max | 3.83 / 3.83 / 3.9 µs |
| | ctrl_step max | 51.2 µs |
| | minta kora max (STALE-határ 20 000 µs) | 130 µs |
| | vészleállítás / log drop | 0 / 0 |
| CPU (sysmon) | Core 0 terhelés átl / max | 22.7 / 25.8 % |
| | Core 1 terhelés átl / max | 6.3 / 6.3 % |
| | lekérdezés ideje max | 2484 µs |
| Telemetria (UDP) | att csomag / elveszett | 5408 / 3 (0.055%) |
| | att sebesség | 47.1 Hz |
| | leghosszabb szünet | 4854 ms (> 200 ms: 2×) |
| | csomagok típusonként | att 5408, ctl 1082, sys 12, tim 111 |
| | drón oldali tx_ok / tx_err | 6779 / 0 |

**Taszkonként** (a CPU % a 10 s-os ablakok átlaga és maximuma, a stack a legkisebb szabad érték)

| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |
|---|---|---|---|---|---|
| Tmr Svc | - | 1 | 0.00 | 0.00 | 1608 B |
| IDLE0 | 0 | 0 | 77.28 | 88.69 | 976 B |
| telem | 0 | 4 | 6.04 | 7.13 | 2184 B |
| wifi | 0 | 23 | 5.97 | 6.86 | 4276 B |
| log | 0 | 2 | 5.92 | 7.33 | 2592 B |
| tcpip | 0 | 18 | 3.55 | 4.19 | 3020 B |
| sysmon | 0 | 1 | 0.98 | 1.34 | 1948 B |
| esp_timer | 0 | 22 | 0.20 | 0.21 | 3256 B |
| led | 0 | 1 | 0.06 | 0.06 | 1968 B |
| sys_evt | 0 | 20 | 0.00 | 0.02 | 1780 B |
| ipc0 | 0 | 24 | 0.00 | 0.00 | 572 B |
| IDLE1 | 1 | 0 | 93.74 | 93.79 | 988 B |
| imu | 1 | 20 | 3.39 | 3.39 | 2968 B |
| proc | 1 | 15 | 2.87 | 2.88 | 2448 B |
| ipc1 | 1 | 24 | 0.00 | 0.00 | 532 B |
