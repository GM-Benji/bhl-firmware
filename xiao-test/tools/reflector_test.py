#!/usr/bin/env python3
"""Guided reflector test: finds the best antenna position in the corner reflector and measures the reflector gain.

Run (board with the reflector-tune firmware on USB, hotspot OFIARA_TEST on, 2.4 GHz, 3-5 m away):
    ~/.espressif/tools/python/v6.1.1/venv/bin/python tools/reflector_test.py
Options: --port /dev/ttyACM0 (auto-detected), --ssid OFIARA_TEST, --size large|small, --positions 30,35,40

The script:
  1. waits until the board has found and locked onto the hotspot,
  2. asks for the reflector size and builds the list of marks (distance antenna <- reflector apex, 5 mm steps),
  3. measures the bare antenna (baseline), then every mark, then front/back. Each step starts only after you press Enter,
  4. prints a table, the best mark and the gain, and saves logs/reflector_<time>.csv + .md.
At each prompt: Enter = measure, s = skip, r = redo the previous step, q = finish now.
"""
import argparse, datetime, os, statistics as st, sys, threading, time

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.exit("pyserial missing: run with ~/.espressif/tools/python/v6.1.1/venv/bin/python, or: pip install pyserial")

SETTLE_S = 2.0      # ignore frames right after Enter (hands moving away)
MIN_FRAMES = 30     # frames per measurement
MAX_S = 20.0        # give up after this long

ap = argparse.ArgumentParser(description="Guided reflector position / gain test")
ap.add_argument("--port")
ap.add_argument("--ssid", default="OFIARA_TEST")
ap.add_argument("--size", choices=["large", "small"])
ap.add_argument("--positions", help="comma-separated marks in mm, overrides --size")
ap.add_argument("--bare-only", action="store_true", help="only the baseline (antenna without reflector)")
a = ap.parse_args()

B = "\033[1m"; G_ = "\033[32m"; Y_ = "\033[33m"; R_ = "\033[31m"; C_ = "\033[36m"; N = "\033[0m"


def find_port():
    if a.port:
        return a.port
    esp = [p.device for p in serial.tools.list_ports.comports() if p.vid == 0x303A]
    if len(esp) == 1:
        return esp[0]
    if not esp:
        sys.exit(f"{R_}No XIAO found on USB. Plug it in (or give --port).{N}")
    sys.exit(f"{R_}Several boards found: {', '.join(esp)}. Choose one with --port.{N}")


port = find_port()


def open_port():
    global port
    if not a.port:                       # replugged boards can come back under another name
        esp = [x.device for x in serial.tools.list_ports.comports() if x.vid == 0x303A]
        if len(esp) == 1:
            port = esp[0]
    p = serial.Serial()
    p.port, p.baudrate, p.timeout = port, 115200, 0.2
    p.dtr = False
    p.rts = False
    p.exclusive = True                   # keep ModemManager & co. off the port after a replug
    p.open()
    return p


s = open_port()

os.makedirs("logs", exist_ok=True)
stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
rawlog = open(f"logs/reflector_{stamp}_raw.csv", "a", buffering=1)

lock = threading.Lock()
st_ = {"target": None, "ch": None, "frames": [], "collect": False, "last_g": None, "booted": False, "need_setup": True}
stop = False


def reconnect():
    """Board unplugged / reset: wait until the port is back (the board then boots and searches the hotspot again)."""
    global s
    sys.stdout.write(f"\r\033[K  {Y_}Board disconnected (power off / unplugged). Your results so far are kept. "
                     f"Plug it back in when ready...{N}\n")
    with lock:
        st_["target"] = None
        st_["booted"] = False
        st_["collect"] = False
        st_["need_setup"] = True
    try:
        s.close()
    except Exception:
        pass
    time.sleep(1.0)
    while not stop:
        try:
            p = open_port()
            time.sleep(0.5)
            p.read(4096)                 # must survive one read, otherwise the device is still re-enumerating
            s = p
            sys.stdout.write(f"\r\033[K  {G_}Board is back. It will find the hotspot again before the next measurement.{N}\n")
            return True
        except Exception:
            try:
                p.close()
            except Exception:
                pass
            time.sleep(1.0)
    return False


def reader():
    buf = b""
    while not stop:
        try:
            buf += s.read(4096)
        except Exception:
            if not reconnect():
                return
            buf = b""
            continue
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode(errors="replace").strip()
            rawlog.write(datetime.datetime.now().isoformat(timespec="milliseconds") + "," + line + "\n")
            f = line.split(",")
            with lock:
                if "xiao-test ready" in line:
                    # board (re)booted: it starts quiet (no F lines) and locks the hotspot by itself, so the
                    # script must send its setup (find + "v 1") again before the next measurement
                    st_["target"] = None
                    st_["collect"] = False
                    st_["need_setup"] = True
                    st_["booted"] = True
                elif line.startswith("I,") and "target locked" in line and not st_["need_setup"]:
                    st_["target"] = line.split("target locked ")[1].split()[0]
                elif line.startswith("I,") and "found '" in line:
                    st_["ch"] = line.split(" on ch ")[1].split()[0]
                elif f[0] == "F" and len(f) > 6 and st_["collect"] and f[3] == st_["target"]:
                    st_["frames"].append(int(f[5]))
                elif f[0] == "G":
                    st_["last_g"] = f


