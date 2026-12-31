#!/bin/sh
# Put the GNSS module and the PS uart on the same line speed, and say which one
# that turned out to be.
#
# The image runs gpsd with "-p -n -f 8N1 -s 9600 ... /dev/ttyPS1" (see
# alpine/etc/conf.d/gpsd in the parent image repository). "-p" means gpsd never
# reconfigures the receiver, so -s only sets the local uart, and the module's own
# speed is whatever it booted into. That is fine while the two agree and total
# while they do not: a receiver at 9600 behind a uart opened at 115200 delivers
# nothing that parses, and the GPS page just goes blank.
#
# Raising the module's speed is what TODO T37 asks for, because its default NMEA
# set does not fit 9600: the bench measured 10190 bytes in the ~11 s after
# power-on, ~926 B/s against a 960 B/s port, and the same fault is characterized
# independently for this silicon ("the unit ships at 9600, where its default NMEA
# load saturates the line: responses lag by ~6 s or are lost").
#
# So the change has to be made in the order that keeps the link working at every
# step, and this script is that order:
#
#   1. find the speed the module actually answers at, by listening at each
#      candidate and counting sentences whose checksum is right;
#   2. change the module first ($PCAS01 <enum>, then flip the local uart, which
#      is the order gpsd's own CASIC driver uses: "set_serial() flips gpsd's own
#      speed right after sending, so only one can go per call");
#   3. verify by listening at the new speed, and roll back if it does not answer;
#   4. write the speed that was last *heard* to a file the gpsd start script
#      sources, so the daemon's -s always follows the receiver.
#
# Step 4 is the part that makes the whole change safe: nothing here assumes a
# speed, and if the module cannot be raised or does not answer at all, the file
# says 9600 and the receiver behaves exactly as it does today.
#
# Two facts from the same silicon drive the design:
# - the setting is volatile until saved, so a power cycle puts the module back at
#   its stored speed. That is why this runs at every boot instead of once, and
#   why a saved image must not hard-code a rate it has not just heard.
# - a configuration readback is not evidence of the live line: "after a reload,
#   the CFG-PRT readback reports the restored (stored) baud while the UART keeps
#   running at the pre-reload speed ... Speed rediscovery must trust the speed the
#   receiver answers at, not the readback". Listening is the only proof here,
#   which is also why the checksum has to be right: a sentence with a wrong
#   checksum is framing noise, not a reply.
#
# $PCAS01 <CMD> is a baud rate enum, not a bps value (CASIC Multimode Satellite
# Navigation Receiver Protocol specification V4.2.0.3 section 2.3.1, as gpsd's
# include/driver_casic.h says out loud). $PCAS01 carries no framing, so it is
# only correct while the port is 8N1, which is what the image configures.
#
# Usage:
#   gps-link-config.sh [--port DEV] [--wanted BAUD] [--out FILE] [--scan "R ..."]
#                      [--window SECS] [--identity] [--mask FIELDS] [--force]
#                      [--pidfile FILE] [-n]
#
# -n / --dry-run does everything except write --out.
# Exit codes:
#   0 the speed in --out is the speed the module answered at
#   2 no such port, or gpsd is holding it (use --force only if it is stopped)
#   3 no speed produced a checksummed sentence: --out still names the fallback
#   4 the change was refused or did not verify; --out names what still works
#   5 a change was sent and nothing answers anywhere: --out names the fallback,
#     and somebody has to look at the box

GPS_PORT_DEFAULT=/dev/ttyPS1
GPS_OUT_DEFAULT=/etc/conf.d/gpsd-rate

# the speeds this family can be put into, in the order worth trying: the shipping
# rate, the rate T37 wants, then the ones between
GPS_SCAN_DEFAULT="9600 115200 57600 38400 19200 4800"

GPS_FALLBACK_DEFAULT=9600
GPS_WINDOW_DEFAULT=2
# How many checksummed sentences it takes to call a speed answered. One is not
# enough: bytes framed at the wrong speed still produce the occasional
# well-formed sentence, and on 2026-12-31 exactly one such accident was enough
# for this program to report a speed change the receiver had refused.
GPS_MIN_VALID_DEFAULT=3
GPS_FLUSH_DEFAULT=1
GPS_RATE_FILE=/tmp/gps-link-rate.$$

