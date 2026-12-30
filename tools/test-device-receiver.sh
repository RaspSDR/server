#!/bin/sh

# Run the receiver regression check (tests/receiver_device_check.js) against a
# real Web-888. This is the only part of the suite that exercises the Zynq data
# path, so it is not run by CI: it needs the physical receiver.
#
#   WEBSDR_DEVICE_URL=http://web-888.local:8073/ tools/test-device-receiver.sh
#
# The check only reads and connects; it changes no setting. It still refuses to
# start while someone else is listening, so that a bench run can never interrupt
# a user.

set -eu

device_url=${WEBSDR_DEVICE_URL:-http://web-888.local:8073/}
device_url=${device_url%/}
node_command=${NODE_COMMAND:-node}

status=$(curl -fsS --max-time 20 "${device_url}/status") || {
    echo "cannot read ${device_url}/status: is the receiver up?"
    exit 1
}

users=$(printf '%s\n' "$status" | sed -n 's/^users=//p')
version=$(printf '%s\n' "$status" | sed -n 's/^sw_version=//p')
sample_clock=$(printf '%s\n' "$status" | sed -n 's/^sample_clock=//p')

echo "receiver: ${device_url}/ ${version} users=${users} sample_clock=${sample_clock}"

if [ "${users:-}" != "0" ]; then
    echo "refusing to run: ${users:-unknown} user(s) are connected"
    exit 1
fi

if [ -z "$sample_clock" ]; then
    echo "this receiver does not report sample_clock= on /status;"
    echo "the check needs a build from this tree running on it"
    exit 1
fi

"$node_command" tests/receiver_device_check.js --url "$device_url"
