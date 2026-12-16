# xiao-test: one-board detection tests (bhl-project)

ESP-IDF v6.1.1 firmware for one **XIAO ESP32S3 Plus with the FPC antenna on U.FL**. It covers tests T1–T6 from KB note
`research/2026-12-05-one-of-the-esps-is-beeing-used-by-th-r12.md`. All modes are switched from the serial console, so the board doesn't need reflashing.

## Build / flash
- VS Code + ESP-IDF extension: open this folder, then run *Build, Flash and Monitor* (port `/dev/ttyACM0`, target esp32s3; settings in `.vscode/`).
- Shell: `source ~/.espressif/tools/activate_idf_v6.1.1.sh && idf.py -p /dev/ttyACM0 flash monitor`

## Talking to it
- `idf.py monitor` works. Type commands and press Enter (`help` lists them).
- To log to CSV: `~/.espressif/tools/python/v6.1.1/venv/bin/python tools/term.py -l logs/<test>.csv`
  (interactive). Scripted example: `... tools/term.py -l logs/t5.csv -c sniff -c "ble on" -t 60`.
  Opening the port resets the board, and `term.py` waits for boot before it sends anything.
- Boot state: `sniff` mode on ch 6, auto-lock on the SSID `OFIARA_TEST`, BLE off, verbose 1.
- The LED (GPIO21) toggles on every target frame or advert, so you can see the lock without a laptop.

## Output lines (first field = type)
| Type | Fields |
|---|---|
| `S` (every 1 s) | ms, mode, ch, wifi_fps, mgmt, data, tgt_fps, tgt_med, tgt_p25, tgt_p75, tgt_seq_gaps, tgt_dups, ble_aps, ble_tgt_aps, ble_tgt_med, http_hits, http_pings, qdrops, heap |
| `F` | ms, frame type (BCN/PRQ/PRS/DATA/QOS/...), addr2, seq, rssi, ch (listening), ssid, ds_ch (channel the AP announces), len. Target frames at v1, all at v2 |
| `P` (probe mode) | ms, addr2, random(1 = locally administered), rssi, ch, seq, probed ssid |
| `U` (probe, every 10 s) | ms, window_ms, unique MACs, random, global, probes, table size, overflow |
| `B` | ms, BLE addr, addr type, rssi, name. Target adverts at v1, all at v2 |
| `BT` (`bletop`) | addr, addr type, max_rssi, last_rssi, count, seconds since last seen, name |
| `M` | ms, label, n, median, p25, p75, min, max, elapsed_ms |
| `I` / `E` / `#` | info / error / CSV header |

