#!/usr/bin/env python3
"""Serial terminal + logger for xiao-test.

Interactive:   python3 tools/term.py -l logs/t2_hotspot.csv
Scripted:      python3 tools/term.py -l logs/t5.csv -c sniff -c "ble on" -t 60
               (each -c is sent in order, 1 s apart; -t = seconds to keep logging, then exit)

Every line received is printed and, with -l, appended to the log as  host_iso_time,<line>.
Lines typed (interactive) are sent to the board. Ctrl-C to quit.
Needs pyserial (it is in the ESP-IDF python venv: use `idf.py`'s python, or pip install pyserial).
"""
import argparse, datetime, sys, threading, time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("-p", "--port", default="/dev/ttyACM0")
ap.add_argument("-l", "--log", help="append received lines to this file")
ap.add_argument("-c", "--cmd", action="append", default=[], help="command to send (repeatable)")
ap.add_argument("-t", "--time", type=float, help="exit after this many seconds (scripted mode)")
ap.add_argument("-q", "--quiet", action="store_true", help="do not echo F/B/P lines to the screen")
a = ap.parse_args()

s = serial.Serial()
s.port, s.baudrate, s.timeout = a.port, 115200, 0.2
s.dtr = False   # do not reset the board when opening the port
s.rts = False
s.open()
log = open(a.log, "a", buffering=1) if a.log else None
stop = False


ready = threading.Event()


def reader():
    buf = b""
    while not stop:
        buf += s.read(4096)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode(errors="replace").rstrip("\r")
            if "xiao-test ready" in line or line.startswith("S,"):
                ready.set()
            if log:
                log.write(datetime.datetime.now().isoformat(timespec="milliseconds") + "," + line + "\n")
            if not (a.quiet and line[:2] in ("F,", "B,", "P,")):
                print(line, flush=True)


def send(cmd):
    s.write((cmd + "\n").encode())


th = threading.Thread(target=reader, daemon=True)
th.start()
try:
    ready.wait(5)  # opening the port resets the board: wait for boot before sending
    time.sleep(0.3)
    for c in a.cmd:
        send(c)
        time.sleep(1.0)
    if a.time is not None:
        time.sleep(a.time)
    else:
        for line in sys.stdin:
            send(line.rstrip("\n"))
except KeyboardInterrupt:
    pass
stop = True
time.sleep(0.3)
