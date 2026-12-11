**Összesítő mérés** – 119 db 1 s-os IMU ablak, 12 CPU-lekérdezés

| terület | mennyiség | érték |
|---|---|---|
| IMU időzítés (Core 1) | periódus min / max | 1958 / 2042 µs |
| | eltérés min / max | -42 / +42 µs |
| | late (> 2 µs) | 2753 (23.1/s) |
| | LED hibajelzés (> 100 µs, drop, missed, SPI hiba) | 0× |
| | ISR → taszk latencia átl / max | 13.36 / 55 µs |
| | SPI olvasás átl / max | 37.0 / 50 µs |
| | missed / drops / spierr | 0 / 0 / 0 |
| Feldolgozás (Core 0) | szűrő átl / max | 25.04 / 4362.4 µs |
| | PID+keverő min / átl / max | 3.83 / 8.61 / 4013.5 µs |
| | ctrl_step max | 15390.1 µs |
| | vészleállítás / log drop | 0 / 0 |
| CPU (sysmon) | Core 0 terhelés átl / max | 27.0 / 34.2 % |
| | Core 1 terhelés átl / max | 3.5 / 3.5 % |
| | lekérdezés ideje max | 5464 µs |
| Telemetria (UDP) | att csomag / elveszett | 4427 / 10 (0.225%) |
| | att sebesség | 38.2 Hz |
| | leghosszabb szünet | 11090 ms (> 200 ms: 6×) |
| | csomagok típusonként | att 4427, ctl 889, sys 12, tim 94 |
| | drón oldali tx_ok / tx_err | 5595 / 2 |

**Taszkonként** (a CPU % a 10 s-os ablakok átlaga és maximuma, a stack a legkisebb szabad érték)

| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |
|---|---|---|---|---|---|
| Tmr Svc | - | 1 | 0.00 | 0.00 | 1608 B |
| IDLE0 | 0 | 0 | 73.01 | 87.72 | 976 B |
| wifi | 0 | 23 | 5.94 | 8.30 | 4260 B |
| log | 0 | 2 | 5.64 | 6.75 | 2592 B |
| telem | 0 | 4 | 5.58 | 7.90 | 2368 B |
| proc | 0 | 5 | 5.27 | 6.00 | 2744 B |
| tcpip | 0 | 18 | 3.42 | 5.16 | 3088 B |
| sysmon | 0 | 1 | 0.87 | 1.09 | 1948 B |
| esp_timer | 0 | 22 | 0.20 | 0.22 | 3256 B |
| led | 0 | 1 | 0.07 | 0.07 | 1976 B |
| sys_evt | 0 | 20 | 0.01 | 0.03 | 1780 B |
| ipc0 | 0 | 24 | 0.00 | 0.00 | 572 B |
| IDLE1 | 1 | 0 | 96.52 | 96.55 | 988 B |
| imu | 1 | 20 | 3.48 | 3.50 | 2752 B |
| ipc1 | 1 | 24 | 0.00 | 0.00 | 532 B |
