#!/bin/sh
# Start, stop and watch en1_aa.
#
#   en1_aa.sh start     start it (by hand)
#   en1_aa.sh boot      start it with the car. Gives up after three boots that did not go well.
#   en1_aa.sh stop      stop it
#   en1_aa.sh status    running or not, and whether the start with the car is locked
#
# Settings: en1_aa.conf beside this script, for example
#   ARGS="--usb --reconnect --background --ctl /tmp/en1_aa.sock"
#   export EN1_ALSA_DEV=TDM1_O_ENT
#
# After a crash en1_aa is started again, at most 3 times. This script never restarts the head unit.

HERE=$(cd "$(dirname "$0")" && pwd) || exit 1
RUN=${EN1_AA_RUN:-/tmp/en1_aa.run}    # gone after a restart: pid file, log
KEEP=${EN1_AA_KEEP:-$HERE}            # stays: count of bad boots
BIN=${EN1_AA_BIN:-$HERE/en1_aa_hw}
[ -x "$BIN" ] || BIN=$HERE/en1_aa
ARGS="--usb --reconnect --background"
GOOD_AFTER=${EN1_AA_GOOD_AFTER:-30}   # seconds until a boot counts as good
MAX_RESTARTS=3
MAX_BOOTS=3
MAX_LOG=1000000                       # bytes, older half is thrown away
[ -f "$HERE/en1_aa.conf" ] && . "$HERE/en1_aa.conf"

PIDF=$RUN/keeper.pid
AAPID=${EN1_AA_PID:-/tmp/en1_aa.pid}  # en1_aa_menu looks here too
LOG=$RUN/en1_aa.log
BOOTS=$KEEP/en1_aa.boots

# Is the number in file $1 a running program whose command line contains $2?
alive() {
    p=$(cat "$1" 2>/dev/null)
    case "$p" in ''|*[!0-9]*|0|1) return 1 ;; esac
    tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q "$2"
}

boots() {
    n=$(cat "$BOOTS" 2>/dev/null)
    case "$n" in ''|*[!0-9]*) n=0 ;; esac
    echo "$n"
}

keep() {
    trap 'touch "$RUN/stop"; kill "$child" 2>/dev/null' TERM INT
    echo $$ > "$PIDF"
    restarts=0
    stopping=0
    while :; do
        # shellcheck disable=SC2086
        "$BIN" $ARGS >> "$LOG" 2>&1 &
        child=$!
        echo "$child" > "$AAPID"
        seconds=0 # of this run: short runs that crash do not add up to a good one
        while kill -0 "$child" 2>/dev/null; do
            sleep 1
            seconds=$((seconds + 1))
            if [ -e "$RUN/stop" ]; then
                stopping=$((stopping + 1))
                [ "$stopping" -ge 6 ] && kill -9 "$child" 2>/dev/null
            fi
            [ "$seconds" -eq "$GOOD_AFTER" ] && kill -0 "$child" 2>/dev/null && rm -f "$BOOTS"
            if [ $((seconds % 60)) -eq 0 ] && [ "$(wc -c < "$LOG")" -gt "$MAX_LOG" ]; then
                tail -c $((MAX_LOG / 2)) "$LOG" > "$LOG.new" && cat "$LOG.new" > "$LOG"
                rm -f "$LOG.new"
            fi
        done
        wait "$child"
        rc=$?
        [ -e "$RUN/stop" ] && break
        # Below 128 it ended on its own (no phone, wrong option). Only a crash is worth a new start.
        if [ "$rc" -lt 128 ]; then rm -f "$BOOTS"; echo "[en1_aa.sh] ended ($rc)" >> "$LOG"; break; fi
        restarts=$((restarts + 1))
        if [ "$restarts" -gt "$MAX_RESTARTS" ]; then
            echo "[en1_aa.sh] crashed ($rc) again, giving up until the next start" >> "$LOG"
            break
        fi
        echo "[en1_aa.sh] crashed ($rc), start $restarts of $MAX_RESTARTS" >> "$LOG"
        sleep $((restarts * 2))
        [ -e "$RUN/stop" ] && break
    done
    rm -f "$PIDF" "$AAPID"
}

start() {
    [ -x "$BIN" ] || { echo "no en1_aa beside this script, or it is not marked as a program (chmod +x)"; return 1; }
    mkdir -p "$RUN" && chmod 700 "$RUN" || return 1
    if alive "$PIDF" en1_aa.sh; then echo "already running"; return 0; fi
    rm -f "$RUN/stop"
    : > "$LOG"
    # Through sh, as a copy from a PC often is not marked as a program.
    own=$(command -v setsid)
    $own sh "$HERE/en1_aa.sh" keep < /dev/null > /dev/null 2>&1 &
    echo "started"
}

case "$1" in
    start)
        rm -f "$BOOTS"
        start ;;
    boot)
        n=$(boots)
        if [ "$n" -ge "$MAX_BOOTS" ]; then echo "locked: the last $n starts with the car did not go well"; exit 1; fi
        # Written before the start. Whoever survives GOOD_AFTER seconds removes it.
        if ! echo $((n + 1)) > "$BOOTS"; then echo "cannot write $BOOTS, no start without that guard"; exit 1; fi
        sync
        start ;;
    keep)
        keep ;;
    stop)
        if alive "$PIDF" en1_aa.sh; then
            touch "$RUN/stop"
            # Only the watcher is told. It knows its own child, a number in a file can be out of date.
            kill "$(cat "$PIDF")" 2>/dev/null
            i=0
            while alive "$PIDF" en1_aa.sh && [ $i -lt 12 ]; do sleep 1; i=$((i + 1)); done
        fi
        rm -f "$BOOTS"
        echo "stopped" ;;
    status)
        if alive "$PIDF" en1_aa.sh; then echo "running"; else echo "not running"; fi
        [ "$(boots)" -ge "$MAX_BOOTS" ] && echo "start with the car is locked, use: en1_aa.sh start"
        exit 0 ;;
    *)
        echo "usage: en1_aa.sh start | boot | stop | status"
        exit 2 ;;
esac
