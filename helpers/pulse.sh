#!/bin/sh
# Keep mphone frozen (no /dev/fb0 repaint over DOOM) but briefly wake it every
# interval so restart_mgr's mphone liveness monitor sees it alive and does NOT
# restart it. Never freeze a freshly (re)started mphone until it has been up
# GRACE seconds — freezing mphone mid-boot trips the monitor and reboots the
# phone via restart_mgr.
INTERVAL=${INTERVAL:-30}
US=${US:-150000}   # CONT window in microseconds (short: fewer queued keys replayed to mphone)
GRACE=${GRACE:-20}  # seconds a new mphone pid must be up before freezing
lastpid=""
since=0
while true; do
    mp=$(pidof mphone)
    if [ -n "$mp" ]; then
        now=$(date +%s)
        if [ "$mp" != "$lastpid" ]; then
            lastpid="$mp"
            since="$now"
        fi
        if [ $((now - since)) -ge "$GRACE" ]; then
            kill -CONT $mp 2>/dev/null
            usleep "$US" 2>/dev/null || sleep 1
            kill -STOP $mp 2>/dev/null
        fi
    fi
    sleep "$INTERVAL"
done
