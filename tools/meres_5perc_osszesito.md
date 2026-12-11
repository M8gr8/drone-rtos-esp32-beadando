**Összesítő mérés** – 299 db 1 s-os IMU ablak, 30 CPU-lekérdezés

| terület | mennyiség | érték |
|---|---|---|
| IMU időzítés (Core 1) | periódus min / max | 1941 / 2059 µs |
| | eltérés min / max | -59 / +59 µs |
| | late (> 2 µs) | 14207 (47.5/s) |
| | LED hibajelzés (> 100 µs, drop, missed, SPI hiba) | 0× |
| | ISR → taszk latencia átl / max | 13.74 / 72 µs |
| | SPI olvasás átl / max | 41.3 / 53 µs |
| | missed / drops / spierr | 0 / 0 / 0 |
| Feldolgozás (Core 0) | szűrő átl / max | 26.68 / 8255.0 µs |
| | PID+keverő min / átl / max | 3.83 / 12.94 / 3407.8 µs |
| | ctrl_step max | 3446.7 µs |
| | vészleállítás / log drop | 2 / 0 |
| CPU (sysmon) | Core 0 terhelés átl / max | 30.6 / 31.9 % |
| | Core 1 terhelés átl / max | 3.7 / 3.7 % |
| | lekérdezés ideje max | 2950 µs |
| Telemetria (UDP) | att csomag / elveszett | 14932 / 1 (0.007%) |
| | att sebesség | 49.8 Hz |
| | leghosszabb szünet | 1391 ms (> 200 ms: 1×) |
| | csomagok típusonként | att 14932, ctl 2985, sys 31, tim 301 |
| | drón oldali tx_ok / tx_err | 18413 / 0 |

**Taszkonként** (a CPU % a 10 s-os ablakok átlaga és maximuma, a stack a legkisebb szabad érték)

| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |
|---|---|---|---|---|---|
| Tmr Svc | - | 1 | 0.00 | 0.00 | 1608 B |
| IDLE0 | 0 | 0 | 69.39 | 80.02 | 976 B |
| telem | 0 | 4 | 7.48 | 7.78 | 2224 B |
| wifi | 0 | 23 | 6.86 | 7.42 | 4272 B |
| log | 0 | 2 | 5.43 | 6.50 | 2592 B |
| proc | 0 | 5 | 5.40 | 5.47 | 2744 B |
| tcpip | 0 | 18 | 4.34 | 4.91 | 1992 B |
| sysmon | 0 | 1 | 0.85 | 1.55 | 1944 B |
| esp_timer | 0 | 22 | 0.20 | 0.21 | 3256 B |
| led | 0 | 1 | 0.05 | 0.06 | 1976 B |
| sys_evt | 0 | 20 | 0.00 | 0.10 | 1712 B |
| ipc0 | 0 | 24 | 0.00 | 0.00 | 572 B |
| IDLE1 | 1 | 0 | 96.30 | 96.32 | 988 B |
| imu | 1 | 20 | 3.70 | 3.71 | 2752 B |
| ipc1 | 1 | 24 | 0.00 | 0.00 | 532 B |
