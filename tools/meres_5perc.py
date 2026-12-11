#!/usr/bin/env python3
"""
Összesítő mérés a teljes rendszerrel: soros napló + Wi-Fi telemetria egyszerre, majd Markdown összesítő.

Előfeltétel: a laptop a drón "drone_rtos" Wi-Fi hálózatára csatlakozik, a drón USB-n is rajta van.
A soros port megnyitása (macOS + CH340) a DTR/RTS inaktív beállítása ellenére is resetelheti a lapot, ilyenkor a
Wi-Fi AP pár másodpercre eltűnik. Ezért a script megvárja az első telemetriacsomagot, és csak attól számítja a
mérés idejét; a kiértékelés csak a mérési ablakba eső sorokat és csomagokat használja (_meta.json).

    .venv/bin/python tools/meres_5perc.py                      # 300 s mérés + összesítő
    .venv/bin/python tools/meres_5perc.py --eval-only          # csak az összesítő a meglévő fájlokból

Kimenet (alapból tools/meres_5perc*): _serial.log, .jsonl, _osszesito.md
"""
import argparse
import json
import os
import re
import socket
import statistics
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from telemetry_plot import Telemetry  # noqa: E402


# ----------------------------------------------------------------------------------------------- mérés
def serial_reader(port, path, stop):
    import serial
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.2
    s.dtr = False  # nincs reset: a DTR/RTS inaktív marad megnyitáskor
    s.rts = False
    s.open()
    with open(path, "w") as f:
        while not stop.is_set():
            line = s.readline()
            if line:
                f.write(f"{time.time():.3f} {line.decode(errors='replace').rstrip()}\n")
    s.close()


def measure(args):
    stop = threading.Event()
    th = threading.Thread(target=serial_reader, args=(args.serial, args.out + "_serial.log", stop), daemon=True)
    th.start()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", args.port))
    sock.setblocking(False)
    with open(args.out + ".jsonl", "w") as logf:
        tel = Telemetry(sock, (args.drone, args.drone_port or args.port), 10.0, None)
        print(f"Várakozás a telemetriára ({args.drone}:{args.port}); ha a lap újraindult, a Wi-Fi újracsatlakozik...")
        t_wait = time.monotonic() + 120
        while tel.received == 0:
            tel.poll()
            time.sleep(0.01)
            if time.monotonic() > t_wait:
                stop.set()
                sys.exit("Nem jött telemetria 120 s alatt: csatlakozik a laptop a drone_rtos hálózathoz?")
        time.sleep(15)  # a reset utáni kalibráció/Wi-Fi indulás lecsengése
        tel.poll()
        tel.received = tel.lost = 0
        tel.logf = logf
        t0 = time.time()
        with open(args.out + "_meta.json", "w") as mf:
            json.dump({"start": t0, "duration": args.duration}, mf)
        t_end = time.monotonic() + args.duration
        t_stats = time.monotonic() + args.duration / 2 if args.stats_at_half else None
        next_info = time.monotonic() + 30
        print(f"Mérés {args.duration:.0f} s: soros {args.serial} + UDP {args.drone}:{args.port}")
        try:
            while time.monotonic() < t_end:
                tel.poll()
                if t_stats and time.monotonic() >= t_stats:
                    t_stats = None
                    sock.sendto(b"STATS", (args.drone, args.drone_port or args.port))
                    print("  STATS parancs elküldve (kérésre indított CPU-lekérdezés teszt)")
                if time.monotonic() >= next_info:
                    next_info += 30
                    left = t_end - time.monotonic()
                    print(f"  ... {tel.received} att csomag, vesztés {tel.loss_pct():.3f}%, hátra {left:.0f} s")
                time.sleep(0.005)
        finally:
            stop.set()
            th.join(timeout=2)
            sock.close()


# ----------------------------------------------------------------------------------------- kiértékelés
NUM = r"([+-]?\d+(?:\.\d+)?)"


def grab(pat, line, cast=float):
    m = re.search(pat, line)
    return cast(m.group(1)) if m else None


