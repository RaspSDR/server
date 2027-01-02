#!/bin/sh
set -eu

if [ "$#" -ne 6 ]; then
    echo "usage: $0 OUTPUT PORT BACKEND_PORT WEBROOT RENDERED_ROOT RUNTIME_DIR" >&2
    exit 2
fi

output=$1
port=$2
backend=$3
webroot=$4
rendered=$5
runtime=$6
template=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/web888.conf

case $port in ''|*[!0-9]*) echo "error: invalid public port: $port" >&2; exit 2 ;; esac
case $backend in ''|*[!0-9]*) echo "error: invalid backend port: $backend" >&2; exit 2 ;; esac

escape_sed()
{
    printf '%s' "$1" | sed 's/[\\&|]/\\&/g'
}

port_escaped=$(escape_sed "$port")
backend_escaped=$(escape_sed "$backend")
webroot_escaped=$(escape_sed "$webroot")
rendered_escaped=$(escape_sed "$rendered")
runtime_escaped=$(escape_sed "$runtime")

mkdir -p "$(dirname -- "$output")" "$runtime"
temporary="$output.tmp.$$"
trap 'rm -f "$temporary"' EXIT INT TERM
sed \
    -e "s|listen 8073;|listen $port_escaped;|" \
    -e "s|127\.0\.0\.1:8074|127.0.0.1:$backend_escaped|g" \
    -e "s|/usr/share/web888|$webroot_escaped|g" \
    -e "s|/tmp/kiwi\.data/webroot|$rendered_escaped|g" \
    -e "s|/tmp/kiwi\.data/nginx|$runtime_escaped|g" \
    "$template" > "$temporary"
mv "$temporary" "$output"
trap - EXIT INT TERM
