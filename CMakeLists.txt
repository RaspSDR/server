cmake_minimum_required(VERSION 3.13)

# Host (x86) builds use clang, so that the host and the ARM cross build in
# tools/cmake/arm-musl-toolchain.cmake are compiled by the same compiler. The
# compiler has to be selected before project(). This leaves alone a build that
# already chose one (CMAKE_TOOLCHAIN_FILE, -DCMAKE_C_COMPILER or a CC in the
# environment) and a build running natively on an ARM host, which uses that
# host's compiler.
if(NOT CMAKE_TOOLCHAIN_FILE AND NOT CMAKE_C_COMPILER AND NOT DEFINED ENV{CC}
        AND NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(arm|aarch64)")
    find_program(KIWI_HOST_CLANG NAMES clang)
    find_program(KIWI_HOST_CLANGXX NAMES clang++)
    if(KIWI_HOST_CLANG AND KIWI_HOST_CLANGXX)
        message(STATUS "Using clang for the host build: ${KIWI_HOST_CLANG}")
        set(CMAKE_C_COMPILER "${KIWI_HOST_CLANG}" CACHE FILEPATH "host C compiler")
        set(CMAKE_CXX_COMPILER "${KIWI_HOST_CLANGXX}" CACHE FILEPATH "host C++ compiler")
    else()
        message(STATUS "clang not found, falling back to the default host compiler")
    endif()
endif()

project(RaspSDR)

include(ExternalProject)

set(UPSTREAM_DIR ${CMAKE_SOURCE_DIR})

find_program(MINIFY_COMMAND NAMES minify)

option(ENABLE_ACARS "Enable VHF ACARS decoder" ON)
option(ENABLE_HDFL "Enable HFDL" ON)
option(NATIVE_HARNESS "Build a native fake-hardware browser test harness" OFF)

if(NOT CMAKE_BUILD_TYPE)
   set(CMAKE_BUILD_TYPE Release)
   message(STATUS "Build type not specified: defaulting to Release")
endif(NOT CMAKE_BUILD_TYPE)

# little gain but slow rebuild
# set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
set(CMAKE_CXX_STANDARD 11)

# -mvectorize-with-neon-quad is a GCC option with no clang equivalent, so it only
# applies to a GCC build. See tools/cmake/arm-musl-toolchain.cmake.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(KIWI_NEON_QUAD -mvectorize-with-neon-quad)
endif()

# -fsingle-precision-constant is deliberately not used. It changes the type of
# every unsuffixed decimal literal to float, so a constant that needs more than
# 24 bits of mantissa is already wrong when the code using it runs: a Unix-second
# literal moves by tens of seconds, the speed of light in gps/gps_.h comes out
# 32 m/s low, and 2147483647.0 becomes 2147483648.0. clang ignores the option, so
# the ARM binary this repository ships never had it; keeping it on for GCC only
# made the native build, and every test CI runs there, exercise floating-point
# rules the deployed receiver does not use. Where single precision is wanted, say
# so on the literal (1.5f) or in the declaration.

# Warning policy: -Wall for the whole tree, -Werror for the code we own.
# Vendored sources are downgraded to warnings again (KIWI_VENDORED_SRCS below,
# plus the HFDL and acarsdec targets), so a new warning in first-party code
# stops the build instead of being lost in the log.
# KIWI_DEFERRED_WARNINGS lists the diagnostics that are still open in
# first-party code. Every entry names an item in TODO-warnings.md and has to be
# removed when that item is done; -Wno-error=<group> is used rather than
# -Wno-<group> so the diagnostics stay visible in the build log.
# Nothing is deferred now: the last entry, -Wno-error=sign-compare, went away
# with the sign-compare sweep.
# -Werror can be turned off for a one-off build with -DKIWI_WERROR=OFF.
option(KIWI_WERROR "Stop the build on warnings in first-party code" ON)
set(KIWI_DEFERRED_WARNINGS "")

if(KIWI_WERROR)
    set(KIWI_WARNING_FLAGS "-Wall -Werror ${KIWI_DEFERRED_WARNINGS}")
else()
    set(KIWI_WARNING_FLAGS "-Wall")
endif()

# -Wall turns on -Wsign-compare for C++ in GCC but not in clang, and for C in
# clang but not in GCC. Both compilers build this tree, so the C++ group is
# requested explicitly to keep the ARM/clang build checking the same code as
# the native/GCC one. The C side needs nothing: clang already enables it there,
# which is why the .c files are clean in both builds.
set(KIWI_CXX_WARNING_FLAGS "-Wsign-compare")

set(CMAKE_CXX_FLAGS "${KIWI_WARNING_FLAGS} ${KIWI_CXX_WARNING_FLAGS} -ffast-math -pthread")
# The project assert()/assert_*/D_PRF/D_STMT macros (support/kiwi_assert.h) and
# the code guarded by DEBUG only exist when DEBUG is defined. A Debug build is
# therefore the checked build: it is what the native harness and its unit tests
# are built with, including in CI. Release, which is what gets deployed, keeps
# them out.
set(CMAKE_CXX_FLAGS_DEBUG "-DDEBUG -g -O0")
set(CMAKE_CXX_FLAGS_RELEASE "-g -O3")

set(CMAKE_C_FLAGS "${KIWI_WARNING_FLAGS} -ffast-math")
set(CMAKE_C_FLAGS_DEBUG "-DDEBUG -g -O0")
set(CMAKE_C_FLAGS_RELEASE "-g -O3")

set(PLATFORM_INC "${UPSTREAM_DIR}/zynq")
if(NATIVE_HARNESS)
    set(PLATFORM_SRCS
        "${UPSTREAM_DIR}/native/eeprom.cpp"
        "${UPSTREAM_DIR}/native/peri.cpp"
        "${UPSTREAM_DIR}/native/system.cpp"
        "${UPSTREAM_DIR}/zynq/leds.cpp"
        "${UPSTREAM_DIR}/zynq/timer.cpp"
    )
else()
    file(GLOB PLATFORM_SRCS
        "${UPSTREAM_DIR}/zynq/*.cpp"
    )
endif()

# Detect if host system is ARM
if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm" OR CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64")
    set(PLATFORM_FLAGS -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard ${KIWI_NEON_QUAD})
    set(PLATFORM_DEFINES 
            # for CMSIS
        ARM_MATH_NEON
        ARM_MATH_LOOPUNROLL

        # for SIMD
        __ARM_NEON
    )
