# T5 automated run, 2026-12-05 ~19:15 (raw: t5_auto.csv)
Hotspot OFIARA_TEST (BSSID f2:4b:cb:xx:xx:xx) on ch 1, found by `find` on its real channel. BLE phone OFIARA1
(addr 5d:af:c7:xx:xx:xx, nRF Connect "low latency"). Both next to the antenna. ~22 s per phase, active BLE scan.

| phase | s | all Wi-Fi/s | hotspot/s | hotspot RSSI | missed beacons/s | OFIARA1 adv/s | s with 0 OFIARA1 | OFIARA1 RSSI | all BLE/s |
|---|---|---|---|---|---|---|---|---|---|
| Wi-Fi only | 28 | 193 | 13.5 | -25.6 | 0.2 | – | – | – | – |
| BLE only, 100 % (60/60) | 22 | – | – | – | – | 2.55 | 0 | -39.6 | 411 |
| both, BLE 100 % (60/60) | 22 | 2 | **0.0** | – | – | 2.50 | 0 | -40.8 | 412 |
| both, BLE 50 % (100/50) | 22 | 74 | 6.5 | -27.7 | 0.9 | 1.41 | 8 | -48.4 | 219 |
| both, BLE 10 % (300/30) | 22 | 158 | 12.3 | -24.4 | 0.9 | 0.18 | 18 | -43.2 | 43 |
| both, BLE 3 % (1000/30) | 22 | 185 | 14.3 | -24.3 | 0.4 | 0.05 | 21 | -53.0 | 13 |
| Wi-Fi only again | 21 | 192 | 12.0 | -15.8 | 0.1 | – | – | – | – |

- Wi-Fi: BLE at <=10 % duty costs the hotspot target nothing (12.3-14.3/s vs 12.0-13.5/s alone). 50 % halves it, and 100 % makes it disappear.
- BLE: even with "low latency" set, the phone is heard only ~2.5 times/s with the scanner listening 100 % of the time (counts include scan
  responses). So the phone does not advertise at 10/s. Received rate ~ 2.5/s x duty: 50 % -> 1.4/s, 10 % -> 0.18/s, 3 % -> 0.05/s.
- Conclusion: on one board you can't have both. At the 10 % duty Wi-Fi tolerates, the BLE phone is heard once every ~5 s
  (presence only, no direction finding). BLE is useful only as a separate "BLE search" mode (Wi-Fi paused) or on the other board.