# $PCAS01 <CMD> is a baud rate enum, not a bps value (CASIC spec V4.2.0.3
# section 2.3.1, as gpsd's include/driver_casic.h says out loud)
pcas01_cmd() {
    case $1 in
        4800)   echo 0 ;;
        9600)   echo 1 ;;
        19200)  echo 2 ;;
        38400)  echo 3 ;;
        57600)  echo 4 ;;
        115200) echo 5 ;;
        *)      echo "" ;;
    esac
}

log() {
    printf 'gps-link: %s\n' "$*"
}

die() {
    # the status first, so it stays out of the sentence: "gps-link: silent link"
    # with the exit code that names it, not "gps-link: 3 silent link"
    local code=$1
    shift
    log "$*"
    exit "$code"
}

# XOR of the characters between '$' and '*', printed as two hex digits. The body
# is fed through od so the loop is arithmetic rather than one fork per character:
# a whole window of sentences has to be checked on a 400 MHz Cortex-A9.
nmea_cksum() {
    local b cksum
    cksum=0
    for b in $(od -An -tu1 2>/dev/null | tr -s ' \t\n' ' '); do
        cksum=$((cksum ^ b))
    done
    printf '%02X' "$cksum"
}

send_nmea() {
    local body=$1 cksum
    cksum=$(printf '%s' "$body" | nmea_cksum)
    printf '$%s*%s\r\n' "$body" "$cksum" >&9
    log "sent: \$$body*$cksum"
}

# Open the port once and keep it open for the whole run: opening and closing it
# between probes would drop the tail of a sentence, and the modem-bit change is
# itself a reset for some modules.
#
# VMIN=0/VTIME=2 tenths: a read returns as soon as any byte is there, and gives
# up after 200 ms when the line is idle. The read timeout is what sets the
# resolution of a measurement window, because a read that finds nothing waits
# the whole timeout -- on the receiver at 9600 the driver waits even longer than
# that -- so it has to stay short compared with --window.
open_port() {
    stty -F "$GPS_PORT" "$line_rate" raw -echo -crtscts cs8 -parenb -cstopb \
        min 0 time 2 2>/dev/null || return 1
    exec 9<>"$GPS_PORT" || return 1
}

close_port() {
    exec 9<&- 9>&- 2>/dev/null
}

line_rate=9600

# A millisecond clock for the measurement windows. /proc/uptime has hundredths
# and is there on the target and on the host; date +%s only has whole seconds,
# which makes a 2 s window read as 1 s or 3 s and turns the byte rate -- the
# number this whole exercise is judged by -- into a coin toss.
ms_now() {
    local line t whole frac high low
    if read line < /proc/uptime; then
        t=${line%% *}
        whole=${t%%.*}
        frac=${t#*.}
        [ "$frac" != "$t" ] || frac=0
        # /proc/uptime reads "12345.67". The fraction is taken one digit at a
        # time because a leading zero ("07") is an octal trap, and a base prefix
        # (10#07) is not understood by every shell this runs under.
        high=${frac%?}
        low=${frac#?}
        [ -n "$high" ] || high=0
        case $high in *[!0-9]*) high=0 ;; esac
        case $low in *[!0-9]*) low=0 ;; esac
        printf '%s' "$(( whole * 1000 + high * 100 + low * 10 ))"
        return
    fi
    printf '%s000' "$(date +%s)"
}

set_line_rate() {
    line_rate=$1
    stty -F "$GPS_PORT" "$line_rate" raw -echo -crtscts cs8 -parenb -cstopb \
        min 0 time 2 2>/dev/null
}

