cmake_minimum_required(VERSION 3.13)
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

set(CMAKE_CXX_FLAGS "-Wall -fsingle-precision-constant -ffast-math -pthread")
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0")
set(CMAKE_CXX_FLAGS_RELEASE "-g -O3")

set(CMAKE_C_FLAGS "-Wall -fsingle-precision-constant -ffast-math")
set(CMAKE_C_FLAGS_DEBUG "-g -O0")
set(CMAKE_C_FLAGS_RELEASE "-g -O3")

set(PLATFORM_INC zynq)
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
    set(PLATFORM_FLAGS -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard  -mvectorize-with-neon-quad)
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

if (EMULATOR)
    pkg_check_modules(CONFIG REQUIRED libconfig++)
else()
    set(CONFIG_LIBRARIES "/usr/lib/libconfig++.a")
endif()

if(EMULATOR)
    find_library(CRYPT_LIBRARY crypt REQUIRED)
endif()

find_program(CCACHE_FOUND ccache)

if(CCACHE_FOUND)
    MESSAGE("CCache is Enabled")
    set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE ccache)
endif(CCACHE_FOUND)

if(ENABLE_HDFL)
    ## HFDL external depedency

    add_subdirectory(${UPSTREAM_DIR}/externals/dumphfdl)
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

if(${CMAKE_C_COMPILER} MATCHES "clang")
    set(EXT_DEFINITIONS USE_CONSOLEIO USE_KIWI HFDL)
else()
    set(EXT_DEFINITIONS USE_CONSOLEIO USE_KIWI __UINT64_FMTx__="lld" HFDL)
endif()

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
    "${UPSTREAM_DIR}/pkgs/mongoose/*.cpp"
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
    "."
    ${PLATFORM_INC}
    "gps"
    ${PROJECT_BINARY_DIR}
    "${UPSTREAM_DIR}/"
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
    "${UPSTREAM_DIR}/pkgs/mongoose"
    "${UPSTREAM_DIR}/pkgs/sha256"
    "${UPSTREAM_DIR}/pkgs/utf8/"
    "${UPSTREAM_DIR}/pkgs/mqtt-c/"
)

add_executable(websdr.bin ${KIWI_SRCS} ${EXT_SRCS}
    "${UPSTREAM_DIR}/rx/super_nr/super_nr.c"
    ${CMAKE_BINARY_DIR}/edata_always.cpp ${CMAKE_BINARY_DIR}/edata_always2.cpp ${CMAKE_BINARY_DIR}/edata_embed.cpp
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
    ${CONFIG_LIBRARIES}
    ${CURL_LIBRARIES}
    ${SSL_LIBRARIES}
)

if(EMULATOR)
    target_link_libraries(websdr.bin PRIVATE ${CRYPT_LIBRARY})
endif()

