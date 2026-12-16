#!/bin/sh
# Host simulations (no board needed): the real duo.c/beeper.c/button.c/ui.c with stubbed ESP-IDF.
#   sim_beep: desk -> sky calibration -> slow turns past 3 devices; prints every beep
#   sim_btn:  bouncy button presses -> mode toggle / menu options
set -e
cd "$(dirname "$0")"
M=../../main
gcc -O1 -w -Istub -I$M -o /tmp/xt_sim_beep sim_beep.c $M/duo.c $M/beeper.c -lm
gcc -O1 -w -Istub2 -I$M -o /tmp/xt_sim_btn sim_btn.c $M/ui.c
echo "== beeper ==";  /tmp/xt_sim_beep | grep -v '^[XND#],' | grep -v 'target WIFI'
echo "== button ==";  /tmp/xt_sim_btn | grep -v '^I,'
