#!/usr/bin/env python3
"""Pair frames seen by two boards (XIAO #1 directional, XIAO #2 reference) by transmitter MAC + 802.11 seq + frame type.

  python3 tools/pair.py logs/x1.csv logs/x2.csv [--mac aa:bb:..] [--exclude aa:bb:..] [--yaw-bins 30]

Input: term.py logs (host_time,F,ms,type,addr2,seq,rssi,ch,ssid,ds_ch,len,yaw). Frames are matched within +-2 s host time,
which also disambiguates the 12-bit seq wrap. Output: pairing rate, and per transmitter the median/IQR of
RSSI_x1, RSSI_x2 and diff = RSSI_x1 - RSSI_x2. With --mac, also diff by yaw bin (yaw from XIAO #1's IMU).
"""
import argparse, csv, datetime, statistics as st
from collections import defaultdict


def load(path):
    out = []
    for r in csv.reader(open(path, errors="replace")):
        if len(r) >= 8 and r[1] == "F":
            try:
                t = datetime.datetime.fromisoformat(r[0]).timestamp()
                yaw = float(r[11]) if len(r) > 11 and r[11] not in ("", "-1.0") else None
                out.append((t, r[4], int(r[5]), r[3], int(r[6]), yaw))
            except (ValueError, IndexError):
                pass
    return out


def q(v, p):
    v = sorted(v)
    return v[min(len(v) - 1, int(p * len(v)))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("x1")
    ap.add_argument("x2")
    ap.add_argument("--mac", help="only this transmitter (and show diff by yaw)")
    ap.add_argument("--exclude", action="append", default=[])
    ap.add_argument("--yaw-bins", type=int, default=30)
    ap.add_argument("--min", type=int, default=20, help="min paired frames to list a transmitter")
    a = ap.parse_args()
    f1, f2 = load(a.x1), load(a.x2)
    idx = defaultdict(list)
    for t, mac, seq, typ, rssi, _ in f2:
        idx[(mac, seq, typ)].append((t, rssi))
    pairs = defaultdict(list)
    n1 = defaultdict(int)
    n2 = defaultdict(int)
    for _, mac, _, _, _, _ in f2:
        n2[mac] += 1
    for t, mac, seq, typ, rssi, yaw in f1:
        if mac in a.exclude or (a.mac and mac != a.mac):
            continue
        n1[mac] += 1
        for t2, r2 in idx.get((mac, seq, typ), []):
            if abs(t2 - t) < 2.0:
                pairs[mac].append((rssi, r2, yaw))
                break
    tot1 = sum(n1.values())
    totp = sum(len(v) for v in pairs.values())
    print(f"frames x1={tot1} x2={sum(n2[m] for m in n1)} paired={totp} ({100 * totp / max(tot1, 1):.0f} % of x1)")
    print(f"{'transmitter':17s} {'n1':>5s} {'n2':>5s} {'pair':>5s} {'x1 med':>7s} {'x2 med':>7s} {'diff med':>8s} {'diff IQR':>8s} {'x1 IQR':>6s} {'x2 IQR':>6s}")
    for mac, v in sorted(pairs.items(), key=lambda kv: -len(kv[1])):
        if len(v) < a.min:
            continue
        r1 = [x[0] for x in v]; r2 = [x[1] for x in v]; d = [x[0] - x[1] for x in v]
        print(f"{mac:17s} {n1[mac]:5d} {n2[mac]:5d} {len(v):5d} {st.median(r1):7.1f} {st.median(r2):7.1f} {st.median(d):8.1f} "
              f"{q(d, .75) - q(d, .25):8.1f} {q(r1, .75) - q(r1, .25):6.1f} {q(r2, .75) - q(r2, .25):6.1f}")
    if a.mac and pairs.get(a.mac):
        by = defaultdict(list)
        for r1, r2, yaw in pairs[a.mac]:
            if yaw is not None:
                by[int(yaw // a.yaw_bins) * a.yaw_bins].append((r1, r2))
        if by:
            print(f"\ndiff by yaw ({a.yaw_bins} deg bins, yaw from XIAO #1 IMU):")
            print(f"{'yaw':>5s} {'n':>4s} {'x1 med':>7s} {'x2 med':>7s} {'diff med':>8s}")
            for b in sorted(by):
                v = by[b]
                print(f"{b:5d} {len(v):4d} {st.median(x[0] for x in v):7.1f} {st.median(x[1] for x in v):7.1f} "
                      f"{st.median(x[0] - x[1] for x in v):8.1f}")


if __name__ == "__main__":
    main()
