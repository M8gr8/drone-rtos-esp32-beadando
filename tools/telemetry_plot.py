#!/usr/bin/env python3
"""
drone_rtos telemetria-fogadó: UDP csomagok fogadása és élő roll/pitch grafikon.

Használat (a laptop a drón "drone_rtos" Wi-Fi hálózatához csatlakozik):
    python tools/telemetry_plot.py                     # élő grafikon
    python tools/telemetry_plot.py --log meres.jsonl   # + minden csomag mentése (utólagos kiértékeléshez)
    python tools/telemetry_plot.py --no-plot           # csak konzol (matplotlib nélkül is fut)

Protokoll:
  - A script másodpercenként "HELLO" csomagot küld a drónnak (192.168.4.1:5005). Ezzel iratkozik fel:
    a drón a HELLO küldőjének címére küld, és 3 s HELLO nélkül leáll a küldéssel.
  - A drón JSON csomagjai:
      {"ty":"att","seq":..,"t_us":..,"roll":..,"pitch":..}                  ~50 Hz
      {"ty":"tim","seq":..,"t_us":..,"n":..,"late":..,"T_avg":..,...}       1 Hz (IMU időzítés, szűrő/PID idő)
      {"ty":"ctl","seq":..,"armed":0/1,"estop":"-"|"TILT"|"STALE","u_roll":..,"u_pitch":..,
       "m":[4 kívánt kitöltés],"out":[4 ténylegesen kiadott PWM]}           10 Hz (szabályozó)
      {"ty":"sys","m":"light","q_us":..,"load":[c0,c1],"tasks":[[név,mag,prio,cpu%,szabad stack B],...]}
                                                                          ~10 s-onként vagy "STATS" kérésre
  - Parancs a drónnak: "STATS" -> azonnali CPU-statisztika (--stats N: N s-onként kéri).
"""
import argparse
import collections
import json
import socket
import sys
import time


class Telemetry:
    def __init__(self, sock, drone_addr, window_s, logf, stats_every=0.0, heartbeat=False):
        self.sock = sock
        self.drone_addr = drone_addr
        self.window_s = window_s
        self.logf = logf
        self.t = collections.deque()
        self.roll = collections.deque()
        self.pitch = collections.deque()
        self.last_hello = 0.0
        self.hello_err_shown = False
        self.last_seq = None
        self.received = 0
        self.lost = 0
        self.last_tim = None
        self.last_ctl = None
        self.last_sys = None
        self.stats_every = stats_every
        # Tilt-demo: 100 ms-onként TD_HB; ha a szkript/ablak megáll, a drón 300 ms után DISARM-ol.
        self.heartbeat = heartbeat
        self.last_hb = 0.0
        self.last_stats_req = time.monotonic()
        self.last_estop = "-"
        self.rate_hz = 0.0
        self._rate_count = 0
        self._rate_t0 = time.monotonic()

    def poll(self):
        now = time.monotonic()
        if now - self.last_hello >= 1.0:
            self.last_hello = now
            try:
                self.sock.sendto(b"HELLO", self.drone_addr)
                self.hello_err_shown = False
            except OSError as e:  # pl. nincs még Wi-Fi kapcsolat
                if not self.hello_err_shown:
                    print(f"HELLO küldése sikertelen ({e}); csatlakozz a drón Wi-Fi hálózatához", file=sys.stderr)
                    self.hello_err_shown = True

        if self.heartbeat and now - self.last_hb >= 0.1:
            self.last_hb = now
            try:
                self.sock.sendto(b"TD_HB", self.drone_addr)
            except OSError:
                pass

        if self.stats_every and now - self.last_stats_req >= self.stats_every:
            self.last_stats_req = now
            try:
                self.sock.sendto(b"STATS", self.drone_addr)
            except OSError:
                pass

        while True:
            try:
                data, _ = self.sock.recvfrom(2048)
            except BlockingIOError:
                break
            try:
                msg = json.loads(data)
            except ValueError:
                continue
            if self.logf:
                self.logf.write(json.dumps({"rx": time.time(), **msg}) + "\n")
            if msg.get("ty") == "att":
                self._on_att(msg)
            elif msg.get("ty") == "tim":
                self._on_tim(msg)
            elif msg.get("ty") == "ctl":
                self._on_ctl(msg)
            elif msg.get("ty") == "sys":
                self._on_sys(msg)

        if now - self._rate_t0 >= 1.0:
            self.rate_hz = self._rate_count / (now - self._rate_t0)
            self._rate_count = 0
            self._rate_t0 = now

    def _on_att(self, m):
        seq = m["seq"]
        if self.last_seq is not None:
            if seq > self.last_seq + 1:
                self.lost += seq - self.last_seq - 1
            elif seq <= self.last_seq:  # a drón újraindult
                self.t.clear(); self.roll.clear(); self.pitch.clear()
        self.last_seq = seq
        self.received += 1
        self._rate_count += 1
        t = m["t_us"] / 1e6
        self.t.append(t)
        self.roll.append(m["roll"])
        self.pitch.append(m["pitch"])
        while self.t and self.t[0] < t - self.window_s:
            self.t.popleft(); self.roll.popleft(); self.pitch.popleft()

    def _on_tim(self, m):
        self.last_tim = m
        print(f"[IMU] T {m['T_avg']:.2f} us (min {m['T_min']}, max {m['T_max']}) | late {m['late']} "
              f"| dev {m['dev_min']:+d}/{m['dev_max']:+d} us | lat max {m['lat_max']} us "
              f"| read {m['read_avg']:.0f}/{m['read_max']} us | proc {m['proc_avg']:.1f}/{m['proc_max']:.1f} us "
              f"| PID {m.get('pid_avg', 0):.2f}/{m.get('pid_max', 0):.2f} us "
              f"| missed {m['missed']} drops {m['drops']} | UDP {self.rate_hz:.1f} Hz, vesztés {self.loss_pct():.2f}%")

    def _on_ctl(self, m):
        self.last_ctl = m
        if m["estop"] != self.last_estop:
            print(f"[CTL] ESTOP {self.last_estop} -> {m['estop']} (armed={m['armed']}, összesen {m['estop_n']}x)")
            self.last_estop = m["estop"]

    def _on_sys(self, m):
        self.last_sys = m
        print(f"[CPU] {m['m']}, ablak {m['win']:.1f} s, lekérdezés {m['q_us']} us | "
              f"Core0 {m['load'][0]:.1f}%  Core1 {m['load'][1]:.1f}%")
        for name, core, prio, cpu, stack in m["tasks"]:
            print(f"      {name:<10} core {'-' if core < 0 else core} prio {prio:2d}  CPU {cpu:6.2f}%  "
                  f"stack szabad {stack:5d} B")

    def loss_pct(self):
        total = self.received + self.lost
        return 100.0 * self.lost / total if total else 0.0