def eval_serial(path, t0, t1):
    tim, proc, sysm, led, estop = [], [], [], 0, 0
    cur = None
    for raw in open(path, errors="replace"):
        ts, _, line = raw.partition(" ")
        try:
            if not (t0 <= float(ts) <= t1):
                continue
        except ValueError:
            continue
        if "TIMING n=" in line:
            tim.append(dict(
                n=grab(r"n=(\d+)", line, int), late=grab(r"late (\d+)", line, int),
                tmin=grab(r"T avg [\d.]+ min (\d+)", line, int), tmax=grab(r"T avg [\d.]+ min \d+ max (\d+)", line, int),
                dmin=grab(r"dev min " + NUM, line), dmax=grab(r"dev min [+-]?\d+ max " + NUM, line),
                lavg=grab(r"lat avg " + NUM, line), lmax=grab(r"lat avg [\d.]+ min \d+ max (\d+)", line, int),
                ravg=grab(r"read avg " + NUM, line), rmax=grab(r"read avg [\d.]+ max (\d+)", line, int),
                missed=grab(r"missed (\d+)", line, int), drops=grab(r"drops (\d+)", line, int),
                spierr=grab(r"spierr (\d+)", line, int)))
        elif "PROC n=" in line:
            proc.append(dict(
                favg=grab(r"szűrő idő avg " + NUM, line), fmax=grab(r"szűrő idő avg [\d.]+ max " + NUM, line),
                pmin=grab(r"PID\+keverő n=\d+ min " + NUM, line), pavg=grab(r"PID\+keverő n=\d+ min [\d.]+ avg " + NUM, line),
                pmax=grab(r"avg [\d.]+ max " + NUM + r" us \| ctrl", line), cmax=grab(r"ctrl_step max " + NUM, line), age=grab(r"minta kora max " + NUM, line),
                estop=grab(r"ESTOP \S+ \((\d+)x\)", line, int), ldrop=grab(r"log drop (\d+)", line, int)))
        elif "sysmon: CPU " in line and "ablak" in line:
            cur = dict(q=grab(r"lekérdezés (\d+) us", line, int), c0=grab(r"Core0 " + NUM, line),
                       c1=grab(r"Core1 " + NUM, line), tasks={})
            sysm.append(cur)
        elif "sysmon:   " in line and cur is not None:
            m = re.search(r"sysmon:\s+(.+?)\s+core (\S) prio\s+(\d+)\s+CPU\s+" + NUM + r"%\s+stack szabad\s+(\d+) B", line)
            if m:
                cur["tasks"][m.group(1)] = (m.group(2), int(m.group(3)), float(m.group(4)), int(m.group(5)))
        elif "led: HIBA" in line:
            led += 1
        elif "VÉSZLEÁLLÍTÁS" in line:
            estop += 1
    return tim, proc, sysm, led, estop


def eval_udp(path, t0, t1):
    att, kinds, gaps, last_rx, tim_last = [], {}, [], None, None
    for line in open(path):
        m = json.loads(line)
        if not (t0 <= m["rx"] <= t1):
            continue
        kinds[m["ty"]] = kinds.get(m["ty"], 0) + 1
        if m["ty"] == "att":
            att.append(m["seq"])
            if last_rx is not None:
                gaps.append(m["rx"] - last_rx)
            last_rx = m["rx"]
        elif m["ty"] == "tim":
            tim_last = m
    lost = sum(max(0, b - a - 1) for a, b in zip(att, att[1:]))
    return dict(n=len(att), lost=lost, kinds=kinds, gaps=gaps, tim_last=tim_last)


