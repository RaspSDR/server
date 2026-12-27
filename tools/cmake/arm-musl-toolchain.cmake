#
# Cross-compiling for the Zynq-7010 target from an x86-64 host.
#
# The compile and link run natively on the host: clang emits ARM code, the host
# cross binutils link it, and the headers, libraries and crt objects all come
# from an Alpine ARMv7 musl root, the same root that tools/setup.sh creates for
# the qemu chroot build. No target program is executed: the one build tool that
# has to run, eibi_proc, is compiled for the build host. qemu is not involved in
# building anything.
#
#   cmake -S . -B build-arm \
#       -DALPINE_ROOT=$HOME/alpine/alpine-root \
#       -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
#       -DCMAKE_BUILD_TYPE=Release -DKIWI_TESTS=ON
#   cmake --build build-arm --parallel
#   QEMU_LD_PREFIX=$HOME/alpine/alpine-root ctest --test-dir build-arm -E "native_"
#
# Needs clang and binutils-arm-linux-gnueabihf on the host, CMake 3.19 or newer,
# and the Alpine root to contain the same -dev packages the chroot build installs.
# Running the ARM test binaries on the host additionally needs qemu-arm-static
# and a registered binfmt for ARM; otherwise run them on the receiver.
#
# This is a development check, not the release build. The binary deployed to a
# receiver is still produced by the Alpine GCC toolchain, which applies
# -fsingle-precision-constant and -mvectorize-with-neon-quad; clang has no
# equivalent of those, so the generated code is not the production one.
# See AGENTS.md.
#

set(CMAKE_SYSTEM_NAME Linux)
# the ARM branch of the top level CMakeLists.txt matches this
set(CMAKE_SYSTEM_PROCESSOR armv7l)

# The root can be given as -DALPINE_ROOT=... or in the environment. It is kept in
# the cache so that a later "cmake --build", which re-reads this file in a process
# that does not have the environment variable, still finds it.
if(NOT ALPINE_ROOT AND DEFINED ENV{ALPINE_ROOT})
    set(ALPINE_ROOT "$ENV{ALPINE_ROOT}")
endif()
if(ALPINE_ROOT)
    # the CMake scratch projects try_compile runs are subprocesses, so the root
    # has to be back in the environment for them
    set(ENV{ALPINE_ROOT} "${ALPINE_ROOT}")
endif()
if(NOT ALPINE_ROOT)
    message(FATAL_ERROR
        "arm-musl-toolchain.cmake needs ALPINE_ROOT to point at an Alpine ARMv7 root "
        "(the chroot created by tools/setup.sh): pass -DALPINE_ROOT=$HOME/alpine/alpine-root")
endif()
set(ALPINE_ROOT "${ALPINE_ROOT}" CACHE PATH "Alpine ARMv7 musl root to cross compile against")

get_filename_component(KIWI_ALPINE_ROOT "${ALPINE_ROOT}" ABSOLUTE)
if(NOT EXISTS "${KIWI_ALPINE_ROOT}/lib/ld-musl-armhf.so.1")
    message(FATAL_ERROR
        "'${KIWI_ALPINE_ROOT}' is not an Alpine ARM hard-float root: no lib/ld-musl-armhf.so.1")
endif()

