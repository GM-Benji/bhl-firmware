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
- Reflector gain vs a bare antenna: **not measured yet** (rerun with `tools/reflector --bare-only`, same phone position).
- The phone was close (signal -35...-38 dBm). Large-reflector marks above 55 mm were not tested (the run stopped at 55; reflector size not recorded).

Earlier aborted run (reflector_20261205_233130_raw.csv): the board was unplugged at 23:32:13 and came back at 23:33:18. It re-locked on
the hotspot within 1.3 s, but the script did not re-enable frame output after the reboot (script bug, fixed in tools/reflector_test.py), so
no measurement was possible after the replug. In that run, the IMU calibration read garbage (bias -125.56 deg/s from 4 samples): flaky I2C on D4/D5 on that board.

## Bare antenna baseline (run 2, 2026-12-05 23:49, raw: reflector_20261205_234912_raw.csv)
Same phone and board position as run 1, antenna out of the reflector: **-50.0 dBm** (IQR -51..-50, 36 frames; 2 s medians -48...-51).

| antenna | median | vs bare |
|---|---|---|
| bare | -50.0 | - |
| reflector 30 mm | -38.0 | +12.0 dB |
| reflector 35-50 mm | -36.0 | +14.0 dB |
| reflector 55 mm | -35.0 | +15.0 dB |
| reflector turned 180 deg | -44.5 | +5.5 dB |

Caution: bare was measured in a separate session ~10 min later, after re-seating the U.FL. The back reading is 5.5 dB ABOVE bare,
but a shadowed antenna should read below bare. So part of the +15 dB is likely a session-to-session offset (connector, exact antenna spot, room).
The reflector clearly adds gain, and the position optimum is 35-55 mm. The gain figure needs one-session confirmation:
`tools/reflector --positions 55` (bare -> 55 mm -> back in one run).
