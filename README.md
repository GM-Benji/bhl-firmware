# bhl-project firmware

Firmware for the BHL 2026 hardware hackathon project: a 2.4 GHz rescue scanner (2× Seeed XIAO ESP32S3 Plus + directional
antennas) that finds phones of people buried under rubble. The design, decisions and test results are in the team knowledge base (`bhl-kb`, see `kbctl.py`).

| Folder | What |
|---|---|
| `xiao-test/` | One-board detection test firmware (ESP-IDF 6.1): Wi-Fi sniffer + hotspot lock, probe/random-MAC stats, SoftAP + captive portal + AP-side ping, BLE scan, reflector `meas`. Test procedures and results are in its README; results are in `logs/*_summary.md`. |

## Build (any machine)
1. Install ESP-IDF v6.1.x (VS Code ESP-IDF extension or EIM).
2. `cd xiao-test && idf.py set-target esp32s3 && idf.py build`
3. `idf.py -p /dev/ttyACM0 flash` (Windows: `COMx`)
4. Talk to it: `python tools/term.py -l logs/mytest.csv` (needs pyserial), type `help`.