def send(cmd):
    try:
        s.write((cmd + "\n").encode())
    except Exception:
        pass   # reader thread handles the reconnect


def wait_for_lock(t0=None):
    """Send the setup (ssid, find, v 1) and wait until the board has locked onto the hotspot.
    Starts over only if the board reboots / reconnects while searching."""
    t_start = time.time()
    while True:
        tb = time.time()
        while not st_["booted"] and time.time() - tb < 6:
            time.sleep(0.1)
        time.sleep(0.3)
        with lock:
            st_["need_setup"] = False
            st_["target"] = None
        send(f"ssid {a.ssid}")
        send("find")
        send("v 1")
        spin = "|/-\\"
        i = 0
        while st_["target"] is None and not st_["need_setup"]:
            sys.stdout.write(f"\r  {spin[i % 4]} searching for '{a.ssid}' on channels 1-13 ... {int(time.time() - t_start)} s ")
            sys.stdout.flush()
            i += 1
            time.sleep(0.25)
            if time.time() - t_start > 60 and i % 40 == 0:
                sys.stdout.write(f"\n  {Y_}Still not found: check the hotspot name ('{a.ssid}', exact case) and that it is 2.4 GHz.{N}\n")
        if st_["target"] is not None:
            break
    time.sleep(1.5)


def ask(prompt):
    try:
        return input(prompt).strip().lower()
    except EOFError:
        return "q"


