#!/bin/sh
# board_reset.sh -- clear leftovers from a previous run before starting a new one.
#
# Problem it solves: a scene that was OOM-killed or crashed (SIGSEGV) can leave the previous
# process or kernel channel/pool resources behind. The next start then fails with
# "sdk_hal_base_create_comvb failed" even though the configuration is correct.
#
# Escalation order (stop at the first level that works):
#   1. terminate the app process (TERM, then KILL) and wait
#   2. if pool/channel entries remain: unload the media modules and reload ax_pool
#   3. if still dirty: reboot the board
#
# Usage (run on the board, e.g. via board_ai_test/device.py script):
#   sh board_reset.sh [app_name]
#
# Exit: 0 clean, 3 rebooted / reboot required, 2 usage error.
# Safe to run when nothing is left: it returns 0 immediately.

set -u

APP="${1:-flex_vision}"
LOG=/tmp/board_reset.log
: > "$LOG" 2>/dev/null || LOG=/dev/null

say() {
    echo "$*" | tee -a "$LOG"
}

# Kernel pool entries look like: "<id> <isComm> <isCache> ..." (see /proc/ax_proc/pool).
pool_entries() {
    cat /proc/ax_proc/pool 2>/dev/null | grep -cE '^[0-9]+[[:space:]]+[01][[:space:]]'
}

# ------------------------------------------------------------------ 1. app process
PROCS=$(pidof "$APP" 2>/dev/null || true)
if [ -n "$PROCS" ]; then
    say "stop $APP: $PROCS"
    kill -TERM $PROCS 2>/dev/null || true
    sleep 2
    PROCS=$(pidof "$APP" 2>/dev/null || true)
    if [ -n "$PROCS" ]; then
        say "still alive, SIGKILL: $PROCS"
        kill -9 $PROCS 2>/dev/null || true
        sleep 2
    fi
else
    say "no $APP process"
fi

P=$(pool_entries)
say "pool entries after stop: $P"
if [ "$P" -eq 0 ]; then
    say "clean"
    exit 0
fi

# ------------------------------------------------------------------ 2. unload / reload
say "residual kernel resources ($P pool entries): unloading media modules"
# Consumers first; ignore failures (a module may be absent or in use by something else).
for m in ax_venc ax_jenc ax_jdec ax_ivps ax_vpp ax_vgp ax_tdp ax_gdc ax_vdsp_gdc \
         ax_avs ax_audio ax_npu ax_vo ax_pyralite ax_proton ax_vdec; do
    rmmod "$m" 2>/dev/null && say "  rmmod $m"
done
rmmod ax_pool 2>/dev/null && say "  rmmod ax_pool"
sleep 1

if command -v modprobe >/dev/null 2>&1 && modprobe ax_pool 2>/dev/null; then
    say "  modprobe ax_pool"
elif [ -f /soc/ko/ax_pool.ko ] && insmod /soc/ko/ax_pool.ko 2>/dev/null; then
    say "  insmod ax_pool"
else
    say "  WARN: cannot reload ax_pool"
fi
sleep 1

P=$(pool_entries)
say "pool entries after reload: $P"
if [ "$P" -eq 0 ]; then
    say "clean after module reload"
    exit 0
fi

# ------------------------------------------------------------------ 3. reboot
say "resources still held; rebooting"
sync
reboot -f
exit 3
