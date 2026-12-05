# T4b: AP-side ping wakes a screen-off phone, Nothing Phone 2, 2026-12-05 20:40-20:46 (raw: t4_ping2.csv)
Phone joined SOS_RATOWNICY (reconnected manually after the board reset) with its real MAC 3c:b0:ed:xx:xx:xx, IP 192.168.4.2 via the
board's DHCP. Screen off, phone lying still ~1-3 m from the antenna. The board toggled the ping itself (`ping <ms>` / `ping off`), 60 s per phase.

| phase (screen off) | phone frames/s avg | median | min | seconds with 0 frames | longest silence | ping replies (late/lost) | RTT median |
|---|---|---|---|---|---|---|---|
| no ping (baseline) | 7.1 | 0 | 0 | 46 of 60 | 24.0 s | – | – |
| ping every 200 ms | **47.0** | **42** | 10 | **0** | 0.6 s | 233 (64) | 66 ms |
| no ping | 11.8 | 0 | 0 | 34 of 59 | 20.9 s | – | – |
| ping every 100 ms | 36.1 | 21 | 14 | 0 | 0.6 s | 391 (211) | 30 ms |
| ping every 1000 ms | 28.1 | 13 | 3 | 0 | 1.0 s | 59 (0) | 106 ms |

- Pinging from the AP keeps a sleeping phone continuously visible: no silent second at any interval, vs 20-24 s silences without ping.
- 200 ms is the best setting here: highest rate (~42-47 frames/s, close to the ~60/s with the portal open and screen on).
  At 100 ms the phone answers less reliably (35 % late/lost), and 1000 ms still gives 13-28 frames/s, since each ping wakes the radio for a while.
- Each reply is a data frame from the phone, so it counts in the sniffer's target rate with no user action. The victim only has to be connected.
- Not tested: iPhone, longer screen-off periods (Doze after minutes/hours may change this), distance/obstacles, effect on phone battery.