if(NATIVE_HARNESS)
    target_compile_definitions(websdr.bin PUBLIC NATIVE_HARNESS)

    enable_testing()
    add_executable(test_super_nr tests/test_super_nr.c
        "${UPSTREAM_DIR}/rx/super_nr/super_nr.c")
    target_include_directories(test_super_nr PRIVATE
        "${UPSTREAM_DIR}/rx/super_nr" ${FFTW3_INCLUDE_DIRS})
    target_compile_options(test_super_nr PRIVATE -fno-fast-math -ffp-contract=off)
    target_link_libraries(test_super_nr PRIVATE libfftw3f.a m)
    add_test(NAME super_nr COMMAND test_super_nr)

    add_executable(test_super_nr_audio tests/test_super_nr_audio.cpp ${SUPER_NR_SOURCES})
    target_include_directories(test_super_nr_audio PRIVATE
        "${UPSTREAM_DIR}/rx/super_nr" ${FFTW3_INCLUDE_DIRS})
    target_compile_options(test_super_nr_audio PRIVATE -fno-fast-math -ffp-contract=off)
    target_link_libraries(test_super_nr_audio PRIVATE libfftw3f.a m)
    add_test(NAME super_nr_audio COMMAND test_super_nr_audio)
    add_executable(test_airband_si5351
        tests/test_airband_si5351.cpp
        si5351/si5351.cpp
    )
    target_include_directories(test_airband_si5351 PRIVATE "${UPSTREAM_DIR}")
    add_test(NAME airband_si5351 COMMAND test_airband_si5351)

    add_executable(test_fst4w_reporter tests/test_fst4w_reporter.cpp
        extensions/FT8/FST4WReporter.cpp)
    target_include_directories(test_fst4w_reporter PRIVATE
        "${UPSTREAM_DIR}/extensions/FT8" ${CURL_INCLUDE_DIRS})
    target_link_libraries(test_fst4w_reporter PRIVATE ${CURL_LIBRARIES} pthread)
    add_test(NAME fst4w_reporter COMMAND test_fst4w_reporter)

    add_executable(test_cw_skimmer_replay
        tests/test_cw_skimmer_replay.cpp
    )
    target_include_directories(test_cw_skimmer_replay PRIVATE
        "${UPSTREAM_DIR}"
        ${FFTW3_INCLUDE_DIRS}
    )
    target_link_libraries(test_cw_skimmer_replay PRIVATE libfftw3f.a)
    add_test(
        NAME cw_skimmer_replay
        COMMAND test_cw_skimmer_replay
            "${UPSTREAM_DIR}/unix_env/kiwi.config/samples/CW.test.au"
    )
    add_executable(test_nr_spectral tests/test_nr_spectral.cpp
        "${UPSTREAM_DIR}/rx/Teensy/NR_spectral.cpp")
    target_include_directories(test_nr_spectral PRIVATE ${KIWI_INCLUDE_DIRS} ${FFTW3_INCLUDE_DIRS})
    target_link_libraries(test_nr_spectral PRIVATE libfftw3f.a m)
    add_test(NAME nr_spectral COMMAND test_nr_spectral)

    add_executable(test_rx_dsp tests/test_rx_dsp.cpp
        "${UPSTREAM_DIR}/rx/CuteSDR/fir.cpp"
        "${UPSTREAM_DIR}/rx/CuteSDR/iir.cpp"
        "${UPSTREAM_DIR}/rx/kiwi/lms.cpp")
    target_include_directories(test_rx_dsp PRIVATE ${KIWI_INCLUDE_DIRS} ${FFTW3_INCLUDE_DIRS})
    add_test(NAME rx_dsp COMMAND test_rx_dsp)

    add_executable(test_update_release tests/test_update_release.cpp
        "${UPSTREAM_DIR}/net/update_release.cpp"
        "${UPSTREAM_DIR}/init/jsmn_ext.cpp")
    target_include_directories(test_update_release PRIVATE
        "${UPSTREAM_DIR}"
        "${UPSTREAM_DIR}/net"
        "${UPSTREAM_DIR}/init"
        "${UPSTREAM_DIR}/pkgs/jsmn"
    )
    add_test(NAME update_release COMMAND test_update_release)

    add_executable(test_wspr_codec
        tests/test_wspr_codec.cpp
        extensions/wspr/wspr_message.cpp
    )
    target_include_directories(test_wspr_codec PRIVATE
        "${UPSTREAM_DIR}"
        "${UPSTREAM_DIR}/zynq"
        "${UPSTREAM_DIR}/support"
        "${UPSTREAM_DIR}/init"
        "${UPSTREAM_DIR}/rx"
        "${UPSTREAM_DIR}/rx/CuteSDR"
        "${UPSTREAM_DIR}/net"
        "${UPSTREAM_DIR}/extensions"
        "${UPSTREAM_DIR}/extensions/wspr"
        "${UPSTREAM_DIR}/pkgs/jsmn"
    )
    add_test(NAME wspr_codec COMMAND test_wspr_codec)

    find_program(PYTHON3_COMMAND NAMES python3 REQUIRED)
    add_test(
        NAME cw_skimmer_stream_corpus
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_cw_skimmer_stream.py"
            --replay $<TARGET_FILE:test_cw_skimmer_replay>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
    )

    add_executable(test_bayes_hsmm
        tests/test_bayes_hsmm.cpp
    )
    target_include_directories(test_bayes_hsmm PRIVATE "${UPSTREAM_DIR}")

    # single-carrier Bayesian decoder regression on the checked-in CW corpus
    add_test(
        NAME bayes_hsmm_corpus
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_bayes_hsmm_corpus.py"
            --decoder $<TARGET_FILE:test_bayes_hsmm>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
            --max-cer 0.05
    )
    add_test(
        NAME bayes_hsmm_stream
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_bayes_hsmm_corpus.py"
            --decoder $<TARGET_FILE:test_bayes_hsmm>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
            --stream
            --max-cer 0.10
    )

    find_program(NODE_COMMAND NAMES node REQUIRED)

    # browser-independent unit tests of the JavaScript shipped to clients
    foreach(js_test test_ctc test_acars_parser test_extension_frequency_offsets test_ft8_fst4w_test)
        add_test(
            NAME js_${js_test}
            COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/${js_test}.js
        )
        set_tests_properties(js_${js_test} PROPERTIES
            WORKING_DIRECTORY "${UPSTREAM_DIR}")
    endforeach()
    add_test(
        NAME native_mqtt
        COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/native_mqtt_test.js
            --binary $<TARGET_FILE:websdr.bin>
    )
    add_test(
        NAME native_update
        COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/native_update_test.js
            --binary $<TARGET_FILE:websdr.bin>
    )
    set_tests_properties(native_mqtt native_update PROPERTIES RUN_SERIAL TRUE)
    set_tests_properties(native_update PROPERTIES TIMEOUT 300)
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
else()
    set(RUNTIME_CFG_DIR "/root/config")
    set(RUNTIME_SAMPLES_DIR "/media/mmcblk0p1/config/samples")