else()
    set(PLATFORM_FLAGS -ffast-math)
    set(ENABLE_HDFL OFF)
    SET(EMULATOR ON)
endif()

find_package(PkgConfig REQUIRED)
INCLUDE(GNUInstallDirs)

pkg_check_modules(FFTW3 REQUIRED fftw3f)
pkg_check_modules(ZLIB REQUIRED zlib)
pkg_check_modules(FDKAAC REQUIRED fdk-aac)
pkg_check_modules(GPS REQUIRED libgps)
pkg_check_modules(UNWIND REQUIRED libunwind)
pkg_check_modules(SQLite3 REQUIRED sqlite3)
pkg_check_modules(CURL REQUIRED libcurl)
pkg_check_modules(SSL REQUIRED openssl)

# The names have to be outside the CONFIG_ namespace: the dumphfdl child
# directory runs pkg_check_modules(CONFIG REQUIRED libconfig++), and those
# CONFIG_* cache entries would replace whatever the top level had put in
# CONFIG_LIBRARIES, turning the static library path back into -lconfig++.
if (EMULATOR)
    pkg_check_modules(KIWI_LIBCONFIG REQUIRED libconfig++)
else()
    # link the static library so the target needs no libconfig++; searching
    # instead of hardcoding /usr/lib also finds it in a cross build sysroot
    find_library(KIWI_LIBCONFIG_LIBRARY NAMES libconfig++.a)
    if(NOT KIWI_LIBCONFIG_LIBRARY)
        message(FATAL_ERROR "libconfig++.a not found: install libconfig-static")
    endif()
    set(KIWI_LIBCONFIG_LIBRARIES ${KIWI_LIBCONFIG_LIBRARY})
endif()

if(EMULATOR)
    find_library(CRYPT_LIBRARY crypt REQUIRED)
endif()

find_program(CCACHE_FOUND ccache)

if(CCACHE_FOUND)
    MESSAGE("CCache is Enabled")
    set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE ccache)
endif(CCACHE_FOUND)

