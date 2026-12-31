#!/bin/sh

set -eu

build_dir=${WEBSDR_HARNESS_BUILD_DIR:-build-native}
port=${WEBSDR_HARNESS_PORT:-8073}
fixture_port=${WEBSDR_UPDATE_FIXTURE_PORT:-18074}
fixture_root="$build_dir/update-fixture"
log_file=$(mktemp)
server_pid=
fixture_pid=

cleanup()
{
    if [ -n "$fixture_pid" ] && kill -0 "$fixture_pid" 2>/dev/null; then
        kill "$fixture_pid"
        wait "$fixture_pid" 2>/dev/null || true
    fi
    if [ -n "$server_pid" ] && kill -0 "$server_pid" 2>/dev/null; then
        kill "$server_pid"
        wait "$server_pid" 2>/dev/null || true
    fi
    rm -f "$log_file"
}

trap cleanup EXIT INT TERM

cmake -S . -B "$build_dir" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DNATIVE_HARNESS=ON \
    -DENABLE_HDFL=OFF
cmake --build "$build_dir" --parallel "${BUILD_JOBS:-$(nproc)}"

# The whole-chain TDoA check -- block stamps to sample axis, axis to correlation,
# correlation to a position fit -- measures this repository's browser modules
# against the reference TDoA project's own recordings, which are not vendored
# here. Getting them before CTest is what makes that check part of CI instead of
# a step someone has to remember: without TDOA_IQ_DIR the test reports SKIP and
# CTest still passes, so the run says out loud which of the two happened.
if [ -z "${TDOA_IQ_DIR:-}" ]; then
    if TDOA_IQ_DIR=$(tools/get-tdoa-reference-iq.sh); then
        export TDOA_IQ_DIR
        echo "tdoa_reference: corpus at $TDOA_IQ_DIR, js_test_tdoa_reference_iq will run"
    else
        echo "tdoa_reference: no corpus, js_test_tdoa_reference_iq will report SKIP"
    fi
fi

ctest --test-dir "$build_dir" --output-on-failure

mkdir -p "$fixture_root"
WEBSDR_UPDATE_ROOT="$(cd "$fixture_root" && pwd)" \
WEBSDR_UPDATE_FIXTURE_PORT=$fixture_port \
    node tests/update_fixture_server.js &
fixture_pid=$!

attempt=0
while ! curl --fail --silent --max-time 2 "http://127.0.0.1:$fixture_port/stats" >/dev/null; do
    if ! kill -0 "$fixture_pid" 2>/dev/null; then
        exit 1
    fi
    attempt=$((attempt + 1))
    if [ "$attempt" -ge 30 ]; then
        exit 1
    fi
    sleep 1
done

fixture_root=$(cd "$fixture_root" && pwd)
WEBSDR_HARNESS_PORT=$port \
WEBSDR_UPDATE_API_BASE="http://127.0.0.1:$fixture_port/api" \
WEBSDR_UPDATE_ROOT=$fixture_root \
    "$build_dir/websdr.bin" >"$log_file" 2>&1 &
server_pid=$!

attempt=0
while ! curl --fail --silent --max-time 2 "http://127.0.0.1:$port/status" >/dev/null; do
    if ! kill -0 "$server_pid" 2>/dev/null; then
        cat "$log_file"
        exit 1
    fi
    attempt=$((attempt + 1))
    if [ "$attempt" -ge 30 ]; then
        cat "$log_file"
        exit 1
    fi
    sleep 1
done

# /status has to say whether the IQ stream is on the GPS grid. A consumer that
# decides whether a receiver can be TDoA sampled cannot tell that from
# gps_good/adc_clk, which only say the ADC clock is GPS corrected, and the fake
# receiver has no sample clock anchor at all, so it must report the absence
# rather than leave the field out.
status_body=$(curl --fail --silent --max-time 5 "http://127.0.0.1:$port/status") || {
    echo "could not read /status"
    tail -200 "$log_file"
    exit 1
}
for field in sample_clock sample_clock_gps; do
    if ! printf '%s\n' "$status_body" | grep -q "^$field="; then
        echo "/status has no $field line"
        tail -200 "$log_file"
        exit 1
    fi