# Listen for one window at the current speed and classify what arrived.
# Sets probe_valid, probe_bad, probe_bytes.
probe() {
    local window=$1 flush=$2 f line body id claimed cksum tried i start_ms now_ms elapsed_ms flush_until
    [ -n "$flush" ] || flush=$GPS_FLUSH_DEFAULT
    probe_valid=0
    probe_bad=0
    probe_bytes=0
    probe_elapsed_ms=1000
    f=$GPS_RATE_FILE.in

    : > "$f"
    # Empty the pipe before measuring anything. A sender nobody read from leaves
    # seconds of its output in the uart buffer; those bytes were framed under the
    # previous settings, and counting them lets the old speed appear to answer at
    # the new one and inflates a byte rate that is meant to be a load measurement.
    flush_until=$(( $(ms_now) + flush * 1000 ))
    while [ $(ms_now) -lt $flush_until ]; do
        dd bs=512 count=1 <&9 >/dev/null 2>&1
    done
    start_ms=$(ms_now)
    tried=0
    # The loop is bounded by wall clock, not by read count: at 115200 a read
    # returns as fast as the bytes arrive, so a fixed read count would measure a
    # shorter window at the high speed than at the low one and make the byte
    # rate, the number T37 is judged by, mean different things at each speed.
    # The clock is read every few reads rather than every one: on a Cortex-A9 a
    # fork per read at 115200 costs more than the read it is timing.
    while :; do
        # one read per dd: count>1 would keep the process inside the uart until
        # that many bytes had arrived, and at 960 B/s a 4096 byte request is a
        # four second block that the window boundary would only notice after it
        # had already been missed
        dd bs=512 count=1 <&9 >> "$f" 2>/dev/null
        tried=$((tried + 1))
        if [ "$tried" -ge 400 ]; then
            break
        fi
        # Timed on every read, not every few: a read that finds nothing costs the
        # whole read timeout, so skipping clock checks skips window boundaries.
        # On 2026-12-31 on the receiver a check every four reads let a 2 s window
        # run 4.2 s and 38400 run 1.7 s, and the byte rate -- the number T37 is
        # judged by -- was then measured over whatever the reads happened to take.
        # ms_now() is a builtin read of /proc/uptime, so checking it every time is
        # cheaper than the read it follows.
        if [ $(( $(ms_now) - start_ms )) -ge $(( window * 1000 )) ]; then
            break
        fi
    done
    now_ms=$(ms_now)
    elapsed_ms=$((now_ms - start_ms))
    [ "$elapsed_ms" -gt 0 ] || elapsed_ms=1
    probe_elapsed_ms=$elapsed_ms
    probe_bytes=$(wc -c < "$f" | tr -d ' ')

    # CR-LF separated, so a spliced line simply fails the shape test rather than
    # joining two sentences into one that looks right.
    tr '\r' '\n' < "$f" > "$f.lines"
    while IFS= read -r line; do
        case $line in
            \$*) ;;
            *) continue ;;
        esac
        line=${line%$'\r'}
        body=${line#\$}
        claimed=${body##*\*}
        if [ "$claimed" = "$body" ]; then
            continue
        fi
        body=${body%%\**}
        id=${body%%,*}
        # a sentence id is a two-letter talker and a three-letter name; framing
        # noise at the wrong speed rarely spells one
        case $id in
            [A-Z][A-Z][A-Z][A-Z][A-Z]) ;;
            *) continue ;;
        esac
        i=$(printf '%s' "$body" | nmea_cksum)
        if [ "$i" = "$(echo "$claimed" | tr 'a-f' 'A-F')" ]; then
            probe_valid=$((probe_valid + 1))
        else
            probe_bad=$((probe_bad + 1))
        fi
    done < "$f.lines"
    rm -f "$f" "$f.lines"
}

# The number the operator compares against /status gps_rx_rate=, which is the
# same measurement taken from the kernel's counter for the uart.
report_load() {
    local rate=$1
    local bps=$((probe_bytes * 1000 / probe_elapsed_ms))
    local budget=$((rate / 10))
    local pct=0
    [ "$budget" -gt 0 ] && pct=$((bps * 100 / budget))
    log "probe $rate: bytes=$probe_bytes valid=$probe_valid bad_cksum=$probe_bad rate=${bps}B/s of ${budget}B/s (${pct}%) in ${probe_elapsed_ms}ms"
}

