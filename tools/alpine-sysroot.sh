#!/bin/sh
#
# Create the Alpine ARMv7 musl root that tools/cmake/arm-musl-toolchain.cmake
# uses as the sysroot of the ARM cross build.
#
# The x86-64 apk-tools installs armhf packages into a directory tree, so no
# target program is executed: this needs no qemu, no chroot and no root
# privileges. Only headers, libraries, crt objects and the Alpine gcc
# installation are fetched.
#
#   tools/alpine-sysroot.sh [root-dir]        # default: ./alpine-root
#
# Override alpine_url or alpine_release to use another mirror or release:
#
#   alpine_url=https://mirror.example.com/alpine/v3.21 tools/alpine-sysroot.sh
#
set -e

alpine_release=${alpine_release:-3.21}
alpine_url=${alpine_url:-https://dl-cdn.alpinelinux.org/alpine/v$alpine_release}
apk_tools=${apk_tools:-apk-tools-static-2.14.15-r0.apk}

root_dir=${1:-$PWD/alpine-root}
work_dir=${TMPDIR:-/tmp}/web-888-alpine-sysroot

# the -dev packages the top level CMakeLists.txt and externals/dumphfdl look for,
# plus the Alpine gcc whose installation directory clang is pointed at, plus the
# autotools the dumphfdl children drive during the build
packages="
    alpine-base
    musl-dev
    linux-headers
    gcc
    g++
    perl
    automake
    autoconf
    patch
    pkgconf
    fftw-dev
    zlib-dev
    libconfig-dev
    libconfig-static
    libcurl
    curl-dev
    openssl-dev
    gpsd-dev
    libunwind-dev
    sqlite-dev
    sqlite-static
    fdk-aac-dev
"

mkdir -p "$work_dir"
if [ ! -x "$work_dir/apk.static" ]; then
    echo "fetching $apk_tools"
    curl -sS -L --fail -o "$work_dir/$apk_tools" "$alpine_url/main/x86_64/$apk_tools"
    tar -zxf "$work_dir/$apk_tools" --directory="$work_dir" 2>/dev/null
    mv "$work_dir/sbin/apk.static" "$work_dir/apk.static"
fi

echo "installing the armhf build dependencies into $root_dir"
"$work_dir/apk.static" \
    --arch=armhf \
    --repository="$alpine_url/main" \
    --repository="$alpine_url/community" \
    --allow-untrusted \
    --no-scripts \
    --root "$root_dir" \
    --initdb add $packages

# fail here rather than in the middle of a configure
if [ ! -e "$root_dir/lib/ld-musl-armhf.so.1" ]; then
    echo "error: $root_dir has no lib/ld-musl-armhf.so.1" >&2
    exit 1
fi

gcc_dir=$(ls -d "$root_dir"/usr/lib/gcc/armv*/*/ 2>/dev/null | while read d; do
    [ -f "$d/libgcc.a" ] && [ -f "$d/crtbeginS.o" ] && echo "$d"
done | tail -1)
if [ -z "$gcc_dir" ]; then
    echo "error: $root_dir has no Alpine gcc installation with libgcc.a and crtbeginS.o" >&2
    exit 1
fi

echo
echo "$root_dir is ready. Build the ARM target with:"
echo
echo "    cmake -S . -B build-arm \\"
echo "        -DALPINE_ROOT=$root_dir \\"
echo "        -DCMAKE_TOOLCHAIN_FILE=\$PWD/tools/cmake/arm-musl-toolchain.cmake \\"
echo "        -DCMAKE_BUILD_TYPE=Release"
echo "    cmake --build build-arm --parallel"