endif()

# Generate a version file based on year and month day
file(WRITE ${PROJECT_BINARY_DIR}/version.h
    "#pragma once\n"
    "#define VERSION_MAJ ${CURRENT_YEAR}\n"
    "#define VERSION_MIN ${CURRENT_MONTH_DAY}\n"
)

target_compile_definitions(websdr.bin PUBLIC
    KIWI KIWISDR
    DIR_CFG="${RUNTIME_CFG_DIR}"
    DIR_SAMPLES="${RUNTIME_SAMPLES_DIR}"
    CFG_PREFIX=""
    DIR_DATA=STRINGIFY\(${DIR_DATA}\)
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    COMPILE_HOST="${_host_name}"
    MONGOOSE_USE_EXTRA_HTTP_HEADERS="Access-Control-Allow-Origin: *"
    EDATA_EMBED

    ${PLATFORM_DEFINES}

    # Enable SSL
    USE_SSL

    # for extensions
    DRM HAVE_DLFCN_H HAVE_MEMORY_H HAVE_STDINT_H HAVE_STDLIB_H HAVE_STRINGS_H
    HAVE_STRING_H STDC_HEADERS HAVE_INTTYPES_H HAVE_SYS_STAT_H
    HAVE_SYS_TYPES_H HAVE_UNISTD_H HAVE_LIBZ
    HAVE_LIBFDK_AAC HAVE_USAC
    HFDL AIS
)

if(ENABLE_ACARS)
    if(NATIVE_HARNESS)
        set(ACARSDEC_RUNTIME_BIN "${PROJECT_BINARY_DIR}/acarsdec")
    else()
        set(ACARSDEC_RUNTIME_BIN "/media/mmcblk0p1/acarsdec")
    endif()

    target_compile_definitions(websdr.bin PUBLIC
        ACARS
        ACARSDEC_BIN="${ACARSDEC_RUNTIME_BIN}"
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
    ${UPSTREAM_DIR}/web/kiwi/mfg.html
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

add_executable(eibi_proc ${UPSTREAM_DIR}/pkgs/EiBi/eibi_proc.cpp)
target_include_directories(eibi_proc PUBLIC ${KIWI_INCLUDE_DIRS})

add_custom_command(
    COMMAND ${PROJECT_BINARY_DIR}/eibi_proc ${PROJECT_BINARY_DIR}/sked-current.csv ${PROJECT_BINARY_DIR}/EiBi.h
    WORKING_DIRECTORY ${UPSTREAM_DIR}
    OUTPUT ${PROJECT_BINARY_DIR}/EiBi.h
    DEPENDS ${PROJECT_BINARY_DIR}/sked-current.csv eibi_proc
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