def run_console(tel, duration):
    t_end = time.monotonic() + duration if duration else None
    last_print = 0.0
    while t_end is None or time.monotonic() < t_end:
        tel.poll()
        now = time.monotonic()
        if tel.t and now - last_print >= 0.5:
            last_print = now
            print(f"roll {tel.roll[-1]:+7.2f}  pitch {tel.pitch[-1]:+7.2f} deg  ({tel.rate_hz:.1f} Hz)")
        time.sleep(0.01)


# Bemutató mód (CONFIG_DEMO_MODE): billentyű -> parancs a drónnak. A matplotlib alap-billentyűit (l = log skála,
# s = mentés, h = home, o = zoom, ...) kikapcsoljuk, hogy ne ütközzenek.
DEMO_KEYS = {"l": "STRESS_LOW", "1": "STRESS_LOW", "h": "STRESS_HIGH", "2": "STRESS_HIGH",
             "o": "STRESS_OFF", "0": "STRESS_OFF", "s": "STATS"}


def send_cmd(tel, cmd, repeat=1):
    try:
        for _ in range(repeat):  # UDP: a DISARM-ot többször küldjük, ha egy csomag elveszne
            tel.sock.sendto(cmd.encode(), tel.drone_addr)
        print(f">>> {cmd}")
    except OSError as e:
        print(f"Parancs küldése sikertelen ({cmd}): {e}", file=sys.stderr)


