# T7a: two boards, antennas 12 cm apart: coupling, pairing, IMU (2026-12-05 21:35, raw: t7_x1_coupling.csv, t7_x2_coupling.csv)
XIAO #1 = new board with MPU-6050 (USB MAC ..:17:b8, /dev/ttyACM1), directional antenna. XIAO #2 = older board (..:17:bc, /dev/ttyACM0),
reference antenna + SoftAP SOS_RATOWNICY (BSSID 44:b1:76:xx:xx:xx, max TX power 20.00 dBm), both on ch 6, 60 s, device still.
Pairing = same transmitter MAC + 802.11 seq + frame type within 2 s (tools/pair.py).

- Coupling: XIAO #1 hears XIAO #2's beacons/probe responses at -10 dBm median (min -12, max -8, n = 1031).
  Isolation ~ 20 - (-10) = **30 dB** at 12 cm (r11 predicted 28 dB at 1 lambda). No visible blocking: XIAO #1 received more frames than #2.
- Pairing: **84 %** of XIAO #1's frames were also received by XIAO #2.
- Diff RSSI_x1 - RSSI_x2 per ambient AP (paired, >= 30 frames): typically +1...+3 dB, from -4 to +9 dB depending on the AP
  (the spread is probably the directional pattern; AP positions unknown). Diff IQR 2-6 dB, about the same as the single-board RSSI IQR
  (2-7 dB): pairing removes TX-power changes but not fading, since the two antennas fade independently (as r11 predicted).
- IMU: MPU-6050 at 0x68, WHO_AM_I 0x68, gyro bias -1.99/-2.72/-0.80 deg/s; yaw stayed within +-0.1 deg over 62 s at rest.
- Not done yet: direction test (diff vs heading with a phone target), RF-chain offset at 90 deg (r11 step 5).