def measure(label):
    """Collect MIN_FRAMES target frames after SETTLE_S. Returns (median, p25, p75, n) or None."""
    time.sleep(SETTLE_S)
    with lock:
        st_["frames"] = []
        st_["collect"] = True
    t0 = time.time()
    while True:
        time.sleep(0.25)
        with lock:
            fr = list(st_["frames"])
            lost = st_["target"] is None or st_["need_setup"]
        if lost:
            print(f"\n  {Y_}Board restarted during this measurement: press Enter to measure this step again.{N}")
            return None
        el = time.time() - t0
        cur = f"{st.median(fr):6.1f} dBm" if fr else "   --    "
        bar = "#" * min(30, len(fr)) + "." * max(0, 30 - len(fr))
        sys.stdout.write(f"\r  measuring {label:>10s}  [{bar}] {len(fr):3d}/{MIN_FRAMES}  {cur}  {el:4.1f}s ")
        sys.stdout.flush()
        if len(fr) >= MIN_FRAMES or el > MAX_S:
            break
    with lock:
        st_["collect"] = False
    print()
    if len(fr) < 5:
        print(f"  {R_}Only {len(fr)} frames from the hotspot in {MAX_S:.0f} s. Is it still on / in range? Press Enter to retry this step.{N}")
        with lock:
            st_["need_setup"] = True          # resend the setup before retrying
        return None
    fr.sort()
    return st.median(fr), fr[len(fr) // 4], fr[(3 * len(fr)) // 4], len(fr)


threading.Thread(target=reader, daemon=True).start()

print(f"\n{B}=== Reflector test ==={N}   board: {port}\n")
print(f"Step 1/4  {B}Connecting to the hotspot{N}")
print(f"  Turn on the phone hotspot '{a.ssid}' (2.4 GHz band, e.g. Nothing: Hotspot -> AP band 2.4 GHz)")
print(f"  and put the phone 3-5 m from the antenna at the same height, line of sight. It must not move during the test.")
wait_for_lock(time.time())
with lock:
    g = st_["last_g"]
print(f"\r  {G_}Connected: hotspot {st_['target']} on channel {st_['ch']}{N}" + (f", currently {g[3]} dBm" if g and g[3] != 'nan' else "") + " " * 20)

# ---- marks ----
if a.bare_only:
    marks = []
elif a.positions:
    marks = [int(x) for x in a.positions.split(",")]
else:
    size = a.size
    while size not in ("large", "small"):
        size = {"l": "large", "s": "small", "large": "large", "small": "small"}.get(
            ask(f"\nStep 2/4  {B}Which reflector?{N}  [l]arge (walls 120x110 mm) or [s]mall (90x80 mm): "), None)
    marks = list(range(30, 76, 5)) if size == "large" else list(range(30, 56, 5))
if marks:
    print(f"\n  Marks to test (antenna distance from the reflector apex/corner): {', '.join(f'{m} mm' for m in marks)}")
print(f"  At every prompt: {B}Enter{N} = measure, {B}s{N} = skip, {B}r{N} = redo previous, {B}q{N} = finish now.")
print(f"  Keep your hands and body away from the antenna and out of the line to the phone while it measures.")

steps = [("bare", f"{B}Baseline{N}: take the reflector away (or the antenna out of it). Bare antenna at the same spot, same height, "
                  f"long side vertical")]
steps += [(f"{m}mm", f"Put the reflector on, open side facing the phone. Set the antenna to the {B}{C_}{m} mm{N} mark")
          for m in marks]
if marks:
  steps += [("back", f"{B}Front/back check{N}: put the antenna back on the {B}BEST{N} mark, then turn the whole reflector "
                   f"{B}180 deg{N} so its back faces the phone")]

res = {}
k = 0
print(f"\nStep 3/4  {B}Measurements{N} ({len(steps)} steps)")
while k < len(steps):
    key, text = steps[k]
    if key == "back":
        cand = {kk: v for kk, v in res.items() if kk.endswith("mm") and v}
        if not cand:
            break
        best = max(cand, key=lambda kk: cand[kk][0])
        text = text.replace("BEST", best)
    print(f"\n  [{k + 1}/{len(steps)}] {text}.")
    c = ask("        Press Enter when the setup is complete: ")
    if c == "q":
        break
    if c == "s":
        k += 1
        continue
    if c == "r" and k > 0:
        k -= 1
        continue
    if st_["target"] is None or st_["need_setup"]:
        print(f"  Waiting for the board to find the hotspot again...")
        wait_for_lock(time.time())
        print(f"\r\033[K  {G_}Hotspot locked again (channel {st_['ch']}).{N}")
    r = measure(key)
    res[key] = r
    if r:
        base = res.get("bare")
        gain = f",  gain vs bare {r[0] - base[0]:+.1f} dB" if base and key != "bare" else ""
        noisy = f"  {Y_}(spread {r[2] - r[1]} dB: something moved? press r to redo){N}" if r[2] - r[1] > 4 else ""
        print(f"  {G_}{key}: median {r[0]:.1f} dBm{N} (IQR {r[1]}..{r[2]}, {r[3]} frames){gain}{noisy}")
        k += 1

# ---- results ----
print(f"\nStep 4/4  {B}Results{N}")
base = res.get("bare")
rows = [(kk, v) for kk, v in res.items() if v]
if not rows:
    print("  nothing measured")
else:
    print(f"  {'step':8s} {'median':>8s} {'IQR':>9s} {'frames':>6s} {'gain':>7s}")
    for kk, v in rows:
        gain = f"{v[0] - base[0]:+6.1f}" if base and kk != "bare" else "   -  "
        print(f"  {kk:8s} {v[0]:8.1f} {v[1]:4d}..{v[2]:<4d} {v[3]:6d} {gain}")
    mm = {kk: v for kk, v in rows if kk.endswith("mm")}
    lines = []
    if mm:
        best = max(mm, key=lambda kk: mm[kk][0])
        lines.append(f"Best mark: {best} ({mm[best][0]:.1f} dBm)")
        if base:
            lines.append(f"Reflector gain at best mark: {mm[best][0] - base[0]:+.1f} dB vs bare antenna")
        close = [kk for kk in mm if kk != best and mm[best][0] - mm[kk][0] <= 1.0]
        if close:
            lines.append(f"Within 1 dB of the best: {', '.join(close)} (differences this small are within noise; repeat these to decide)")
        if "back" in res and res["back"]:
            fb = mm[best][0] - res['back'][0]
            lines.append(f"Front/back ratio: {fb:+.1f} dB")
            if fb < 0:
                lines.append("Back is LOUDER than front: check that the open side faced the phone, or reflections dominate here")
    for l in lines:
        print(f"  {G_}{B}{l}{N}")
    with open(f"logs/reflector_{stamp}.csv", "w") as fc:
        fc.write("step,median_dbm,p25,p75,frames,gain_vs_bare_db\n")
        for kk, v in rows:
            fc.write(f"{kk},{v[0]},{v[1]},{v[2]},{v[3]},{'' if not base or kk == 'bare' else round(v[0] - base[0], 1)}\n")
    with open(f"logs/reflector_{stamp}.md", "w") as fm:
        fm.write(f"# Reflector test {stamp}\nHotspot {a.ssid} on ch {st_['ch']}. {MIN_FRAMES} frames per step after {SETTLE_S:.0f} s settle.\n\n")
        fm.write("| step | median dBm | IQR | frames | gain vs bare |\n|---|---|---|---|---|\n")
        for kk, v in rows:
            fm.write(f"| {kk} | {v[0]:.1f} | {v[1]}..{v[2]} | {v[3]} | {'' if not base or kk == 'bare' else f'{v[0] - base[0]:+.1f}'} |\n")
        fm.write("\n" + "\n".join(f"- {l}" for l in lines) + "\n")
    print(f"\n  Saved: logs/reflector_{stamp}.csv, .md (summary) and _raw.csv (serial log)")
stop = True
send("v 0")
time.sleep(0.3)