write_rate_file() {
    local rate=$1 reason=$2 tmp
    if [ -n "$DRY_RUN" ]; then
        log "would write $GPS_OUT: GPSD_BAUD=$rate ($reason)"
        return
    fi
    mkdir -p "$(dirname "$GPS_OUT")" 2>/dev/null
    tmp="$GPS_OUT.tmp.$$"
    {
        printf '# written by gps-link-config.sh at boot; the rate below is the\n'
        printf '# speed the receiver answered NMEA at, not a configured guess.\n'
        printf '# reason: %s\n' "$reason"
        printf 'GPSD_BAUD=%s\n' "$rate"
    } > "$tmp" 2>/dev/null || {
        log "could not write $GPS_OUT"
        return 1
    }
    mv -f "$tmp" "$GPS_OUT"
    log "wrote $GPS_OUT: GPSD_BAUD=$rate ($reason)"
}

# Scan every candidate and return the one with the most checksummed sentences.
# Returns 1 when nothing answered.
discover() {
    local best_rate=0 best_valid=0 rate
    found_rate=""
    for rate in $GPS_SCAN; do
        set_line_rate "$rate"
        probe "$window_secs" "$flush_secs"
        report_load "$rate"
        if [ "$probe_valid" -gt "$best_valid" ]; then
            best_valid=$probe_valid
            best_rate=$rate
        fi
    done
    if [ "$best_valid" -le 0 ]; then
        return 1
    fi
    found_rate=$best_rate
    return 0
}

identity() {
    local q f seen
    f=$GPS_RATE_FILE.id
    : > "$f"
    for q in 0 1 2; do
        send_nmea "PCAS06,$q"
        dd bs=512 count=8 <&9 >> "$f" 2>/dev/null
    done
    seen=$(tr '\r' '\n' < "$f" | grep GPTXT | head -4)
    if [ -n "$seen" ]; then
        while IFS= read -r line; do
            log "identity: $line"
        done <<EOF
$seen
EOF
    else
        log "identity: no \$GPTXT reply at $line_rate"
    fi
    rm -f "$f"
}

GPS_PORT=$GPS_PORT_DEFAULT
GPS_OUT=$GPS_OUT_DEFAULT
GPS_SCAN=$GPS_SCAN_DEFAULT
GPS_WANTED=
GPS_MASK=
GPS_FALLBACK=$GPS_FALLBACK_DEFAULT
window_secs=$GPS_WINDOW_DEFAULT
flush_secs=$GPS_FLUSH_DEFAULT
min_valid=$GPS_MIN_VALID_DEFAULT
DRY_RUN=
FORCE=
GPSD_PID=/var/run/gpsd.pid
SHOW_IDENTITY=

while [ $# -gt 0 ]; do
    case $1 in
        --port)   GPS_PORT=$2; shift 2 ;;
        --out)    GPS_OUT=$2; shift 2 ;;
        --wanted) GPS_WANTED=$2; shift 2 ;;
        --mask)   GPS_MASK=$2; shift 2 ;;
        --scan)   GPS_SCAN=$2; shift 2 ;;
        --window) window_secs=$2; shift 2 ;;
        --flush) flush_secs=$2; shift 2 ;;
        --min-valid) min_valid=$2; shift 2 ;;
        --identity) SHOW_IDENTITY=1; shift ;;
        --force)  FORCE=1; shift ;;
        --pidfile) GPSD_PID=$2; shift 2 ;;
        -n|--dry-run) DRY_RUN=1; shift ;;
        -h|--help) awk '/^$/{exit} {print}' "$0"; exit 0 ;;
        *) die 2 "unknown argument: $1" ;;
    esac
done

if [ -n "$GPS_WANTED" ]; then
    wanted_cmd=$(pcas01_cmd "$GPS_WANTED")
    [ -n "$wanted_cmd" ] || die 2 "$GPS_WANTED is not a speed this receiver can be put into"
fi

case $GPS_SCAN in
    ?*) ;;
    *) die 2 "--scan named no speed" ;;
esac

test -e "$GPS_PORT" || die 2 "no such port: $GPS_PORT"

