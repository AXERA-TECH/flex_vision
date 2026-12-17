#!/bin/bash
# sample_test_run.sh
# Run independently and use ./flex_vision -c one-shot mode to connect to the CMD service

log() {
    if [ -n "$*" ]; then
        echo -e "\n\n\n[sample_test] $*"
    else
        echo -e "\n\n\n"
    fi
}

STATUS_CMD="./flex_vision -c status"
PROC_CMD="cat /proc/ax_proc/vin/attr /proc/ax_proc/vin/statistics /proc/ax_proc/ivps /proc/ax_proc/pool /proc/ax_proc/venc"
INTERVAL=5
SLEEP_CMD="sleep $INTERVAL"

do_status() {
    log ""
    log "========== $(date '+%H:%M:%S') status =========="
    eval "$STATUS_CMD"
    $SLEEP_CMD
    log "========== $(date '+%H:%M:%S') proc =========="
    eval "$PROC_CMD"
    log ""
}

###############################################################################
# Loop count, default 1, can be passed externally
###############################################################################
LOOP=${1:-1}
log "========== loop count = $LOOP =========="

loop=1
while [ $loop -le $LOOP ]; do
log ""
log "############################################## loop $loop / $LOOP ##############################################"

###############################################################################
# Step 1: initial status
###############################################################################
log "========== Step 1: status =========="
eval "$STATUS_CMD"
$SLEEP_CMD
eval "$PROC_CMD"

###############################################################################
# Step 2: Sensor SDR/HDR switch back and forth 2 times (total 4 switches)
###############################################################################
log ""
log "========== Step 2: sensor SDR/HDR switch x2 =========="

for round in 1 2; do
    log "--- switch_hdr 0 2 (HDR) round=$round ---"
    ./flex_vision -c "switch_hdr 0 2"
    do_status

    log "--- switch_hdr 0 1 (SDR) round=$round ---"
    ./flex_vision -c "switch_hdr 0 1"
    do_status
done

###############################################################################
# Step 3: switch each Stream Channel resolution from large to small and back to large
###############################################################################
log ""
log "========== Step 3: resolution switch  =========="

# Resolution sequence: large → small → large
RES_SEQ0="2688x1520 1920x1080 1280x720 640x480 1280x720 1920x1080 2688x1520"
RES_SEQ1="2688x1520 1920x1080 1280x720 640x480 1280x720 1920x1080 2688x1520"
RES_SEQ2="640x480 256x256 720x576"
for res in $RES_SEQ0; do
    w=${res%x*}
    h=${res#*x}
    log "--- switch_res 0 ${w}x${h} ---"
    ./flex_vision -c "switch_res 0 $w $h"
    do_status
done
for res in $RES_SEQ1; do
    w=${res%x*}
    h=${res#*x}
    log "--- switch_res 1 ${w}x${h} ---"
    ./flex_vision -c "switch_res 1 $w $h"
    do_status
done
for res in $RES_SEQ2; do
    w=${res%x*}
    h=${res#*x}
    log "--- switch_res 2 ${w}x${h} ---"
    ./flex_vision -c "switch_res 2 $w $h"
    do_status
done
###############################################################################
# Step 4: VIN rotation 0→90→180→270 once each
###############################################################################
log ""
log "========== Step 4: rotation switch =========="

for rot in 0 90 180 270; do
    log "--- switch_rot $rot ---"
    ./flex_vision -c "switch_rot $rot"
    do_status
done

log ""
log "========== loop $loop / $LOOP done =========="
loop=$((loop + 1))
done

log ""
log "========== All done =========="