set(CMAKE_SYSROOT ${KIWI_ALPINE_ROOT})
set(CMAKE_FIND_ROOT_PATH ${KIWI_ALPINE_ROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Alpine installs its C++ standard library, crtbegin/crtend and libgcc under a
# gcc directory named after the Alpine triple, which is not the triple clang
# knows. Locate it and point clang at it explicitly.
file(GLOB kiwi_gcc_dirs "${KIWI_ALPINE_ROOT}/usr/lib/gcc/armv7-*/*")
set(KIWI_ALPINE_GCC "")
foreach(dir ${kiwi_gcc_dirs})
    if(EXISTS "${dir}/libgcc.a" AND EXISTS "${dir}/crtbeginS.o")
        set(KIWI_ALPINE_GCC "${dir}")
    endif()
endforeach()
if(NOT KIWI_ALPINE_GCC)
    message(FATAL_ERROR
        "no Alpine gcc installation with libgcc.a under ${KIWI_ALPINE_ROOT}/usr/lib/gcc")
endif()

# The top level CMakeLists.txt assigns CMAKE_C_FLAGS/CMAKE_CXX_FLAGS outright, so
# flags set here would be dropped. Carrying them in compiler wrappers instead also
# gives the autotools and CMake children of externals/dumphfdl a cross compiler.
set(cross_bin ${CMAKE_BINARY_DIR}/cross-bin)
file(MAKE_DIRECTORY ${cross_bin})

set(triple armv7a-unknown-linux-musleabihf)
# the canonical triplet the autotools children of externals/dumphfdl should
# configure for; config.sub does not know the Alpine one
set(KIWI_AUTOTOOLS_HOST arm-linux-gnueabihf CACHE STRING "autotools --host triplet")
set(arch_flags -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard)
find_program(KIWI_ARM_LD NAMES arm-linux-gnueabihf-ld)
if(NOT KIWI_ARM_LD)
    message(FATAL_ERROR
        "no arm-linux-gnueabihf-ld on the host: install binutils-arm-linux-gnueabihf. "
        "The ld inside the Alpine root is an ARM binary, so using it would put qemu "
        "back into the build.")
endif()

set(cross_flags
    --target=${triple}
    --sysroot=${KIWI_ALPINE_ROOT}
    --gcc-install-dir=${KIWI_ALPINE_GCC}
    --ld-path=${KIWI_ARM_LD}
    ${arch_flags}
    -Qunused-arguments)

find_program(KIWI_CLANG NAMES clang REQUIRED)
find_program(KIWI_CLANGXX NAMES clang++ REQUIRED)

string(REPLACE ";" " " cross_flags "${cross_flags}")
foreach(wrapper clang++ clang)
    if(wrapper STREQUAL "clang++")
        set(real ${KIWI_CLANGXX})
    else()
        set(real ${KIWI_CLANG})
    endif()
    file(WRITE ${cross_bin}/${wrapper}
        "#!/bin/sh\n# generated by tools/cmake/arm-musl-toolchain.cmake\nexec ${real} ${cross_flags} \"$@\"\n")
    file(CHMOD ${cross_bin}/${wrapper} PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endforeach()

set(CMAKE_C_COMPILER ${cross_bin}/clang)
set(CMAKE_CXX_COMPILER ${cross_bin}/clang++)

# binutils for the target. The host binutils-arm-linux-gnueabihf package is
# preferred because it runs natively; the ones inside the Alpine root are ARM
# binaries that only work through qemu, so they are only the fallback.
foreach(tool ar ranlib nm strip objcopy objdump readelf)
    set(found "")
    find_program(host_tool NAMES arm-linux-gnueabihf-${tool})
    if(host_tool)
        set(found ${host_tool})
        unset(host_tool CACHE)
    elseif(EXISTS ${KIWI_ALPINE_ROOT}/usr/bin/${tool})
        set(found ${KIWI_ALPINE_ROOT}/usr/bin/${tool})
    endif()
    if(NOT found)
        message(FATAL_ERROR "no arm ${tool}: install binutils-arm-linux-gnueabihf or add it to the Alpine root")
    endif()
    string(TOUPPER ${tool} TOOL)
    set(CMAKE_${TOOL} ${found})
endforeach()

# Nothing in the compile, link or the generated EiBi.h runs target code, so the
# build needs no qemu at all. Only the CTest binaries are ARM programs: run them
# either on the receiver, or on the host with QEMU_LD_PREFIX pointing at this
# root so the binfmt qemu handler can find the musl loader, e.g.
#   QEMU_LD_PREFIX=${KIWI_ALPINE_ROOT} ctest --test-dir <build> -E "native_"

# build host compilers, for the tools CMake has to run during the build
find_program(KIWI_HOST_C NAMES cc REQUIRED)
find_program(KIWI_HOST_CXX NAMES c++ REQUIRED)

# The ExternalProject children of externals/dumphfdl are driven by the program
# CMake generates, not by this process, so their compilers are passed to the
# generated rules by externals/dumphfdl/src/CMakeLists.txt. This environment is
# inherited by the tools CMake itself runs while configuring, which is where
# pkg-config has to be pointed at the target instead of the build host.
set(ENV{CC} ${cross_bin}/clang)
set(ENV{CXX} ${cross_bin}/clang++)
set(ENV{AR} ${CMAKE_AR})
set(ENV{RANLIB} ${CMAKE_RANLIB})
set(ENV{NM} ${CMAKE_NM})
set(ENV{STRIP} ${CMAKE_STRIP})
set(ENV{PKG_CONFIG_SYSROOT_DIR} ${KIWI_ALPINE_ROOT})
set(ENV{PKG_CONFIG_LIBDIR} ${KIWI_ALPINE_ROOT}/usr/lib/pkgconfig)
set(ENV{PKG_CONFIG_PATH} ${KIWI_ALPINE_ROOT}/usr/lib/pkgconfig)
