# Tilt-demo: dőlésre reagáló motorok – flashelés és próba lépésenként

**Mi ez:** bemutató, **nem szabályozás**. Vízszintesben minden motor 0. 5° fölött a lesüllyedő sarok motorjai
a dőléssel arányosan pörögnek fel, **legfeljebb 20%** kitöltéssel (30°-os sarok-dőlésnél éri el). Jobbra döntés:
M1 + M2 (jobb oldal), előre (orr le): M1 + M4, balra: M3 + M4, hátra: M2 + M3.
A valódi PID, keverő és vészleállítás változatlanul fut mellette (az élesítése továbbra is tiltva).

| motor | hely | GPIO |
|---|---|---|
| M1 | elöl-jobb | 15 |
| M2 | hátul-jobb | 13 |
| M3 | hátul-bal | 12 (fordítva forog, lásd lent) |
| M4 | elöl-bal | 14 |

## Biztonság (mindig érvényes)

- **Bármely billentyű a grafikon ablakában → azonnal minden motor 0 és DISARM.** (A T és az Y csak DISARMED, illetve
  PENDING állapotban élesít; ARMED alatt ezek is STOP-ot jelentenek.)
- **A szkript leállítása (Ctrl+C a terminálban) vagy az ablak bezárása** → 300 ms-on belül DISARM (nincs heartbeat).
- Wi-Fi-kiesés (300 ms-nál régebbi laptop-parancs) → DISARM. Dőlés > 60° → DISARM. **30 s után** magától DISARM.
- Indításkor, újraindításkor (és áramkorlát miatti brownout után is) mindig DISARMED.
- Egy független őr (20 ms) is figyel: ha a feldolgozó megállna, az is DISARM-ol.
- **A drónt középen, a test alján fogd, ujjak a légcsavarok körén kívül.** A légcsavarok fent vannak!
- **Az USB is táplálja a motorokat** (DEVLOG 25. lépés): a „labortáp ki” nem biztonsági állapot. A firmware tartja
  0-n őket.
- A hátul-bal motor (M3) fordítva forog: a légcsavarja lefelé tolja a levegőt. A bemutatóhoz nem veszélyes, de ezen
  az oldalon kisebb a hatás.

## 1. Flashelés (USB kell)

1. **Labortáp kimenete KI.**
2. USB be. A drón legyen rögzítve, kezek a légcsavaroktól távol (a reset alatt egy rövid rándulás nem kizárt).
3. A projekt gyökerében:
   ```
   source ~/.espressif/tools/activate_idf_v6.1.1.sh
   idf.py -p /dev/cu.usbserial-110 flash
   ```
4. Ha végzett: **USB ki.**

## 2. Bekapcsolás labortápról

1. Labortáp: **3,7 V, 1,0 A** áramkorlát, a kimenet még KI; csatlakoztatva az akkucsatlakozóra.
2. A drónt fogd meg (vagy rögzítsd), majd kapcsold BE a kimenetet. A kék LED kb. 1 s múlva lassan villog (1 Hz).
3. A Mac Wi-Fi-je: **`drone_rtos`**, jelszó **`drone1234`**.
4. Terminál, projekt gyökér:
   ```
   .venv/bin/python tools/telemetry_plot.py
   ```
5. **Kattints a grafikon ablakába** (a billentyűk csak akkor érnek oda).
   Fent nagy betűkkel: **`DISARMED   M1 0.0%  M2 0.0%  M3 0.0%  M4 0.0%`** (zöld).

## 3. Száraz ellenőrzés – ÉLESÍTÉS NÉLKÜL (kötelező az első alkalommal)

A szürke oszlopok és a felirat alatti sor („dőlésből számolt”) DISARMED-ben is mutatják, mit **csinálna** a demó:

| dönts így | ennek kell nőnie | nem nőhet |
|---|---|---|
| jobbra (jobb oldal le) | **M1, M2** | M3, M4 |
| balra | **M3, M4** | M1, M2 |
| előre (orr / 机头 le) | **M1, M4** | M2, M3 |
| hátra | **M2, M3** | M1, M4 |

**Ha bármelyik nem stimmel: NE élesíts**, szólj (az MPU tengelyei ekkor nem úgy állnak, ahogy feltételeztük).

## 4. Próba élesítéssel

1. Fogd a drónt **vízszintesen, nyugodtan** (|roll|, |pitch| < 5°, nem mozog).
2. **T** → a felirat narancs **`PENDING`**: „megerősítés Y-nal 5 s-on belül”.
3. **Y** → piros **`ARMED`**, mellette a hátralévő idő (30 s). Vízszintesben minden motor 0%.
4. Dönts lassan jobbra: kb. 5° fölött M1 és M2 felpörög; 30°-nál 20%. Vissza vízszintesbe → 0.
5. **Bármely billentyű → STOP.** (Vagy 30 s után magától.)

Ha az élesítést elutasítja, az ok a felirat alatt látszik (pl. „nem vízszintes”, „nincs nyugalomban”, „nincs friss
parancs a laptopról”).

## 5. Bemutató után / a régi bemutató

A korábbi billentyűk működnek: **L/H/O/S** (STRESS_LOW / STRESS_HIGH / STRESS_OFF / STATS), lásd
`docs/bemutato.md`. DISARMED-ben ezek mellett egy (ártalmatlan) DISARM is kimegy; ARMED alatt bármelyik csak STOP.
A tilt-demo kikapcsolása: menuconfig → *Drone RTOS* → *Tilt-demo* = n. Ekkor a firmware pontosan a korábbi módon
működik.
