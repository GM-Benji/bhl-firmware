#!/usr/bin/env python3
"""Live reflector gain view for the xiao-test gain-test build.

  python3 tools/tune.py                      # USB console /dev/ttyACM0
  python3 tools/tune.py -p /dev/ttyUSB0      # USB-UART adapter on XIAO D6 (TX) / GND, 115200
  (Windows: -p COM5)

Shows one live line: median RSSI of the OFIARA_TEST hotspot over the last 2 s, gain vs baseline, a bar, frames in window.
Type a command + Enter:
  base            baseline = current median (do it with the antenna in the reference position, e.g. no reflector)
  mark <label>    store the current median/gain under a label (e.g. "mark 35mm"), printed in the results table
  table           show stored marks, best first
  quit            exit (marks are also appended to logs/tune_marks.csv)
  anything else   sent to the board (e.g. "find", "ch 6", "ssid OTHER", "tune on 1000"). Works only on the USB console, not over UART.
Every G line is logged to logs/tune_<time>.csv.
"""
import argparse, datetime, os, sys, threading, time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("-p", "--port", default="/dev/ttyACM0")
ap.add_argument("-b", "--baud", type=int, default=115200)
a = ap.parse_args()

os.makedirs("logs", exist_ok=True)
stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
log = open(f"logs/tune_{stamp}.csv", "a", buffering=1)
s = serial.Serial()
s.port, s.baudrate, s.timeout = a.port, a.baud, 0.2
s.dtr = False
s.rts = False
s.open()

state = {"med": None, "gain": None, "n": 0, "base": None, "ch": "", "info": "waiting for data..."}
marks = []
lock = threading.Lock()
stop = False


def bar(g):
    if g is None:
        return ""
    n = max(-20, min(20, int(round(g * 2))))  # 0.5 dB per block, +-10 dB full scale
    return ("<" * -n).rjust(20) + "|" + (">" * n).ljust(20)


def render():
    with lock:
        m, g, n, ch, info = state["med"], state["gain"], state["n"], state["ch"], state["info"]
    if m is None:
        line = f"  {info}"
    else:
        gs = f"{g:+5.1f} dB" if g is not None else "  (no base)"
        line = f"  RSSI {m:6.1f} dBm   gain {gs}  {bar(g)}  n={n:3d} {ch}"
    sys.stdout.write("\r\033[K" + line)
    sys.stdout.flush()


def reader():
    buf = b""
    while not stop:
        buf += s.read(4096)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode(errors="replace").strip()
            if line.startswith("G,"):
                log.write(datetime.datetime.now().isoformat(timespec="milliseconds") + "," + line + "\n")
                f = line.split(",")
                with lock:
                    if f[3] == "nan":
                        state.update(med=None, info=f"no frames from hotspot ({' '.join(f[8:])})")
                    else:
                        state.update(med=float(f[3]), n=int(f[2]), ch=f[8] if len(f) > 8 else "",
                                     gain=None if f[6] == "nan" else float(f[6]))
                render()
            elif line.startswith("I,") and ("found" in line or "locked" in line or "baseline" in line or "WARNING" in line):
                sys.stdout.write("\r\033[K  " + line.split(",", 2)[2] + "\n")
                render()


def table():
    print("\r\033[K  label            median  gain")
    for lab, m, g in sorted(marks, key=lambda x: -x[1]):
        print(f"  {lab:15s} {m:7.1f}  {'' if g is None else f'{g:+.1f}'}")
    if marks:
        print(f"  best: {max(marks, key=lambda x: x[1])[0]}")


threading.Thread(target=reader, daemon=True).start()
print(__doc__.split("Type a command")[0].strip().splitlines()[0])
print("commands: base | mark <label> | table | quit | <board command>")
try:
    for cmd in sys.stdin:
        cmd = cmd.strip()
        if not cmd:
            continue
        if cmd == "quit":
            break
        if cmd == "base":
            s.write(b"tune base\n")
        elif cmd.startswith("mark"):
            lab = cmd[4:].strip() or f"pos{len(marks) + 1}"
            with lock:
                m, g = state["med"], state["gain"]
            if m is None:
                print("\r\033[K  no data to mark")
            else:
                marks.append((lab, m, g))
                with open("logs/tune_marks.csv", "a") as fm:
                    fm.write(f"{datetime.datetime.now().isoformat(timespec='seconds')},{lab},{m},{'' if g is None else g}\n")
                print(f"\r\033[K  marked {lab}: {m:.1f} dBm" + ("" if g is None else f", gain {g:+.1f} dB"))
        elif cmd == "table":
            table()
        else:
            s.write((cmd + "\n").encode())
        render()
except KeyboardInterrupt:
    pass
stop = True
print()
table()
