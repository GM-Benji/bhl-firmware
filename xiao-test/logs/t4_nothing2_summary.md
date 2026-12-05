# T4 SoftAP + captive portal, Nothing Phone 2 (Android), 2026-12-05 20:19-20:28 (raw: t4_nothing2.csv)
Board: XIAO ESP32S3 + FPC, `ap` mode, SSID SOS_RATOWNICY (open, ch 6), sniffer on, autolock on the station that joins. Phone ~1-3 m.

- First join 20:20:36 with a random MAC 52:59:2f:c5:49:72 (flagged). The portal request came in the same second, i.e. **captive portal
  opened automatically** on Android, and pings started 2 s later.
- Rejoin after "Use device MAC": real MAC 3c:b0:ed:2b:6d:5d at 20:23:03, autolock re-locked to it. The old random entry stayed in
  the AP station list (stale, RSSI frozen) until it timed out. No "station left" event for either during the test.

| step | s | phone frames/s avg | median | min-max | seconds with 0 frames | RSSI median |
|---|---|---|---|---|---|---|
| 1 page open, polling ON (5 pings/s) | 73 | 62.8 | 63 | 18-131 | 0 | -40 |
| 2+3 polling OFF / browser closed (not separable) | 101 | 27.6 | 12 | 0-103 | 1 | -42 |
| 4 screen off | ~30 | 4.7 | 0 | 0-45 | 24 | -44 |
| 5 screen on, page reopened | 66 | 36.5 | 21 | 0-112 | 3 | -45 |

- Screen off: the phone stayed associated but sent **nothing for 21 s straight** (20:26:04-20:26:25). Frames came back when the screen came on.
- Comparison: hotspot beacons give ~12-14 frames/s (T5). A connected phone with the portal open gives ~60/s; with the screen off, ~0.
- Frames are mostly QoS data (4474 of 4510 in step 1), so the sniffer's data filter is what matters for this target.

Conclusions / ideas:
- The main targeting method works on Android: auto-portal, stable MAC once "device MAC" is set, ~5x the hotspot sample rate.
- A screen-off phone is almost invisible. Untested idea: have the AP actively ping the station's IP (e.g. ICMP/ARP every 200 ms).
  A power-saving phone must wake on DTIM to answer, which should create frames without user action. Worth testing next.
- Private MAC is on by default on Android. A victim won't turn it off, but the MAC only changes per network/rejoin, so locking on
  the joined station's current MAC still works (autolock).
- Not tested: iPhone, distance >3 m, through obstacles.
