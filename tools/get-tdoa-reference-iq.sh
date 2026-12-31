#!/bin/sh
#
# Fetch the reference TDoA recordings that tests/test_tdoa_reference_iq.js
# measures this repository's browser modules against, and print the directory
# holding them.
#
# The archive is github.com/jks-prv/TDoA: iq/*.wav are KiwiSDR captures of DCF77
# taken by six receivers, ~1.4 MB each, and that project's m/tdoa_compute_lags.m
# is what produced the per-pair lags pinned in the test. The recordings are not
# vendored here -- 8.6 MB of somebody else's captures in every clone buys
# nothing that one download per machine does not -- so the test reads them from
# wherever TDOA_IQ_DIR points:
#
#   TDOA_IQ_DIR=$(tools/get-tdoa-reference-iq.sh) npm run test:js
#
# tools/test-native-browser.sh does exactly that before CTest, which is what
# makes the whole-chain check (block stamps to sample axis, axis accepted,
# windows on absolute time, correlation, sub-sample peak, outlier cut, position
# fit) part of CI instead of a step someone has to remember.
#
# Pinned to a commit and checked against a per-file sha256: the test compares
# against numbers measured from this exact corpus, so a corpus that changed
# underneath it would report a receiver-chain defect that does not exist.
#
# GitHub's blob API is used rather than a tarball download or
# raw.githubusercontent.com because it answers for one object at a time, which is
# what a partially filled cache needs. Unauthenticated it allows 60 requests/h,
# and a cold cache costs six. Set GITHUB_TOKEN or GH_TOKEN to raise that.
#
# The requests are forced to HTTP/1.1 and the attempt is repeated: on a degraded
# link a 1.4 MB object was seen to die part-way (curl 92 "HTTP/2 stream 1 was not
# closed cleanly: CANCEL" over HTTP/2, curl 56 "unexpected eof while reading" over
# HTTP/1.1) and curl's own --retry did not recover either one. A corpus that fails
# to arrive is exactly the silent SKIP this tool exists to remove, so it retries
# from the start of the object, gives up inside a bounded number of tries, and
# never installs a file whose sha256 does not match the pin.
#
# Cache: $1, else $TDOA_REFERENCE_DIR, else
# ${XDG_CACHE_HOME:-$HOME/.cache}/web888/tdoa-reference. A file already there
# with the right sha256 is never fetched again.
#
set -e

repo=jks-prv/TDoA
pin=490b3154a7716f476248d123077125abc5b2c97b

# <blob sha> <path under the cache> <sha256 of the file>
blobs='bb34564eed250b4234a6fb7987e440a8d14fb273 iq/20171127T104156Z_77500_DF0KL_iq.wav 9fc12235dfb2de86e56db42d66792e814eedb00d95f4b49fbc72edfc2df4b038
85e9c0f72e598c7c138bf974070bf0f4c5aa4298 iq/20171127T104156Z_77500_F1JEK_iq.wav b1cfc3c2450045d085b8858ad886780f4a287ed420934ca991a4530623496fbb
005a1c2bf6059e32819e09d11adcd602e6f0fc4a iq/20171127T104156Z_77500_HB9RYZ_iq.wav bfa44073bc9cb0b6149e2a37b7923dcbddab121d4b33fdf200311fd831d7b760
ba265865c1450ab8daa315be80dae99e702ef6b3 iq/20200813T065220Z_77500_HB9ODP_iq.wav 87916f71b32a519d2abb55a85294112adfb4452397af0b0ccf12555ab3ac775d
37361d286c04683e0065d329e01616924ca40d95 iq/20200813T065220Z_77500_JO51xl_iq.wav 045c038e7bac3321abe9413d41a8c8d0fa3d60bc7a315a6cdb6a573bc484b702
a4278c0c680041dbf8cb50e5301d97b151fb19d3 iq/20200813T065220Z_77500_pa0rdt_iq.wav 90727bc9020b18088228709bbd3e77d0f876db0adcbf9503eb330e7fbc14fc8c'

cache_dir=${1:-${TDOA_REFERENCE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/web888/tdoa-reference}}
auth=${GITHUB_TOKEN:-${GH_TOKEN:-}}

sha256_of()
{
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

mkdir -p "$cache_dir/iq"

printf '%s\n' "$blobs" | while read -r sha path want; do
    [ -n "$sha" ] || continue

    if [ -f "$cache_dir/$path" ] && [ "$(sha256_of "$cache_dir/$path")" = "$want" ]; then
        printf 'tdoa-reference: cached %s\n' "$path" >&2
        continue
    fi

    url=https://api.github.com/repos/$repo/git/blobs/$sha
    tmp=$cache_dir/$path.partial.$$
    printf 'tdoa-reference: fetching %s (%s)\n' "$path" "$pin" >&2

    got=
    tries=0
    while [ "$tries" -lt 5 ]; do
        tries=$((tries + 1))
        rm -f "$tmp"
        if [ -n "$auth" ]; then
            curl -fsSL --http1.1 --max-time 600 --speed-limit 1024 --speed-time 30 \
                -H "Authorization: Bearer $auth" \
                -H 'Accept: application/vnd.github.raw+json' -o "$tmp" "$url" && got=$(sha256_of "$tmp")
        else
            curl -fsSL --http1.1 --max-time 600 --speed-limit 1024 --speed-time 30 \
                -H 'Accept: application/vnd.github.raw+json' -o "$tmp" "$url" && got=$(sha256_of "$tmp")
        fi
        [ "$got" = "$want" ] && break
        printf 'tdoa-reference: %s attempt %d did not deliver the pinned bytes\n' "$path" "$tries" >&2
    done

    if [ "$got" != "$want" ]; then
        rm -f "$tmp"
        printf 'tdoa-reference: %s could not be fetched with sha256 %s\n' "$path" "$want" >&2
        exit 1
    fi
    mv -f "$tmp" "$cache_dir/$path"
done

printf '%s\n' "$cache_dir"
