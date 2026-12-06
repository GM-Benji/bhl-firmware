#!/usr/bin/env python3
"""Live view of the two-board scanner: master + slave on USB at the same time.

    tools/duo                 # finds both boards, shows a status line per board every second
    tools/duo -d              # also every paired frame (D lines)
    tools/duo -a              # everything the boards print

Type while it runs:   m <cmd>  -> master,  s <cmd> -> slave,  b <cmd> -> both,  q -> quit
  e.g.  m duo clear (reset directions)  m imu zero  m duo dev (device table)  m duo mode ble|normal
        m duo scan off (stay on the hotspot channel)  m duo offset 3  m oled ssd1306  b status
Raw logs: logs/duo_<time>_master.csv and _slave.csv
"""
import argparse, datetime, os, sys, threading, time
import serial, serial.tools.list_ports

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("-d", action="store_true", help="show paired frames (D lines)")
ap.add_argument("-a", action="store_true", help="show all lines")
ap.add_argument("--ports", help="comma-separated ports instead of auto-detect")
a = ap.parse_args()

C = sys.stdout.isatty()
def col(c, s): return f"\033[{c}m{s}\033[0m" if C else s
TAG = {"master": col("1;36", "[MASTER]"), "slave": col("1;35", "[SLAVE] "), None: col("2", "[?]     ")}

os.chdir(os.path.dirname(os.path.abspath(__file__)) + "/..")
os.makedirs("logs", exist_ok=True)
stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
stop = False
plock = threading.Lock()
boards = {}          # port -> Board
state = {"master": {}, "slave": {}}


def say(s):
    with plock:
        print(s, flush=True)


def esp_ports():
    if a.ports:
        return a.ports.split(",")
    return sorted(p.device for p in serial.tools.list_ports.comports() if p.vid == 0x303A)


def fnum(x, fmt="{:.0f}"):
    try:
        v = float(x)
        return "--" if v != v else fmt.format(v)
    except ValueError:
        return x


def pretty_x(role, f):
    ok, bad = col("32", "OK"), col("31", "NO")
    if role == "master" and len(f) >= 24:
        (ms, _, ch, tok, mn, mm, sn, sm, pairs, dm, yaw, best, bestd, age, sch, smode, crc,
         mode, nw, nb, sfr, pall, name) = f[1:24]
        link = int(age) < 3000
        state["master"].update(link=link, pairs=int(pall), sfr=int(sfr), crc=int(crc), mode=mode, tgt=tok == "1")
        mtxt = col("1;34", "BLE-ONLY") if mode == "ble" else "WIFI+BLE"
        return (f"{mtxt} ch{ch:>2}  devices wifi {nw} ble {nb}  target {col('1', name)}: own {fnum(mm)} "
                f"slave {fnum(sm)} diff {col('1', fnum(dm, '{:+.1f}'))} dB  best "
                f"{'--' if best == '-1' else best + ' deg (' + fnum(bestd, '{:+.1f}') + ')'}  yaw {fnum(yaw)}  "
                f"pairs {pall}/s  slave frames {sfr}/s  link {ok if link else bad}  crc {crc}")
    if role == "slave" and len(f) >= 10:
        ms, _, ch, mode, nw, nb, sent, age, crc = f[1:10]
        link = int(age) < 3000
        state["slave"].update(link=link, crc=int(crc), mode=mode)
        return (f"{'BLE-ONLY' if mode == 'ble' else 'WIFI+BLE'} ch{ch:>2}  heard wifi {nw}/s ble {nb}/s  "
                f"sent {sent}/s  link {ok if link else bad}  crc {crc}")
    return ",".join(f)