def run_plot(tel, duration, png):
    import matplotlib
    import matplotlib.pyplot as plt

    for k in list(matplotlib.rcParams):
        if k.startswith("keymap."):
            matplotlib.rcParams[k] = []

    fig, (ax, axm) = plt.subplots(1, 2, figsize=(12, 5), gridspec_kw={"width_ratios": [4, 1]})
    names = ["M1", "M2", "M3", "M4"]
    bars_cmd = axm.bar([i - 0.2 for i in range(4)], [0] * 4, width=0.4, label="kívánt (PID / tilt-demo)", color="tab:gray")
    bars_out = axm.bar([i + 0.2 for i in range(4)], [0] * 4, width=0.4, label="PWM kimenet", color="tab:red")
    axm.set_xticks(range(4), names)
    axm.set_ylim(0, 1)
    axm.set_ylabel("kitöltés")
    axm.legend(loc="upper right", fontsize=7)
    axm.grid(True, axis="y", alpha=0.3)
    (l_roll,) = ax.plot([], [], label="roll", color="tab:blue")
    (l_pitch,) = ax.plot([], [], label="pitch", color="tab:orange")
    ax.set_xlabel("idő [s] (drón órája)")
    ax.set_ylabel("szög [fok]")
    ax.grid(True, alpha=0.3)
    ax.legend(loc="upper left")
    info = ax.text(0.99, 0.02, "", transform=ax.transAxes, ha="right", va="bottom", fontsize=8, family="monospace")
    fig.canvas.manager.set_window_title("drone_rtos telemetria")
    # Bemutató: mód + IMU jitter/late nagy felirattal (a drón 1 Hz-es tim csomagjából)
    demo_txt = fig.text(0.01, 0.985, "", ha="left", va="top", fontsize=13, family="monospace", weight="bold")
    fig.text(0.99, 0.985, "L/1: STRESS_LOW   H/2: STRESS_HIGH   O/0: STRESS_OFF   S: STATS   |   tilt-demo: T, majd Y = ARM, bármely más = STOP",
             ha="right", va="top", fontsize=8, color="dimgray")
    fig.subplots_adjust(top=0.72)
    def on_key(ev):
        # Tilt-demo: T = élesítési kérés (csak DISARMED-ből), Y = megerősítés (csak PENDING-ből).
        # MINDEN MÁS billentyű (és ARMED alatt bármelyik) -> azonnal TD_DISARM, utána a régi funkció (L/H/O/S).
        k = (ev.key or "").lower()
        td = (tel.last_ctl or {}).get("td", "OFF")
        if k == "t" and td == "DISARMED":
            send_cmd(tel, "TD_ARM_REQ")
            return
        if k == "y" and td == "PENDING":
            send_cmd(tel, "TD_ARM_CONFIRM")
            return
        if td != "OFF":
            send_cmd(tel, "TD_DISARM", repeat=3)
        if k in DEMO_KEYS and td != "ARMED":
            send_cmd(tel, DEMO_KEYS[k])

    fig.canvas.mpl_connect("key_press_event", on_key)
    # Tilt-demo: nagy ARMED / DISARMED felirat és a 4 motor kitöltése
    td_txt = fig.text(0.5, 0.90, "", ha="center", va="top", fontsize=26, weight="bold", family="monospace")
    td_sub = fig.text(0.5, 0.835, "", ha="center", va="top", fontsize=10, color="dimgray")

    t_end = time.monotonic() + duration if duration else None
    while plt.fignum_exists(fig.number) and (t_end is None or time.monotonic() < t_end):
        tel.poll()
        if tel.t:
            l_roll.set_data(tel.t, tel.roll)
            l_pitch.set_data(tel.t, tel.pitch)
            t1 = tel.t[-1]
            ax.set_xlim(t1 - tel.window_s, t1)
            lo = min(min(tel.roll), min(tel.pitch))
            hi = max(max(tel.roll), max(tel.pitch))
            pad = max(2.0, 0.1 * (hi - lo))
            ax.set_ylim(min(lo - pad, -10), max(hi + pad, 10))
            ax.set_title(f"roll {tel.roll[-1]:+.1f}°   pitch {tel.pitch[-1]:+.1f}°")
            tim = tel.last_tim
            ctl = tel.last_ctl
            if ctl:
                for b, v in zip(bars_cmd, ctl["m"]):
                    b.set_height(v)
                for b, v in zip(bars_out, ctl["out"]):
                    b.set_height(v)
                td = ctl.get("td", "OFF")
                if td != "OFF":
                    out = ctl["out"]
                    td_txt.set_text(f"{td}   M1 {out[0]*100:4.1f}%  M2 {out[1]*100:4.1f}%  "
                                     f"M3 {out[2]*100:4.1f}%  M4 {out[3]*100:4.1f}%")
                    td_txt.set_color({"ARMED": "red", "PENDING": "darkorange"}.get(td, "green"))
                    dd = ctl.get("td_d", [0, 0, 0, 0])
                    left = f"  |  hátra {ctl.get('td_left', 0)} s" if td in ("ARMED", "PENDING") else ""
                    td_sub.set_text(f"{ctl.get('td_msg', '')}{left}  |  dőlésből számolt (DISARMED-ben is): "
                                    + "  ".join(f"M{i+1} {v*100:.0f}%" for i, v in enumerate(dd)))
                    for b, v in zip(bars_cmd, dd):  # tilt-demo módban a szürke oszlop a demó kívánt értéke
                        b.set_height(v)
                    axm.set_ylim(0, 0.25)  # max. 20%
                state = ("PID: " if td != "OFF" else "") + ("ARMED" if ctl["armed"] else "DISARMED")
                if ctl["estop"] != "-":
                    state += f"  ESTOP:{ctl['estop']}"
                axm.set_title(state, color="tab:red" if ctl["estop"] != "-" else "black", fontsize=10)
            if tim:
                mode = tim.get("mode", "-")
                left = tim.get("mode_left", 0)
                worst = max(abs(tim["dev_min"]), abs(tim["dev_max"]))
                bad = worst > 100 or tim.get("missed", 0) or tim.get("drops", 0)
                demo_txt.set_text(
                    f"MÓD: {mode}{f' ({left} s)' if mode in ('LOW', 'HIGH') else ''}   |   "
                    f"IMU jitter max {worst} µs   late {tim['late']}/s   lat max {tim['lat_max']} µs"
                    + (f"   |   ESTOP {tim.get('estops', 0)}x" if tim.get("estops") else ""))
                demo_txt.set_color("tab:red" if bad else ("tab:orange" if mode in ("LOW", "HIGH") else "tab:green"))
            info.set_text(
                f"UDP {tel.rate_hz:4.1f} Hz, vesztés {tel.loss_pct():.2f}%"
                + (f"\nIMU late {tim['late']}/s, dev {tim['dev_min']:+d}/{tim['dev_max']:+d} us, "
                   f"lat max {tim['lat_max']} us, PID {tim.get('pid_avg', 0):.1f}/{tim.get('pid_max', 0):.1f} us"
                   if tim else "")
                + (f"\nPID u_roll {ctl['u_roll']:+.3f} u_pitch {ctl['u_pitch']:+.3f}" if ctl else "")
            )
        plt.pause(0.05)
    if png:
        fig.savefig(png, dpi=120)
        print(f"Kép mentve: {png}")