## Test procedures
- **T1/T2 hotspot target.** Turn on the demo phone hotspot `OFIARA_TEST`, then run `find`: the board hops ch 1–13, locks the BSSID and moves to the
  channel the beacon *announces*. A strong hotspot is also heard on neighbouring channels, at only ~3 frames/s.
  If you see `WARNING ... only leakage heard`, run `find` again.
  Read `tgt_fps`, the median and IQR from `S`. Then run `meas 1m 30`, `meas 3m 30` and `meas 5m 30` at those distances.
  `tgt_seq_gaps` counts frames the board missed (the phone sent them but we didn't receive them).
- **T3 random MACs.** Run `probe`, then optionally `rssimin -50` and hold the team phone next to the board. Turn its screen off and on and watch the `P` lines (the probed
  SSIDs help identify the phone). `macs` dumps every address with count, first/last seen and lifetime.
  Add stable MACs (team hotspots, laptops) with `ignore add <mac>`. The list is saved in flash.
- **T4 SOS network.** Run `ap` (SSID `SOS_RATOWNICY`, open, captive portal at 192.168.4.1). Join from the phone. Turn off Private/random
  MAC for this SSID first, otherwise an `I` line warns about a RANDOM MAC. The station is locked automatically as the target.
  Compare `tgt_fps` with the portal page open (polling every 200 ms, `http_pings` ~5/s) and with polling OFF (button on the page) or the screen off.
  Test Android and iOS.
  **`ping 200`** (ap mode) makes the board ping the target station every 200 ms. The IP comes from the board's DHCP, automatically on join.
  A screen-off phone then keeps answering (2026-12-05: ~42-47 frames/s vs 0 with silences of 20+ s without ping). `ping off` stops it.
  The S line has 3 extra columns: ping_ok, ping_timeout, ping_rtt_ms.
- **T5 BLE + coexistence.** Android phone, nRF Connect → Advertiser: **Legacy** advertising (not extended), 1M PHY, add a
  *Complete Local Name* record. The name is the phone's Bluetooth name (system settings), e.g. `OFIARA1`. Start it.
  On the board: `off`, `ble on`, hold the phone next to the board, `bletop`. The phone should be at the top with its name.
  If its name isn't there, the advert carries no name (fix that in nRF Connect). Then `blename <part of that name>` (case-insensitive) and
  `B` lines + `ble_tgt_aps` appear. After that: `sniff` (both together) and tune `blescan <itvl_ms> <win_ms>`.
  Compare `wifi_fps`/`tgt_fps`, `ble_aps` and `ble_tgt_aps`.
  The scan is **active** by default (names usually arrive only in scan responses). The board remembers the name per address, so all adverts
  from that address count as the target. `bleactive off` = passive.
- **T6 reflector.** Lock the hotspot target, then run `meas front 30`, `meas back 30` and `meas none 30`, plus one `meas pos35 30`-style label per 5 mm FPC step.

## Results measured on 2026-12-05 (bench, ch 6, XIAO + FPC, hackathon hall)
- Sniffer alone: 280–345 frames/s, no queue drops.
- Continuous BLE scan + sniffer: Wi-Fi collapses to **3–9 frames/s**, no resets (`logs/coex_duty.csv`).
  BLE 50 % duty (100/50 ms): Wi-Fi 115–180/s, BLE 160–225 adverts/s. BLE 10 % (300/30): Wi-Fi 215–285/s, BLE 25–45/s.
  BLE 3 % (1000/30): Wi-Fi 250–380/s, BLE 10–16/s.
- Probe mode: 22 unique probing MACs in the first 10 s window, 17 of them randomized, 9 in the next window.
- Hotspot lock on a bystander phone hotspot (~-46 dBm at a few m): only ~7 of 10 beacons/s at first. That was the old `find` bug (it locked onto a neighbouring channel). On the real channel: 12-20 target frames/s, ~0 missed.
- SoftAP `SOS_RATOWNICY` + sniffer runs (200–320 frames/s). No phone joined yet (not verified).

## Reflector gain test (branch `reflector-tune`)
This branch boots straight into the gain test (`CONFIG_XT_BOOT_TUNE=y` in sdkconfig.defaults): it hops channels until it sees the hotspot
`OFIARA_TEST`, locks onto it, and every 0.5 s prints
`G,ms,n_frames,median_dbm,p25,p75,gain_db,base_dbm,chX` (median of the last 2 s; gain = median - baseline).
The same lines go out on the **hardware UART: D6 (GPIO43) = TX, 115200 8N1** (connect adapter RX to D6, GND to GND).
- **Guided test (recommended): `tools/reflector`** walks you through hotspot lock, baseline, every mark and front/back,
  and measures only after you press Enter (30 frames per step). Results go to `logs/reflector_<time>.md/.csv`.
- Live view: `python3 tools/tune.py` (USB) or `python3 tools/tune.py -p /dev/ttyUSB0` (USB-UART adapter).
  Type `base` (antenna in the reference position, e.g. without reflector), then move the antenna and type `mark 35mm` etc.
  `table` lists the marks, best first. They're also saved in `logs/tune_marks.csv`.
- Procedure (pdr.md §4): hotspot fixed 3-5 m away, line of sight, nobody walking in between. `base` with no reflector, then reflector on:
  move the FPC holder in 5 mm steps (30-75 mm large / 30-55 mm small reflector). Wait ~3 s after each move (2 s window), then `mark`.
  Slide the holder; don't unplug the U.FL (few dozen cycles).
- Board commands (USB console): `tune on [window_ms]`, `tune off`, `tune base [dBm|clear]`, `ssid <name>`, `find`.
- To get the normal test firmware back: remove the last line of sdkconfig.defaults, delete `sdkconfig`, rebuild.

## Two boards + IMU (added on this branch)
- MPU-6050 on D4/D5 is auto-detected (boards without it skip it): `Y` lines (yaw/pitch/roll, 10 Hz), and yaw is appended to `F` and `M` lines.
  `imu zero|cal|on|off`.
- `tools/pair.py x1.csv x2.csv` pairs frames of two boards by MAC + seq and prints diff = RSSI_x1 - RSSI_x2 (and diff by yaw with `--mac`).
- First result (antennas 12 cm apart): ~30 dB isolation, 84 % of frames paired (`logs/t7_coupling_summary.md`).

## Two-board scanner: master + slave (branches `master`, `slave`)
Same firmware, role set at build time (`CONFIG_XT_ROLE_MASTER` / `CONFIG_XT_ROLE_SLAVE` in `sdkconfig.defaults`).
The `slave` branch is `master` plus one commit that flips the role. To change shared code: commit on `master`, then
`git checkout slave && git merge master` (no rebase, so no force-push is needed).

| Board | Hardware | Does |
|---|---|---|
| master | corner reflector antenna (55 mm), MPU-6050 + OLED on D4/D5 | finds OFIARA_TEST, tells the slave channel + target, pairs frames, diff by yaw, OLED arrow |
| slave | omni antenna, nothing else | follows the master's channel/target, sends every target frame (type, seq, RSSI) over UART |

Wiring: **master D6 -> slave D7, master D7 <- slave D6, GND - GND** (460800 8N1, checksummed lines).
On two USB cables to the same laptop the GND is already common, but connect it anyway for battery use.

```bash
cd ~/bhl/firmware
./flash -b master -p 17:b8      # board with reflector + IMU + OLED (MAC suffix of yours)
./flash -b slave  -p 17:bc      # omni board
cd xiao-test && tools/duo       # both on USB: status line per board per second, verdict every 10 s
```
Monitor commands: `m <cmd>` master, `s <cmd>` slave, `b <cmd>` both. Useful: `m duo clear` (reset direction),
`m imu zero`, `m duo offset <dB>` (subtract a fixed master-slave difference), `m duo mirror` (arrow on the wrong side),
`m oled ssd1306` (picture shifted/garbled), `m duo v 0` (fewer lines). `tools/duo -d` shows every paired frame.

**Modes** (button SW2 on master D3 toggles, debounced; or `m duo mode ble|normal`):
- normal: Wi-Fi on all channels (master hops every 150 ms, slave follows; the OFIARA_TEST channel every other slot) + BLE 10 % duty
- BLE only: Wi-Fi off, BLE 100 % on both boards. The OLED is inverted (white background) in this mode.

Every Wi-Fi transmitter and BLE device heard by both boards goes into the master's table (64 entries), and each one gets
its own direction from diff vs IMU yaw. `m duo dev` prints the table (N lines). `m duo scan off` = stay on the hotspot channel.

**OLED (master)**, radar on the right, up = where the device points now:
- left: mode (WIFI+BLE / BLE ONLY), target name, big diff (dB), `M`/`S` = target RSSI on master/slave, `W`/`B` = device counts
- radar: outline = target signal vs direction (bigger = stronger there), line + square = target's best direction,
  dots = Wi-Fi devices, `+` = BLE devices, placed at their best direction, nearer the centre = stronger signal
- top-right inverted `B` (normal mode) = a BLE device was heard in the last 10 s: press the button for BLE-only mode
- bottom right = heading (deg, relative to power-on), `NO LINK!` = no data from the slave
- target: the OFIARA_TEST hotspot (normal) or a BLE device named like `blename` (default OFIARA), else the device
  with the highest diff = what the antenna points at (switches only for a 2 dB better one), else the strongest

**Button menu** (hold the button 2 s; short press outside the menu = normal <-> BLE-only):
- the menu counts clicks; 1 s after the last click: **1 click** = sound LOUD <-> QUIET (saved), **2 clicks** = sky
  calibration, **3 clicks** = ignore own devices (learn); hold again = close, 10 s idle = close

**Sky calibration** (menu 2 clicks, or `m duo cal`): point the antenna at the sky and keep it there until the
screen says `CAL OK` (8-20 s; it hops only on busy channels and needs 40 samples). With nothing in the beam, the
median master-slave difference of all devices becomes the reference (diff 0 on the screen), saved in flash.
**Beep threshold**: the buzzer starts when the diff on the screen is +3 (`thr` 2.5 dB, so a rounded "+3" beeps),
same for Wi-Fi and BLE; the calibration does not change it. `m duo thr 4` / `m duo wifimul 1.5` to tune (saved).

**Filtering out our own devices** (master):
- routers/APs (anything that sends beacons, probe responses or from-DS data) are hidden from the radar, the counts and
  the target choice; the OFIARA_TEST hotspot stays. `m duo aps show` / `m duo aps hide` (default hide)
- ignore list (saved in flash, max 128): **menu, 3 clicks** (or `m duo learn`) and every device heard in the last
  30 s goes on it, except the OFIARA targets; the OLED shows `IGNORED n`. Do it at the start, away from the search
  area, with the team's phones/laptops on. `m ignore list`, `m ignore add|del <mac>`, `m ignore clear`
- `m duo dev` lists devices; kind `ap` = router
- limit: phones and laptops change random MACs (BLE every ~15 min, Wi-Fi probes often), so they can come back: learn again

**LED bar + buzzer** (master only; LED bar 8x WS2812 on D9/GPIO8, active buzzer HW-041 on D0/GPIO1, both on +5V):
- LEDs = target RSSI on the master (reflector) board, -90 dBm = 1 LED .. -40 dBm = 8 LEDs; not heard for 3 s = off
- buzzer = the target's diff (shown big on the OLED, used while it is < 6 s old): silent below the threshold, 1 beep/s at the threshold, up to
  ~8/s at threshold + 10 dB, off again below threshold - 1.5 dB; 0.5 s quiet after the target changes
- volume: loud = pin on; quiet = PWM at 30 % duty (`m fx quiet 20` changes the %, `m fx pwm 4000` the frequency;
  an active buzzer has no volume input, so how quiet it gets depends on the module). `m fx loud` / `m fx quiet`
- `m fx log 1` prints `F,ms,target,diff,thr,period_ms` at every beep (to check a beep against the screen)
- host simulations (no board): `tools/sim/run.sh`
- colour along the bar green -> red (normal) or blue -> magenta (BLE-only); the count of lit LEDs is the reading
- `m fx` state, `m fx mute`, `m fx bri 1-255` (default 24), `m fx range -85 -45`, `m fx buz low` (if the buzzer
  sounds when it should be quiet, not saved), `m fx test` (runs the bar up/down with beeps)