class Board:
    def __init__(self, port):
        self.port, self.role, self.s = port, None, None
        self.log = None
        self.open()
        threading.Thread(target=self.reader, daemon=True).start()

    def open(self):
        p = serial.Serial()
        p.port, p.baudrate, p.timeout = self.port, 115200, 0.2
        p.dtr = p.rts = False
        p.exclusive = True
        p.open()
        self.s = p

    def send(self, cmd):
        try:
            self.s.write((cmd + "\n").encode())
        except Exception:
            pass

    def set_role(self, r):
        if r == self.role:
            return
        self.role = r
        self.log = open(f"logs/duo_{stamp}_{r}.csv", "a", buffering=1)
        say(f"{TAG[r]} on {self.port}")

    def reader(self):
        buf = b""
        tq = 0
        while not stop:
            try:
                if self.role is None and time.time() - tq > 1.5:
                    tq = time.time()
                    self.send("role")
                buf += self.s.read(4096)
            except Exception:
                say(f"{TAG[self.role]} {col('33', 'disconnected, waiting for it to come back...')}")
                try:
                    self.s.close()
                except Exception:
                    pass
                while not stop:
                    time.sleep(1)
                    try:
                        if not os.path.exists(self.port):
                            continue
                        self.open()
                        say(f"{TAG[self.role]} back")
                        break
                    except Exception:
                        pass
                buf = b""
                continue
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode(errors="replace").strip()
                if not line:
                    continue
                if "role=" in line or line.startswith("I,") and ",role " in line:
                    r = line.split("role=" if "role=" in line else "role ")[1].split()[0]
                    if r in ("master", "slave"):
                        self.set_role(r)
                    elif r == "none":
                        say(f"[?] {self.port} runs firmware without a role: flash it with ./flash -b master or -b slave")
                if self.log:
                    self.log.write(datetime.datetime.now().isoformat(timespec="milliseconds") + "," + line + "\n")
                self.show(line)

    def show(self, line):
        f = line.split(",")
        k = f[0]
        if a.a:
            say(f"{TAG[self.role]} {line}")
        elif k == "X":
            say(f"{TAG[self.role]} {pretty_x(self.role, f)}")
        elif k in ("D", "N") and a.d:
            say(f"{TAG[self.role]} {col('2', line)}")
        elif k in ("I", "E") or line.startswith("> "):
            if "status mode" in line and not a.a:
                return
            say(f"{TAG[self.role]} {col('31', line) if k == 'E' else line}")


def watcher():
    while not stop:
        for p in esp_ports():
            if p not in boards:
                try:
                    boards[p] = Board(p)
                except Exception as e:
                    say(f"[?] cannot open {p}: {e}")
        time.sleep(1)


def verdict():
    """one summary line every 10 s: does the setup work?"""
    while not stop:
        time.sleep(10)
        m, s = state["master"], state["slave"]
        if not m or not s:
            missing = [r for r in ("master", "slave") if not state[r]]
            say(col("33", f"== waiting for: {', '.join(missing)} (both on USB? flashed with ./flash -b master / -b slave?)"))
            continue
        probs = []
        if not m.get("link") or not s.get("link"):
            probs.append("UART link down (wires: master D6->slave D7, master D7<-slave D6, GND-GND)")
        elif m.get("sfr", 0) == 0:
            probs.append("no frames from the slave reach the master")
        elif m.get("pairs", 0) == 0:
            probs.append("no paired frames yet")
        if m.get("mode") != s.get("mode"):
            probs.append(f"modes differ (master {m.get('mode')}, slave {s.get('mode')})")
        if m.get("crc", 0) or s.get("crc", 0):
            probs.append(f"checksum errors master {m.get('crc')} slave {s.get('crc')} (loose wire / missing GND)")
        say(col("32", "== SETUP OK: link up, same mode, frames paired") if not probs
            else col("31", "== CHECK: " + "; ".join(probs)))


say(col("1", "=== Two-board scanner monitor ===") + "  (m/s/b <cmd> to send, q to quit, -h for help)")
threading.Thread(target=watcher, daemon=True).start()
threading.Thread(target=verdict, daemon=True).start()
try:
    while True:
        cmd = sys.stdin.readline()
        if not cmd:
            while True:
                time.sleep(1)
        cmd = cmd.strip()
        if cmd in ("q", "quit", "exit"):
            break
        if len(cmd) > 2 and cmd[1] == " " and cmd[0] in "msb":
            for b in list(boards.values()):
                if cmd[0] == "b" or b.role == {"m": "master", "s": "slave"}[cmd[0]]:
                    b.send(cmd[2:])
        elif cmd:
            say("type: m <cmd> (master), s <cmd> (slave), b <cmd> (both), q (quit)")
except KeyboardInterrupt:
    pass
stop = True
say(f"logs: logs/duo_{stamp}_master.csv / _slave.csv")