def main():
    ap = argparse.ArgumentParser(description="drone_rtos UDP telemetria élő grafikonnal")
    ap.add_argument("--drone", default="192.168.4.1", help="a drón IP címe (SoftAP: 192.168.4.1)")
    ap.add_argument("--port", type=int, default=5005, help="helyi UDP port (ide jönnek a csomagok)")
    ap.add_argument("--drone-port", type=int, help="a drón UDP portja (alapból = --port)")
    ap.add_argument("--window", type=float, default=10.0, help="a grafikon időablaka [s]")
    ap.add_argument("--log", help="JSONL fájl: minden fogadott csomag a fogadás idejével")
    ap.add_argument("--no-plot", action="store_true", help="grafikon nélkül, csak konzol")
    ap.add_argument("--duration", type=float, help="ennyi másodperc után kilép")
    ap.add_argument("--png", help="kilépéskor a grafikon mentése ebbe a fájlba")
    ap.add_argument("--stats", type=float, default=0.0, metavar="N",
                    help="N s-onként STATS parancs (azonnali CPU-statisztika); 0 = nem kér")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", args.port))
    sock.setblocking(False)
    drone_addr = (args.drone, args.drone_port or args.port)
    logf = open(args.log, "w") if args.log else None
    tel = Telemetry(sock, drone_addr, args.window, logf, args.stats, heartbeat=not args.no_plot)
    print(f"Hallgatózás: UDP *:{args.port}, HELLO -> {drone_addr[0]}:{drone_addr[1]} (Ctrl+C: kilépés)")

    try:
        if args.no_plot:
            run_console(tel, args.duration)
        else:
            run_plot(tel, args.duration, args.png)
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
        if logf:
            logf.close()
        print(f"Összesen: {tel.received} att csomag, {tel.lost} elveszett ({tel.loss_pct():.2f}%)")


if __name__ == "__main__":
    main()