# Two readers on this port split the sentences between them, which makes every
# number below meaningless. gpsd is the usual second reader.
if [ -z "$FORCE" ] && [ -f "$GPSD_PID" ] && kill -0 "$(cat "$GPSD_PID" 2>/dev/null)" 2>/dev/null; then
    die 2 "gpsd holds $GPS_PORT; stop it first (/etc/init.d/gpsd stop)"
fi

log "port=$GPS_PORT scan=[$GPS_SCAN] wanted=${GPS_WANTED:-none} window=${window_secs}s out=$GPS_OUT"

set_line_rate "$GPS_FALLBACK" || die 2 "could not set $GPS_PORT to $GPS_FALLBACK"
open_port || die 2 "could not open $GPS_PORT"

if ! discover; then
    close_port
    log "no speed produced a checksummed sentence; the module is not driving the line"
    write_rate_file "$GPS_FALLBACK" "no reply at any scanned speed"
    die 3 "silent link"
fi

log "the receiver answers at $found_rate"
target_rate=$found_rate

# Asked after the discovery, at the speed the discovery proved. The port is opened
# at the fallback speed, so asked where it used to be it went out at a speed the
# module was not listening at: against a live module on 2026-12-31 this printed
# "identity: no $GPTXT reply at 9600" for a receiver answering 60 checksummed
# sentences every 5 s at 115200. A query sent at the wrong speed says nothing about
# the module, and an operator reading that line would go and look at an antenna
# that is fine.
if [ -n "$SHOW_IDENTITY" ]; then
    set_line_rate "$found_rate"
    identity
fi

if [ -n "$GPS_WANTED" ] && [ "$GPS_WANTED" != "$found_rate" ]; then
    # Change the receiver first, then the local uart: the receiver stops
    # answering at the old speed as soon as it takes the command, which is why
    # listening at the old speed after sending it would prove nothing.
    set_line_rate "$found_rate"
    send_nmea "PCAS01,$wanted_cmd"
    set_line_rate "$GPS_WANTED"
    probe "$window_secs" "$flush_secs"
    report_load "$GPS_WANTED"

    if [ "$probe_valid" -lt "$min_valid" ]; then
        log "only $probe_valid checksummed sentences at $GPS_WANTED, fewer than the $min_valid"
        log "needed to call it answered: a wrong speed still spells the occasional sentence"
        if discover; then
            log "still answering at $found_rate"
            write_rate_file "$found_rate" "refused $GPS_WANTED"
            close_port
            die 4 "speed not accepted"
        fi
        log "nothing answers at any speed after the change"
        write_rate_file "$GPS_FALLBACK" "silent after a change was sent"
        close_port
        die 5 "silent after change"
    fi

    target_rate=$GPS_WANTED
    log "result=changed rate=$target_rate"
else
    log "result=unchanged rate=$target_rate"
fi

# The sentence mask is the lever that costs no line speed at all: the $GSV
# sentences are most of the load and only feed the admin page's per-satellite
# table. It is volatile like the speed, so it is applied after the rate is right.
if [ -n "$GPS_MASK" ]; then
    # Measure the load again at the speed that was settled on: the last probe
    # before this point may have been at a speed the receiver does not answer
    # at, and comparing against that would report a change that did not happen.
    set_line_rate "$target_rate"
    probe "$window_secs" "$flush_secs"
    before_valid=$probe_valid
    before_bps=$((probe_bytes * 1000 / probe_elapsed_ms))
    send_nmea "PCAS03,$GPS_MASK"
    probe "$window_secs" "$flush_secs"
    log "mask: ${before_bps}B/s -> $((probe_bytes * 1000 / probe_elapsed_ms))B/s, valid $before_valid -> $probe_valid"
    if [ "$probe_valid" -le 0 ]; then
        # The mask is volatile and there is no readback to trust, so the way back
        # is a power cycle. Say so rather than leave the GPS page silently blank.
        log "mask left no checksummed sentence on the line; a power cycle puts the"
        log "module back at its stored sentence set"
    fi
fi

write_rate_file "$target_rate" "heard at $target_rate"
close_port
exit 0
