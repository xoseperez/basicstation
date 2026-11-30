#!/bin/bash
# EU868 duty cycle is an airtime budget per band over the last hour, as in
# ETSI EN 300 220. A burst that fits the hour goes out, a band that has spent
# its budget refuses, a frequency outside every band is refused even with
# nodc, and a reconnect to the LNS doesn't hand the gateway a fresh hour.

# Fifteen SF12 frames take most of a minute in the enforce mode
timeout=240
. ../testlib.sh

for mode in enforce nodc-conf nodc-rconf; do
    cleanup
    if [[ $mode == nodc-conf ]]; then nodc=true; else nodc=false; fi
    sed -e "s/NODC/$nodc/" station.conf.in > station.conf
    banner "duty cycle - $mode"
    python test.py $mode
    banner "duty cycle - $mode done"
    collect_gcda _$mode
done
