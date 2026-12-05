# Reflector test run 1, 2026-12-05 23:35-23:39 (raw: reflector_20261205_233517_raw.csv, results .csv/.md)
Board: XIAO ..:17:bc (reflector-tune firmware), hotspot OFIARA_TEST on the Nothing Phone 2, ch 1, 30 frames per step after 2 s settle.

**The "bare" step was NOT a bare antenna:** the antenna stayed in the reflector the whole run (it could not be unplugged
safely, see below). So "gain vs bare" in the script output = gain vs the first reflector position, not reflector gain.

| step | median dBm | IQR | frames |
|---|---|---|---|
| first step (reflector on, labelled "bare") | -38.0 | -39..-38 | 30 |
| 30 mm | -38.0 | -38..-37 | 32 |
| 35 mm | -36.0 | -37..-36 | 30 |
| 40 mm | -36.0 | -36..-36 | 30 |
| 45 mm | -36.0 | -36..-36 | 30 |
| 50 mm | -36.0 | -36..-36 | 30 |
| 55 mm | -35.0 | -36..-35 | 31 |
| back (reflector turned 180 deg, at 55 mm) | -44.5 | -46..-43 | 32 |

- Best mark 55 mm (-35.0), but 35-50 mm are within 1 dB (-36): a flat optimum from 35 to 55 mm. 30 mm is ~2 dB worse.
- **Front/back ratio +9.5 dB** (55 mm front vs back).
- Reflector gain vs a bare antenna: **not measured**. The later `--bare-only` run (-50 dBm, 23:49) was only a check that the other
  board's RF output still works, under different conditions. It must NOT be used as a baseline for this run.
- The phone was close (signal -35...-38 dBm). Large-reflector marks above 55 mm were not tested (the run stopped at 55; reflector size not recorded).

Earlier aborted run (reflector_20261205_233130_raw.csv): the board was unplugged at 23:32:13 and came back at 23:33:18. It re-locked on
the hotspot within 1.3 s, but the script did not re-enable frame output after the reboot (script bug, fixed in tools/reflector_test.py), so
no measurement was possible after the replug. In that run, the IMU calibration read garbage (bias -125.56 deg/s from 4 samples): flaky I2C on D4/D5 on that board.

## Analysis (2026-12-06): plateau means from the raw log
The script's medians are whole dB (RSSI is an integer). Means over each steady plateau in the raw log give finer resolution
(all target frames, beacons + probe responses; beacon-only means agree within 0.3 dB):

| antenna mark | mean dBm | ±95 % | frames | vs 55 mm |
|---|---|---|---|---|
| 30 mm | -37.9 | 0.12 | 262 | -2.4 dB |
| 35 mm | -36.4 | 0.15 | 104 | -0.9 dB |
| 40 mm | -36.4 | 0.16 | 164 | -0.8 dB |
| 45 mm | -36.1 | 0.11 | 124 | -0.5 dB |
| 50 mm | -35.9 | 0.12 | 129 | -0.3 dB |
| **55 mm** | **-35.6** | 0.08 | 473 | best |
| back (55 mm, turned 180 deg) | -44.6 | 0.26 | 195 | -9.0 dB |

- Signal rises steadily with distance from the apex: about +0.3 dB per 5 mm from 35 to 55 mm, +1.5 dB from 30 to 35 mm.
- **55 mm is the best measured position, and it is the last mark of the small holder**, so the true peak may be slightly beyond it.
  This matches corner-reflector theory: for a 90 deg corner, maximum gain is near 0.5 lambda from the apex
  (lambda = 124 mm at 2.412 GHz, so ~62 mm), with a broad optimum. 55 mm = 0.44 lambda.
- **Recommendation: mount the antenna permanently at 55 mm.** Mounting tolerance: +-5 mm costs <= 0.3 dB. Avoid <= 30 mm (-2.4 dB).
- Front/back: 9.0 dB. Theory says 20-30 dB for a corner reflector; the lower value is likely reflections in the room and the phone being close.
  Worth re-measuring in the field (phone 10+ m away), because the direction finder depends on it.