done
# Both answers need two PPS edges before they are knowable. pps_task() requires a
# later edge to advance the edge count and the second it names by one each
# (pps_edge_advance() in gps/gps_time.h) -- that is the lost-edge and clock-step
# detector -- so until a second edge has arrived there is nothing to compare, and
# the fields answer "no anchor" for the first second or two after startup. Wait for
# the answer rather than reading it once, with a bound short enough that a harness
# that cannot lock is still the failure it is meant to be.
waited=0
while ! { printf '%s\n' "$status_body" | grep -q '^sample_clock=locked$' &&
          printf '%s\n' "$status_body" | grep -q '^sample_clock_gps=locked$'; }; do
    if ! kill -0 "$server_pid" 2>/dev/null; then
        echo "native server stopped before its sample clock locked:"
        printf '%s\n' "$status_body" | grep -E '^(sample_clock|sample_clock_gps|tdoa_ch)='
        tail -200 "$log_file"
        exit 1
    fi
    waited=$((waited + 1))
    if [ "$waited" -ge 20 ]; then
        break
    fi
    sleep 1
    status_body=$(curl --fail --silent --max-time 5 "http://127.0.0.1:$port/status") || {
        echo "could not re-read /status while waiting for the sample clock"
        tail -200 "$log_file"
        exit 1
    }
done

# The harness reports the HF shape: a sample-clock anchor and PPS edges it pairs
# them with (native/peri.cpp says how synthetic those are). Without an anchor at
# all neither half of the offer rule can be reached from a browser test, and the
# stamped-IQ path -- the IQ header, the client's axis checks, the TDoA panel --
# would be untested between the receiver and CI. The anchor says nothing here
# about PPS timing or an antenna: tests/receiver_device_check.js is what checks
# that on a receiver.
if ! printf '%s\n' "$status_body" | grep -q '^sample_clock=locked$'; then
    echo "/status does not report the fake receiver's sample clock locked:"
    printf '%s\n' "$status_body" | grep -E '^(sample_clock|sample_clock_gps|tdoa_ch)='
    tail -200 "$log_file"
    exit 1
fi

# The TDoA offer has to agree with that answer. tdoa_ch is the number the TDoA
# service samples by and the number this server enforces against a service
# connection; a receiver whose IQ stream carries no usable stamp must not offer
# channels, because the service cross-correlates stamps and cannot see that they
# measure nothing. Locked here, so every RX channel is offered.
if ! printf '%s\n' "$status_body" | grep -q '^tdoa_ch=4$'; then
    echo "/status does not offer the fake receiver's channels to TDoA:"
    printf '%s\n' "$status_body" | grep -E '^(sample_clock|sample_clock_gps|tdoa_ch)='
    tail -200 "$log_file"
    exit 1
fi

# The GNSS serial witness has to be honest about not having a uart to read.
# "no counter" and "silent" are different answers -- the first is a build with no
# such port in front of it, the second is a port that counted no bytes, which on a
# receiver means a module that has stopped answering -- and collapsing them is how
# someone ends up hunting a dead module on a bench that never had one.
if ! printf '%s\n' "$status_body" | grep -q '^gps_link=no counter$'; then
    echo "/status does not say the harness has no GNSS serial counter to read:"
    printf '%s\n' "$status_body" | grep -E '^(gps_link|gps_rx_rate)='
    tail -200 "$log_file"
    exit 1
fi

if ! printf '%s\n' "$status_body" | grep -q '^gps_rx_rate=none$'; then
    echo "/status reports a byte rate for a link it cannot see:"
    printf '%s\n' "$status_body" | grep -E '^(gps_link|gps_rx_rate)='
    tail -200 "$log_file"
    exit 1
fi

# And no speed either. The harness has no /etc/conf.d/gpsd-rate in front of it, so
# the number a byte rate would be divided by is unknown here; reporting 9600 would
# be the assumption the field exists to make unnecessary.
if ! printf '%s\n' "$status_body" | grep -q '^gps_baud=none$'; then
    echo "/status names a line speed for a link it cannot see:"
    printf '%s\n' "$status_body" | grep -E '^(gps_link|gps_rx_rate|gps_baud)='
    tail -200 "$log_file"
    exit 1
fi

if ! WEBSDR_HARNESS_URL="http://127.0.0.1:$port/" \
    WEBSDR_UPDATE_FIXTURE_URL="http://127.0.0.1:$fixture_port/" \
    WEBSDR_UPDATE_ROOT=$fixture_root \
    node tests/native_browser_smoke.js; then
    if kill -0 "$server_pid" 2>/dev/null; then
        echo "native server is still running after browser test failure"
    else
        wait "$server_pid" || echo "native server exited with status $?"
    fi
    tail -200 "$log_file"
    exit 1
fi