def summarize(args):
    meta_path = args.out + "_meta.json"
    if os.path.exists(meta_path):
        meta = json.load(open(meta_path))
        t0, t1 = meta["start"], meta["start"] + meta["duration"]
    else:
        t0, t1 = 0.0, float("inf")
    tim, proc, sysm, led, estop = eval_serial(args.out + "_serial.log", t0, t1)
    tim = tim[1:] if len(tim) > 1 else tim  # az első (esetleg részleges) ablak nélkül
    proc = proc[1:] if len(proc) > 1 else proc
    udp = eval_udp(args.out + ".jsonl", t0, t1) if os.path.exists(args.out + ".jsonl") else None
    out = []
    w = len(tim)
    out.append(f"**Összesítő mérés** – {w} db 1 s-os IMU ablak, {len(sysm)} CPU-lekérdezés\n")
    out.append("| terület | mennyiség | érték |")
    out.append("|---|---|---|")
    if tim:
        late = sum(t["late"] for t in tim)
        out += [
            f"| IMU időzítés (Core 1) | periódus min / max | {min(t['tmin'] for t in tim)} / {max(t['tmax'] for t in tim)} µs |",
            f"| | eltérés min / max | {min(t['dmin'] for t in tim):+.0f} / {max(t['dmax'] for t in tim):+.0f} µs |",
            f"| | late (> 2 µs) | {late} ({late / w:.1f}/s) |",
            f"| | LED hibajelzés (> 100 µs, drop, missed, SPI hiba) | {led}× |",
            f"| | ISR → taszk latencia átl / max | {statistics.mean(t['lavg'] for t in tim):.2f} / {max(t['lmax'] for t in tim)} µs |",
            f"| | SPI olvasás átl / max | {statistics.mean(t['ravg'] for t in tim):.1f} / {max(t['rmax'] for t in tim)} µs |",
            f"| | missed / drops / spierr | {tim[-1]['missed'] - tim[0]['missed']} / {tim[-1]['drops'] - tim[0]['drops']}"
            f" / {tim[-1]['spierr'] - tim[0]['spierr']} |",
        ]
    if proc:
        out += [
            f"| Feldolgozás | szűrő átl / max | {statistics.mean(p['favg'] for p in proc):.2f} / {max(p['fmax'] for p in proc):.1f} µs |",
            f"| | PID+keverő min / átl / max | {min(p['pmin'] for p in proc):.2f} / {statistics.mean(p['pavg'] for p in proc):.2f}"
            f" / {max(p['pmax'] for p in proc):.1f} µs |",
            f"| | ctrl_step max | {max(p['cmax'] for p in proc):.1f} µs |",
        ]
        ages = [p['age'] for p in proc if p.get('age') is not None]
        if ages:  # 22. lépéstől: a minta kora a ctrl_step hívásakor (tartalék a 20 ms-os STALE-határig)
            out.append(f"| | minta kora max (STALE-határ 20 000 µs) | {max(ages):.0f} µs |")
        out += [
            f"| | vészleállítás / log drop | {estop} / {proc[-1]['ldrop']} |",
        ]
    if sysm:
        out += [
            f"| CPU (sysmon) | Core 0 terhelés átl / max | {statistics.mean(s['c0'] for s in sysm):.1f} / {max(s['c0'] for s in sysm):.1f} % |",
            f"| | Core 1 terhelés átl / max | {statistics.mean(s['c1'] for s in sysm):.1f} / {max(s['c1'] for s in sysm):.1f} % |",
            f"| | lekérdezés ideje max | {max(s['q'] for s in sysm)} µs |",
        ]
    if udp:
        n, lost = udp["n"], udp["lost"]
        g = udp["gaps"]
        tl = udp["tim_last"] or {}
        out += [
            f"| Telemetria (UDP) | att csomag / elveszett | {n} / {lost} ({100 * lost / max(1, n + lost):.3f}%) |",
            f"| | att sebesség | {n / max(1e-9, sum(g)):.1f} Hz |" if g else "| | att sebesség | – |",
            f"| | leghosszabb szünet | {max(g) * 1000:.0f} ms (> 200 ms: {sum(1 for x in g if x > 0.2)}×) |" if g else "| | szünet | – |",
            f"| | csomagok típusonként | " + ", ".join(f"{k} {v}" for k, v in sorted(udp['kinds'].items())) + " |",
            f"| | drón oldali tx_ok / tx_err | {tl.get('tx_ok', '–')} / {tl.get('tx_err', '–')} |",
        ]
    if sysm:
        names = sorted({k for s in sysm for k in s["tasks"]},
                       key=lambda k: (sysm[-1]["tasks"].get(k, ("9",))[0], -statistics.mean(
                           s["tasks"][k][2] for s in sysm if k in s["tasks"])))
        out.append("\n**Taszkonként** (a CPU % a 10 s-os ablakok átlaga és maximuma, a stack a legkisebb szabad érték)\n")
        out.append("| taszk | mag | prio | CPU átl % | CPU max % | min. szabad stack |")
        out.append("|---|---|---|---|---|---|")
        for k in names:
            v = [s["tasks"][k] for s in sysm if k in s["tasks"]]
            out.append(f"| {k} | {v[-1][0]} | {v[-1][1]} | {statistics.mean(x[2] for x in v):.2f} | "
                       f"{max(x[2] for x in v):.2f} | {min(x[3] for x in v)} B |")
    text = "\n".join(out) + "\n"
    print(text)
    with open(args.out + "_osszesito.md", "w") as f:
        f.write(text)
    print(f"Mentve: {args.out}_osszesito.md")


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description="drone_rtos 5 perces összesítő mérés")
    ap.add_argument("--serial", default="/dev/cu.usbserial-110")
    ap.add_argument("--drone", default="192.168.4.1")
    ap.add_argument("--port", type=int, default=5005, help="helyi UDP port")
    ap.add_argument("--drone-port", type=int, help="a drón UDP portja (alapból = --port)")
    ap.add_argument("--duration", type=float, default=300.0)
    ap.add_argument("--out", default=os.path.join(here, "meres_5perc"))
    ap.add_argument("--eval-only", action="store_true")
    ap.add_argument("--no-stats-at-half", dest="stats_at_half", action="store_false",
                    help="ne küldjön STATS parancsot a mérés felénél")
    args = ap.parse_args()
    if not args.eval_only:
        measure(args)
    summarize(args)


if __name__ == "__main__":
    main()