# Code we don't own: keep its diagnostics from failing the build. Do not add
# first-party directories here; the bundled libraries that are ours to fix are
# recorded as a layout item in TODO-warnings.md.
file(GLOB_RECURSE KIWI_VENDORED_SRCS
    "${UPSTREAM_DIR}/pkgs/*.c"
    "${UPSTREAM_DIR}/pkgs/*.cc"
    "${UPSTREAM_DIR}/pkgs/*.cpp"
)
set_source_files_properties(${KIWI_VENDORED_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")

if(ENABLE_HDFL)
    ## HFDL external depedency

    # The dumphfdl submodule and the liquid-dsp headers it compiles against are
    # not ours to fix: keep their diagnostics from tripping the -Werror gate.
    set(KIWI_SAVE_C_FLAGS "${CMAKE_C_FLAGS}")
    set(KIWI_SAVE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-error")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-error")

    add_subdirectory(${UPSTREAM_DIR}/externals/dumphfdl)

    set(CMAKE_C_FLAGS "${KIWI_SAVE_C_FLAGS}")
    set(CMAKE_CXX_FLAGS "${KIWI_SAVE_CXX_FLAGS}")
endif(ENABLE_HDFL)

if(ENABLE_ACARS)
    set(ACARSDEC_DIR ${UPSTREAM_DIR}/externals/acarsdec)
    add_executable(acarsdec
        ${UPSTREAM_DIR}/externals/acarsdec_raw.c
        ${ACARSDEC_DIR}/acars.c
        ${ACARSDEC_DIR}/fileout.c
        ${ACARSDEC_DIR}/label.c
        ${ACARSDEC_DIR}/lib.c
        ${ACARSDEC_DIR}/msk.c
        ${ACARSDEC_DIR}/netout.c
        ${ACARSDEC_DIR}/output.c
        ${ACARSDEC_DIR}/statsd.c
    )
    set_target_properties(acarsdec PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    target_compile_definitions(acarsdec PRIVATE _DEFAULT_SOURCE _FILE_OFFSET_BITS=64)
    # acarsdec is a submodule: same reason as dumphfdl above
    target_compile_options(acarsdec PRIVATE -Wno-error)
    target_include_directories(acarsdec PRIVATE ${ACARSDEC_DIR})
    target_link_libraries(acarsdec PRIVATE m pthread)
    set_target_properties(acarsdec PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
endif()

###########################################################

SET(EXT_SRCS ${PROJECT_BINARY_DIR}/extint.cpp ${UPSTREAM_DIR}/extensions/ext.cpp)

SET(EXTENSIONS
    ACARS
    AIS
    ALE_2G
    ant_switch
    colormap
    CW_decoder
    CW_skimmer
    devl
    digi_modes
    DRM
    FAX
    FFT
    FSK
    FT8
    IBP_scan
    iframe
    IQ_display
    Loran_C
    NAVTEX
    noise_blank
    noise_filter
    S_meter
    s4285
    space_weather
    SSTV
    # TDoA is the browser panel: it opens one sound stream per station and
    # cross-correlates the GPS stamps this server puts in the IQ packets, so the
    # only thing the server side does is name this receiver's own position
    # (extensions/TDoA/tdoa.cpp) instead of making the operator type it. The
    # upstream server-side/remote-service half is gone: there is no tdoa.server to
    # ask, and this tree never had an encoded position for the old client to decode.
    # What a station can be sampled at all is decided by the sample clock, which
    # only the HF bitstream carries an anchor for: a receiver that is not stamping
    # publishes tdoa_ch=-1 and the panel refuses it in the receiver's own words.
    TDoA
    timecode
    waterfall
    wspr
)

if(NOT ENABLE_ACARS)
    list(REMOVE_ITEM EXTENSIONS ACARS)
endif()

if(ENABLE_HDFL)
    list(APPEND EXTENSIONS HFDL)
endif(ENABLE_HDFL)

list(SORT EXTENSIONS)

SET(GEN_EXT_MAIN "// auto-generated file -- do not edit by hand\n")
STRING(APPEND GEN_EXT_MAIN "void extint_init() {\n")

# No compiler-specific 64-bit printf length modifier here: u64_t/s64_t are
# unsigned/signed long long in types.h on every target, so the sources print
# them with %llu/%lld directly. The __UINT64_FMTx__ that used to be defined for
# GCC only is a clang predefined macro ("lx" on x86-64, "llx" on ARM32), which
# is clang's uint64_t, not the project typedef, and printed the value in a
# different base depending on the compiler.
set(EXT_DEFINITIONS USE_CONSOLEIO USE_KIWI HFDL)

set(EXT_INCLUDES
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib"
    "${UPSTREAM_DIR}/extensions/DRM/dream/datadecoding"
    "${UPSTREAM_DIR}/extensions/DRM/dream/SDC"
)

FOREACH(ext_name ${EXTENSIONS})
    FILE(GLOB_RECURSE SRCS
        "${UPSTREAM_DIR}/extensions/${ext_name}/*.cpp"
    )
    FILE(GLOB_RECURSE C_SRCS
        "${UPSTREAM_DIR}/extensions/${ext_name}/*.c"
    )

    LIST(APPEND EXT_SRCS ${SRCS} ${C_SRCS})

    FOREACH(file_name ${SRCS})
        set_source_files_properties(${file_name} PROPERTIES COMPILE_DEFINITIONS "${EXT_DEFINITIONS}")
        set_source_files_properties(${file_name} PROPERTIES INCLUDE_DIRECTORIES "${EXT_INCLUDES}")
    ENDFOREACH()

    FOREACH(file_name ${C_SRCS})
        set_source_files_properties(${file_name} PROPERTIES COMPILE_DEFINITIONS "${EXT_DEFINITIONS}")
        set_source_files_properties(${file_name} PROPERTIES INCLUDE_DIRECTORIES "${EXT_INCLUDES}")
    ENDFOREACH()

    STRING(APPEND GEN_EXT_MAIN "\textern void ${ext_name}_main()\;\n${ext_name}_main()\;\n")
ENDFOREACH()

STRING(APPEND GEN_EXT_MAIN "}")
FILE(GENERATE
    OUTPUT ${PROJECT_BINARY_DIR}/extint.cpp
    CONTENT ${GEN_EXT_MAIN}
)

file(GLOB_RECURSE KIWI_SRCS
    ${PLATFORM_SRCS}
    "gps/*.cpp"
    "${UPSTREAM_DIR}/gps/sats.cpp"

    "${UPSTREAM_DIR}/main.cpp"
    "${UPSTREAM_DIR}/rx/*.cpp"
    "${UPSTREAM_DIR}/web/*.cpp"
    "${UPSTREAM_DIR}/net/*.cpp"
    "${UPSTREAM_DIR}/support/*.cpp"
    "${UPSTREAM_DIR}/ui/admin.cpp"
    "${UPSTREAM_DIR}/init/*.cpp"
    "${UPSTREAM_DIR}/si5351/*.cpp"

    "${UPSTREAM_DIR}/pkgs/sdrpp_server/*.cpp"
    "${UPSTREAM_DIR}/pkgs/sha256/*.cpp"
    "${UPSTREAM_DIR}/pkgs/mqtt-c/*.c"
)

# The recursive rx glob would compile every vendored CMSIS file. Name the
# kernels the server actually calls so unused kernels cost nothing and the DSP
# dependency surface stays reviewable.
list(FILTER KIWI_SRCS EXCLUDE REGEX "/rx/CMSIS/")
set(CMSIS_SRCS
    # zynq/peri.cpp ADC clock PID
    "${UPSTREAM_DIR}/rx/CMSIS/arm_pid_init_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_pid_reset_f32.cpp"

    # rx/Teensy/NB_Wild.cpp LPC noise blanker, rx/wdsp/ANR.cpp automatic notch
    "${UPSTREAM_DIR}/rx/CMSIS/arm_add_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_dot_prod_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_fir_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_fir_init_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_mult_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_negate_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_power_f32.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_var_f32.cpp"
)
list(APPEND KIWI_SRCS ${CMSIS_SRCS})

set(SUPER_NR_SOURCES
    "${UPSTREAM_DIR}/rx/super_nr/super_nr.c"
    "${UPSTREAM_DIR}/rx/super_nr/audio.cpp"
)
# Finite checks and the recovered single-precision equations require IEEE math.
set_source_files_properties(${SUPER_NR_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off"
)

# Headers are found by basename, so this list is shared by every first-party
# target instead of being repeated for each one.
set(KIWI_INCLUDE_DIRS
    "${UPSTREAM_DIR}"
    "${CMAKE_BINARY_DIR}"
    ${PLATFORM_INC}
    "${UPSTREAM_DIR}/gps"
    ${PROJECT_BINARY_DIR}
    "${UPSTREAM_DIR}/support"
    "${UPSTREAM_DIR}/init"
    "${UPSTREAM_DIR}/rx"
    "${UPSTREAM_DIR}/web"
    "${UPSTREAM_DIR}/rx/CuteSDR"
    "${UPSTREAM_DIR}/rx/csdr"
    "${UPSTREAM_DIR}/rx/Teensy"
    "${UPSTREAM_DIR}/rx/kiwi"
    "${UPSTREAM_DIR}/rx/wdsp"
    "${UPSTREAM_DIR}/rx/CMSIS"
    "${UPSTREAM_DIR}/rx/fldigi/rsid"
    "${UPSTREAM_DIR}/rx/fldigi"
    "${UPSTREAM_DIR}/net"

    "${UPSTREAM_DIR}/extensions"
    "${UPSTREAM_DIR}/extensions/noise_blank"
    "${UPSTREAM_DIR}/extensions/wspr"
    "${UPSTREAM_DIR}/extensions/DRM"
    "${UPSTREAM_DIR}/extensions/FT8"
    "${UPSTREAM_DIR}/extensions/noise_filter"
    "${UPSTREAM_DIR}/extensions/DRM/dream"
    "${UPSTREAM_DIR}/extensions/DRM/dream/resample"

    "${UPSTREAM_DIR}/pkgs/jsmn"
    "${UPSTREAM_DIR}/pkgs/sha256"
    "${UPSTREAM_DIR}/pkgs/utf8/"
    "${UPSTREAM_DIR}/pkgs/mqtt-c/"
)

add_executable(websdr.bin ${KIWI_SRCS} ${EXT_SRCS}
    "${UPSTREAM_DIR}/rx/super_nr/super_nr.c"
    ${CMAKE_BINARY_DIR}/edata_always.cpp ${CMAKE_BINARY_DIR}/edata_always2.cpp ${CMAKE_BINARY_DIR}/edata_embed.cpp
    ${CMAKE_BINARY_DIR}/web888_apkovl_services.cpp
)
#add_dependencies(websdr.bin kiwi_gen_h)

target_include_directories(websdr.bin PUBLIC ${KIWI_INCLUDE_DIRS})

target_include_directories(websdr.bin PUBLIC ${FFTW3_INCLUDE_DIRS})

target_link_directories(websdr.bin PUBLIC
    ${GLFW3_LIBRARY_DIRS}
)

# libunwind also exports the generic Unwind_* entry points that libgcc_s and
# libstdc++ use for C++ unwinding, and the dynamic linker binds the first
# DT_NEEDED library that provides them. When libunwind wins, a forced unwind
# from pthread_exit() faults because its context is not the one libgcc_s
# created. Search libgcc_s first on host builds; support/printf.cpp only calls
# the unw_*() backtrace API, which just libunwind defines.
set(UNWIND_LINK ${UNWIND_LIBRARIES})
if(EMULATOR)
    set(UNWIND_LINK gcc_s ${UNWIND_LIBRARIES})
endif()

target_link_libraries(websdr.bin PRIVATE
    libfftw3f.a libfftw3f_threads.a
    ${ZLIB_LIBRARIES}
    ${GPS_LIBRARIES}
    ${FDKAAC_LIBRARIES}
    ${UNWIND_LINK}
    ${KIWI_LIBCONFIG_LIBRARIES}
    ${CURL_LIBRARIES}
    ${SSL_LIBRARIES}
)

if(EMULATOR)
    target_link_libraries(websdr.bin PRIVATE ${CRYPT_LIBRARY})
endif()

if(NATIVE_HARNESS)
    target_compile_definitions(websdr.bin PUBLIC NATIVE_HARNESS)
endif()

# The unit tests compile the receiver and extension sources on their own instead
# of linking websdr.bin, so they can also run on the ARM target. They are off in
# a production build to keep it lean; -DKIWI_TESTS=ON adds them back.
if(NOT DEFINED KIWI_TESTS)
    if(EMULATOR)
        set(KIWI_TESTS ON)
    else()
        set(KIWI_TESTS OFF)
    endif()
endif()

if(KIWI_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(ENABLE_HDFL)
    add_dependencies(websdr.bin dumphfdl)
endif(ENABLE_HDFL)

if(ENABLE_ACARS)
    add_dependencies(websdr.bin acarsdec)
endif()

cmake_host_system_information(RESULT _host_name QUERY HOSTNAME)
string(TIMESTAMP CURRENT_YEAR "%Y")
string(TIMESTAMP CURRENT_MONTH_DAY "%m%d")

# Check if the month starts with zero
if (${CURRENT_MONTH_DAY} MATCHES "^0[0-9].*")
    string(SUBSTRING ${CURRENT_MONTH_DAY} 1 3 CURRENT_MONTH_DAY)
endif()

set(DIR_DATA /tmp/kiwi.data)
if(NATIVE_HARNESS)
    set(RUNTIME_CFG_DIR "${PROJECT_BINARY_DIR}/config")
    set(RUNTIME_SAMPLES_DIR "${PROJECT_BINARY_DIR}/config/samples")
    set(RUNTIME_WEBROOT_DIR "${PROJECT_BINARY_DIR}/htdoc")
    set(RUNTIME_RENDERED_WEBROOT "${PROJECT_BINARY_DIR}/rendered-webroot")
    # the harness runs the programs where the build put them
    set(RUNTIME_BIN_DIR "${PROJECT_BINARY_DIR}")
else()
    set(RUNTIME_CFG_DIR "/root/config")
    set(RUNTIME_SAMPLES_DIR "/media/mmcblk0p1/config/samples")
    set(RUNTIME_WEBROOT_DIR "/usr/share/web888")
    set(RUNTIME_RENDERED_WEBROOT "/tmp/kiwi.data/webroot")
    # Every program the receiver runs is owned by the web888-server package
    # (packaging/build-apk.sh), installed into /usr by the same apk mechanism
    # that installs gpsd and chrony. Nothing the server starts is looked up on
    # the FAT partition any more: a loose file there has no version, no owner
    # and no atomic replacement. packaging/build-apk.sh installs to the paths
    # named here, and tests/test_package_paths.js fails the two sides if they
    # stop agreeing.
    set(RUNTIME_BIN_DIR "/usr/bin")
endif()

# Generate a version file based on year and month day
file(WRITE ${PROJECT_BINARY_DIR}/version.h
    "#pragma once\n"
    "#define VERSION_MAJ ${CURRENT_YEAR}\n"
    "#define VERSION_MIN ${CURRENT_MONTH_DAY}\n"
)

# The services the receiver's boot reads out of /etc: the one that installs the
# web888-server package, the receiver and GPS services, and the nginx front end.
#
# None of them is package content. That is two measured reasons, and they are the
# same kind of failure: a service the boot cannot see is a service that is
# silently never started.
#
# One: a file a package owns is invisible to 'apk audit --backup', which is what
# 'lbu commit' builds the apkovl from, so a package-owned /etc/init.d script is
# dropped from the card copy of /etc at the next commit -- and the admin network
# and iptables pages run 'lbu commit -d'. The header of
# packaging/apkovl/etc/init.d/web888-install records that measurement.
#
# Two, which is the one that stopped a receiver from booting: openrc reads the
# dependency tree cached at the start of the runlevel it is about to run, and
# refreshes that cache only when something under /etc/init.d is *newer* than it
# (openrc 0.55.1: src/shared/misc.c _rc_deptree_load(), src/librc/librc-depend.c
# rc_deptree_update_needed()). apk stores package files with mtime 0, so a script
# that arrives from a package during the boot runlevel is older than a cache
# written minutes earlier: the cache is not refreshed, and a service missing from
# it is skipped without a word (librc-depend.c rc_deptree_depends(): no depinfo,
# continue). Measured on the bench after such a boot -- package installed,
# /etc/init.d/sdrd and /etc/init.d/gps-link on disk with their runlevel links,
# both mtimes 0 -- 'rc-status default' listed neither and nothing listened on
# 8073; touching those two scripts, so they were newer than /run/openrc/deptree,
# made both appear. A service therefore has to be in /etc/init.d before openrc
# first reads it, which means the apkovl rather than the package.
#
# So these services reach a receiver as the copy the image build puts in the apkovl
# (../web-888/scripts/alpine.sh), plus the copy an update writes when the image it
# runs on predates them. That second copy has to travel with the server that
# writes it, which is why it is compiled in here rather than read from the card or
# out of the downloaded package: the card is where a half-finished update can
# leave anything, and the package's payload is not something the running server
# unpacks.
#
# Written at configure time from the same files packaging/apkovl/ ships, so the
# scripts an update installs and the scripts the image installs cannot disagree.
set(KIWI_APKOVL_SERVICE_FILES
    "${UPSTREAM_DIR}/packaging/apkovl/etc/init.d/web888-install"
    "${UPSTREAM_DIR}/packaging/apkovl/etc/init.d/sdrd"
    "${UPSTREAM_DIR}/packaging/apkovl/etc/init.d/gps-link"
    "${UPSTREAM_DIR}/packaging/apkovl/etc/init.d/web888-nginx"
)

set(KIWI_APKOVL_SERVICE_DECLS "")
set(KIWI_APKOVL_SERVICE_TEXTS "")

foreach(service_file IN LISTS KIWI_APKOVL_SERVICE_FILES)
    if(NOT EXISTS "${service_file}")
        message(FATAL_ERROR "'${service_file}' is missing: the boot would have no script to start the receiver with")
    endif()

    file(READ "${service_file}" service_text)

    # A change to one of these has to re-run this block, or a build would embed
    # the text as of its last configure.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${service_file}")

    # The delimiter of a raw string literal may be at most 16 characters, and the
    # text must not contain the sequence that closes it.
    if(service_text MATCHES "\\)WEB888\"")
        message(FATAL_ERROR
            "'${service_file}' contains ')WEB888\"' , which would end the raw string literal it is embedded as")
    endif()

    # kiwi_apkovl_<file name>, with dashes folded to underscores: net/update_release.cpp
    # names one symbol per file, and tests/test_package_paths.js fails the build if
    # a file listed above stops matching the table there.
    get_filename_component(service_name "${service_file}" NAME)
    string(REGEX REPLACE "[^A-Za-z0-9_]" "_" service_symbol "${service_name}")

    string(APPEND KIWI_APKOVL_SERVICE_DECLS "extern const char kiwi_apkovl_${service_symbol}[];\n")
    string(APPEND KIWI_APKOVL_SERVICE_TEXTS "const char kiwi_apkovl_${service_symbol}[] = R\"WEB888(${service_text})WEB888\";\n")
endforeach()

file(WRITE ${PROJECT_BINARY_DIR}/web888_apkovl_services.cpp
    "// generated by CMakeLists.txt from KIWI_APKOVL_SERVICE_FILES\n"
    "${KIWI_APKOVL_SERVICE_DECLS}\n"
    "${KIWI_APKOVL_SERVICE_TEXTS}"
)

target_compile_definitions(websdr.bin PUBLIC
    KIWI KIWISDR
    DIR_CFG="${RUNTIME_CFG_DIR}"
    DIR_SAMPLES="${RUNTIME_SAMPLES_DIR}"
    DIR_BIN="${RUNTIME_BIN_DIR}"
    WEB_ROOT_DIR="${RUNTIME_WEBROOT_DIR}"
    RENDERED_WEBROOT="${RUNTIME_RENDERED_WEBROOT}"
    CFG_PREFIX=""
    DIR_DATA=STRINGIFY\(${DIR_DATA}\)
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    COMPILE_HOST="${_host_name}"
    EDATA_EMBED

    ${PLATFORM_DEFINES}

    # for extensions
    DRM HAVE_DLFCN_H HAVE_MEMORY_H HAVE_STDINT_H HAVE_STDLIB_H HAVE_STRINGS_H
    HAVE_STRING_H STDC_HEADERS HAVE_INTTYPES_H HAVE_SYS_STAT_H
    HAVE_SYS_TYPES_H HAVE_UNISTD_H HAVE_LIBZ
    HAVE_LIBFDK_AAC HAVE_USAC
    HFDL AIS
)

if(ENABLE_ACARS)
    target_compile_definitions(websdr.bin PUBLIC
        ACARS
        ACARSDEC_BIN="${RUNTIME_BIN_DIR}/acarsdec"
    )
endif()

target_compile_options(websdr.bin PUBLIC ${PLATFORM_FLAGS})

# ----------------------- Build FILES embeded
file(GLOB_RECURSE FILES_EMBED_JS RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/openwebrx/openwebrx.js
    ${UPSTREAM_DIR}/web/openwebrx/audio.js
    ${UPSTREAM_DIR}/web/openwebrx/ima_adpcm.js
    ${UPSTREAM_DIR}/web/extensions/ext.js

    ${UPSTREAM_DIR}/web/extensions/*.js
    ${UPSTREAM_DIR}/web/pkgs/js/*/*.js
    ${UPSTREAM_DIR}/web/pkgs/w3/w3color.js

    ${UPSTREAM_DIR}/web/kiwi/kiwi.js
    ${UPSTREAM_DIR}/web/kiwi/kiwi_ui.js
    ${UPSTREAM_DIR}/web/kiwi/kiwi_util.js
    ${UPSTREAM_DIR}/web/kiwi/w3_util.js
    ${UPSTREAM_DIR}/web/kiwi/modern_ui.js
    ${UPSTREAM_DIR}/web/kiwi/monitor.js
    ${UPSTREAM_DIR}/web/kiwi/kiwi_map.js

    ${UPSTREAM_DIR}/web/kiwi/admin.js
    ${UPSTREAM_DIR}/web/kiwi/admin_sdr.js
    ${UPSTREAM_DIR}/web/kiwi/mfg.js
    ${UPSTREAM_DIR}/web/kiwi/kiwi_js_load.js

    ${UPSTREAM_DIR}/web/pkgs/js/*.js
    ${UPSTREAM_DIR}/web/pkgs/js/*/*.js
)

file(GLOB_RECURSE FILES_EMBED_CSS RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/openwebrx/openwebrx.css
    ${UPSTREAM_DIR}/web/kiwi/kiwi.css
    ${UPSTREAM_DIR}/web/pkgs/w3/w3.css
    ${UPSTREAM_DIR}/web/kiwi/w3_ext.css
    ${UPSTREAM_DIR}/web/kiwi/modern_ui.css
    
    ${UPSTREAM_DIR}/web/extensions/*.css
    ${UPSTREAM_DIR}/web/pkgs/text-security/text-security-disc.css
)

file(GLOB FILES_EMBED_HTML RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/openwebrx/index.html
    ${UPSTREAM_DIR}/web/openwebrx/robots.txt
    ${UPSTREAM_DIR}/web/kiwi/ip_blacklist.default.cjson
    ${UPSTREAM_DIR}/web/kiwi/admin.html
)

file(GLOB FILES_EMBED_MISC RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/extensions/ALE_2G/ALE_nets.cjson
    ${UPSTREAM_DIR}/web/extensions/DRM/stations.cjson
    ${UPSTREAM_DIR}/web/extensions/FAX/FAX_freq_menus.cjson
    ${UPSTREAM_DIR}/web/extensions/FSK/FSK_freq_menus.cjson
    ${UPSTREAM_DIR}/web/extensions/NAVTEX/NAVTEX_freq_menus.cjson
    ${UPSTREAM_DIR}/web/extensions/HFDL/systable.backup.cjson
)

set(FILES_EMBED_FILES ${FILES_EMBED_JS} ${FILES_EMBED_CSS} ${FILES_EMBED_HTML} ${FILES_EMBED_MISC})

LIST(FILTER FILES_EMBED_FILES EXCLUDE REGEX ".*\\.min\\.js(\\.gz)?$")
LIST(FILTER FILES_EMBED_FILES EXCLUDE REGEX ".*\\.min\\.css(\\.gz)?$")
LIST(FILTER FILES_EMBED_FILES EXCLUDE REGEX ".*\\.min\\.html(\\.gz)?$")
LIST(FILTER FILES_EMBED_FILES EXCLUDE REGEX ".*Makefile$")

foreach(file ${FILES_EMBED_FILES})
    # string(REPLACE "openwebrx/" "" target_path "${file}")
    # string(REPLACE "kiwi/gfx/" "gfx/" target_path "${target_path}")
    set(target_path ${file})

    get_filename_component(FOLDER ${target_path} DIRECTORY)
    file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/htdoc/${FOLDER}")

    LIST(APPEND FILES_EMBED_FILES_OUTPUT ${PROJECT_BINARY_DIR}/htdoc/${target_path})
    if(${file} MATCHES "\\.css$" AND NOT ${CMAKE_BUILD_TYPE} STREQUAL "Debug")
        add_custom_command(
            OUTPUT ${PROJECT_BINARY_DIR}/htdoc/${target_path}
            DEPENDS ${UPSTREAM_DIR}/web/${file}
            COMMAND ${MINIFY_COMMAND} --type css
                ${UPSTREAM_DIR}/web/${file} # Source file path
                -o ${PROJECT_BINARY_DIR}/htdoc/${target_path} # Destination path in build directory
            COMMENT "Minify CSS ${file} to ${target_path}"
        )
    elseif(${file} MATCHES "\\.js$" AND NOT ${CMAKE_BUILD_TYPE} STREQUAL "Debug")
        add_custom_command(
            OUTPUT ${PROJECT_BINARY_DIR}/htdoc/${target_path}
            DEPENDS ${UPSTREAM_DIR}/web/${file}
            COMMAND ${MINIFY_COMMAND} --type js
                ${UPSTREAM_DIR}/web/${file} # Source file path
                -o ${PROJECT_BINARY_DIR}/htdoc/${target_path} # Destination path in build directory
            COMMENT "Minify JS ${file} to ${target_path}"
        )
    elseif(${file} MATCHES "\\.html$" AND NOT ${CMAKE_BUILD_TYPE} STREQUAL "Debug")
        add_custom_command(
            OUTPUT ${PROJECT_BINARY_DIR}/htdoc/${target_path}
            DEPENDS ${UPSTREAM_DIR}/web/${file}
            COMMAND ${MINIFY_COMMAND} --type html
                ${UPSTREAM_DIR}/web/${file} # Source file path
                -o ${PROJECT_BINARY_DIR}/htdoc/${target_path} # Destination path in build directory
            COMMENT "Minify html ${file} to ${target_path}"
        )
    else()
        add_custom_command(
            OUTPUT ${PROJECT_BINARY_DIR}/htdoc/${target_path}
            DEPENDS ${UPSTREAM_DIR}/web/${file}
            COMMAND ${CMAKE_COMMAND} -E copy
                ${UPSTREAM_DIR}/web/${file} # Source file path
                ${PROJECT_BINARY_DIR}/htdoc/${target_path} # Destination path in build directory
            COMMENT "Copying ${file} to ${target_path}"
        )
    endif()
endforeach()

file(GLOB FILES_ALWAYS2 RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/kiwi/gfx/*.jpg
    ${UPSTREAM_DIR}/web/kiwi/gfx/*.png
    ${UPSTREAM_DIR}/web/kiwi/*.jpg
    ${UPSTREAM_DIR}/web/kiwi/*.png
    ${UPSTREAM_DIR}/web/openwebrx/gfx/*.jpg
    ${UPSTREAM_DIR}/web/openwebrx/gfx/*.png
    ${UPSTREAM_DIR}/web/openwebrx/icons/*.png
    ${UPSTREAM_DIR}/web/openwebrx/favicon.ico
    ${UPSTREAM_DIR}/web/openwebrx/gfx/font-expletus-sans/ExpletusSans-Medium.ttf
)

file(GLOB FILES_ALWAYS RELATIVE ${UPSTREAM_DIR}/web
    ${UPSTREAM_DIR}/web/pkgs/font-awesome/css/*
    ${UPSTREAM_DIR}/web/pkgs/font-awesome/fonts/*
    ${UPSTREAM_DIR}/web/pkgs/text-security/text-security-disc.eot
    ${UPSTREAM_DIR}/web/pkgs/text-security/text-security-disc.svg
    ${UPSTREAM_DIR}/web/pkgs/text-security/text-security-disc.ttf
    ${UPSTREAM_DIR}/web/pkgs/text-security/text-security-disc.woff
)

# Keep a complete, disk-backed copy of every asset the current server can serve.
# The embedded tables remain in use for now; the nginx migration will eventually
# use this tree instead of the embedded copies.
set(FILES_WEBROOT_ALWAYS ${FILES_ALWAYS} ${FILES_ALWAYS2})
foreach(file ${FILES_WEBROOT_ALWAYS})
    get_filename_component(FOLDER ${file} DIRECTORY)
    file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/htdoc/${FOLDER}")
    add_custom_command(
        OUTPUT "${PROJECT_BINARY_DIR}/htdoc/${file}"
        DEPENDS "${UPSTREAM_DIR}/web/${file}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${UPSTREAM_DIR}/web/${file}"
            "${PROJECT_BINARY_DIR}/htdoc/${file}"
        COMMENT "Copying web asset ${file} to htdoc"
    )
    list(APPEND FILES_WEBROOT_OUTPUT "${PROJECT_BINARY_DIR}/htdoc/${file}")
endforeach()
list(REMOVE_DUPLICATES FILES_WEBROOT_OUTPUT)
add_custom_target(webroot_target DEPENDS
    ${FILES_EMBED_FILES_OUTPUT} ${FILES_WEBROOT_OUTPUT}
)
add_dependencies(websdr.bin webroot_target)

list(SORT FILES_ALWAYS)
SET(FILES_ALWAYS_FULLPATH ${FILES_ALWAYS})
LIST(TRANSFORM FILES_ALWAYS_FULLPATH PREPEND ${UPSTREAM_DIR}/web/)
add_custom_command(
    COMMAND perl ${UPSTREAM_DIR}/web/mkdata.pl edata_always ${FILES_ALWAYS} > ${CMAKE_BINARY_DIR}/edata_always.cpp
    WORKING_DIRECTORY ${UPSTREAM_DIR}/web
    OUTPUT ${CMAKE_BINARY_DIR}/edata_always.cpp
    DEPENDS ${FILES_ALWAYS_FULLPATH}
    COMMENT "Add files into cpp"
)

list(SORT FILES_ALWAYS2)
SET(FILES_ALWAYS2_FULLPATH ${FILES_ALWAYS2})
LIST(TRANSFORM FILES_ALWAYS2_FULLPATH PREPEND ${UPSTREAM_DIR}/web/)
add_custom_command(
    COMMAND perl ${UPSTREAM_DIR}/web/mkdata.pl edata_always2 ${FILES_ALWAYS2} > ${CMAKE_BINARY_DIR}/edata_always2.cpp
    WORKING_DIRECTORY ${UPSTREAM_DIR}/web
    OUTPUT ${CMAKE_BINARY_DIR}/edata_always2.cpp
    DEPENDS ${FILES_ALWAYS2_FULLPATH}
    COMMENT "Add files into cpp"
)

list(SORT FILES_EMBED_FILES)
add_custom_command(
    COMMAND perl ${UPSTREAM_DIR}/web/mkdata.pl edata_embed ${FILES_EMBED_FILES} > ${CMAKE_BINARY_DIR}/edata_embed.cpp
    WORKING_DIRECTORY ${PROJECT_BINARY_DIR}/htdoc
    OUTPUT ${CMAKE_BINARY_DIR}/edata_embed.cpp
    DEPENDS ${FILES_EMBED_FILES_OUTPUT}
    COMMENT "Add files into cpp"
)

# generate configs
file(GLOB_RECURSE config_FILES RELATIVE ${UPSTREAM_DIR}/unix_env
    ${UPSTREAM_DIR}/unix_env/kiwi.config/*.*
)

foreach(file ${config_FILES})
    string(REPLACE "kiwi.config/" "config/" target_path "${file}")
    string(REPLACE "dist." "" target_path "${target_path}")
    LIST(APPEND FILES_CONFIG_OUTPUT ${PROJECT_BINARY_DIR}/${target_path})
    add_custom_command(
        COMMAND ${CMAKE_COMMAND} -E copy
            ${UPSTREAM_DIR}/unix_env/${file} # Source file path
            ${PROJECT_BINARY_DIR}/${target_path} # Destination path in build directory
        OUTPUT  ${PROJECT_BINARY_DIR}/${target_path}
        DEPENDS ${UPSTREAM_DIR}/unix_env/${file}
        COMMENT "Copying ${file} to build directory"
    )
endforeach()
add_custom_target(copy_config_target DEPENDS ${FILES_CONFIG_OUTPUT})

add_custom_command(
    COMMAND ${CMAKE_COMMAND} -E copy
        ${UPSTREAM_DIR}/extensions/DRM/FDK-AAC/lib/arm32/libfdk-aac.so.2.0.1
        ${PROJECT_BINARY_DIR}/libfdk-aac.so
    OUTPUT ${PROJECT_BINARY_DIR}/libfdk-aac.so
    COMMENT "Copying libfdk-aac.so to build directory"
)
add_custom_target(copy_libfdk_target DEPENDS ${PROJECT_BINARY_DIR}/libfdk-aac.so)

add_dependencies(websdr.bin copy_config_target)
add_dependencies(websdr.bin copy_libfdk_target)

# Function to download the file only if it's outdated or doesn't exist
function(download_if_needed url local_file)
    # Check if the local file exists
    if(EXISTS "${local_file}")
        # Get the local file's modification time
        file(TIMESTAMP "${local_file}" LOCAL_TIMESTAMP)
    else()
        # If it doesn't exist, set LOCAL_TIMESTAMP to a very old time
        set(LOCAL_TIMESTAMP 0)
    endif()

    # Fetch the remote file's modification time
    file(DOWNLOAD "${url}" "${local_file}.tmp" STATUS status)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "Failed to download file: ${status}")
    endif()

    file(TIMESTAMP "${local_file}.tmp" REMOTE_TIMESTAMP)

    # Compare timestamps
    if(REMOTE_TIMESTAMP GREATER LOCAL_TIMESTAMP)
        # Only rename if the remote file is newer
        file(RENAME "${local_file}.tmp" "${local_file}")
        message(STATUS "Downloaded new version of the file: ${local_file}")
    else()
        # Clean up the temporary file
        file(REMOVE "${local_file}.tmp")
        message(STATUS "Local file is up to date: ${local_file}")
    endif()
endfunction()

download_if_needed("http://www.eibispace.de/dx/sked-a26.csv" ${PROJECT_BINARY_DIR}/sked-current.csv)

# EiBi.h is generated by eibi_proc, which runs during the build. A cross build
# has to execute it on the build host, so in that case it is compiled with the
# host compiler rather than the cross one.
if(CMAKE_CROSSCOMPILING)
    set(EIBI_HOST_SRC ${PROJECT_BINARY_DIR}/eibi_proc_host)
    set(EIBI_HOST_BIN ${PROJECT_BINARY_DIR}/eibi_proc_host-build)
    file(MAKE_DIRECTORY ${EIBI_HOST_SRC})
    file(WRITE ${EIBI_HOST_SRC}/CMakeLists.txt
        "cmake_minimum_required(VERSION 3.13)\n"
        "project(eibi_proc_host CXX)\n"
        "set(CMAKE_CXX_STANDARD 11)\n"
        "add_executable(eibi_proc \"${UPSTREAM_DIR}/pkgs/EiBi/eibi_proc.cpp\")\n"
        "target_compile_definitions(eibi_proc PRIVATE _GNU_SOURCE)\n"
        "target_include_directories(eibi_proc PRIVATE ${KIWI_INCLUDE_DIRS})\n")
    ExternalProject_Add(eibi_proc_host
        SOURCE_DIR ${EIBI_HOST_SRC}
        BINARY_DIR ${EIBI_HOST_BIN}
        INSTALL_COMMAND ""
        CMAKE_CACHE_ARGS
            -DCMAKE_BUILD_TYPE:STRING=${CMAKE_BUILD_TYPE}
            -DCMAKE_C_COMPILER:FILEPATH=${KIWI_HOST_C}
            -DCMAKE_CXX_COMPILER:FILEPATH=${KIWI_HOST_CXX}
        BUILD_BYPRODUCTS ${EIBI_HOST_BIN}/eibi_proc
    )
    set(EIBI_PROC ${EIBI_HOST_BIN}/eibi_proc)
    set(EIBI_DEP eibi_proc_host)
else()
    add_executable(eibi_proc ${UPSTREAM_DIR}/pkgs/EiBi/eibi_proc.cpp)
    target_include_directories(eibi_proc PUBLIC ${KIWI_INCLUDE_DIRS})
    set(EIBI_PROC ${PROJECT_BINARY_DIR}/eibi_proc)
    set(EIBI_DEP eibi_proc)
endif()

add_custom_command(
    COMMAND ${EIBI_PROC} ${PROJECT_BINARY_DIR}/sked-current.csv ${PROJECT_BINARY_DIR}/EiBi.h
    WORKING_DIRECTORY ${UPSTREAM_DIR}
    OUTPUT ${PROJECT_BINARY_DIR}/EiBi.h
    DEPENDS ${PROJECT_BINARY_DIR}/sked-current.csv ${EIBI_DEP}
    COMMENT "Add files into cpp"
)
add_custom_target(eibi_gen_target DEPENDS ${PROJECT_BINARY_DIR}/EiBi.h)
add_dependencies(websdr.bin eibi_gen_target)

set(DEBUG_FILE "websdr.dbg")
set(TARGET_FILE "$<TARGET_FILE:websdr.bin>")

add_custom_command(
    TARGET websdr.bin POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} --only-keep-debug ${TARGET_FILE} ${DEBUG_FILE}
    COMMAND ${CMAKE_STRIP} ${TARGET_FILE}
    COMMAND ${CMAKE_OBJCOPY} --add-gnu-debuglink=${DEBUG_FILE} ${TARGET_FILE}
    COMMENT "Stripping binary and saving debug symbols"
)
