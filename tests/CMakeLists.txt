#
# Standalone tests, registered with CTest.
#
# Everything here compiles the receiver or extension sources on its own instead
# of linking websdr.bin, so the same tests can run on the ARM target
# (-DKIWI_TESTS=ON). native_mqtt, native_update and native_upload are the
# exception: they drive the browser-harness binary and are only added for a
# NATIVE_HARNESS build.
#

# keep the executables in the top build directory, where the documentation and
# the corpus scorer scripts expect them
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

add_executable(test_super_nr ${CMAKE_CURRENT_SOURCE_DIR}/test_super_nr.c
    "${UPSTREAM_DIR}/rx/super_nr/super_nr.c")
target_include_directories(test_super_nr PRIVATE
    "${UPSTREAM_DIR}/rx/super_nr" ${FFTW3_INCLUDE_DIRS})
target_compile_options(test_super_nr PRIVATE -fno-fast-math -ffp-contract=off)
target_link_libraries(test_super_nr PRIVATE libfftw3f.a m)
add_test(NAME super_nr COMMAND test_super_nr)

add_executable(test_super_nr_audio ${CMAKE_CURRENT_SOURCE_DIR}/test_super_nr_audio.cpp ${SUPER_NR_SOURCES})
target_include_directories(test_super_nr_audio PRIVATE
    "${UPSTREAM_DIR}/rx/super_nr" ${FFTW3_INCLUDE_DIRS})
target_compile_options(test_super_nr_audio PRIVATE -fno-fast-math -ffp-contract=off)
target_link_libraries(test_super_nr_audio PRIVATE libfftw3f.a m)
add_test(NAME super_nr_audio COMMAND test_super_nr_audio)
add_executable(test_airband_si5351
    ${CMAKE_CURRENT_SOURCE_DIR}/test_airband_si5351.cpp
    "${UPSTREAM_DIR}/si5351/si5351.cpp"
)
target_include_directories(test_airband_si5351 PRIVATE "${UPSTREAM_DIR}")
add_test(NAME airband_si5351 COMMAND test_airband_si5351)

# zynq/peri.cpp reaches the FPGA GPIO word with ioctl(); the test supplies a fake
# one that keeps the word, so the read/modify/write each peripheral performs can
# be checked without a receiver. si5351 and the CMSIS pid helper are the other
# things peri.cpp links against; everything else it needs is stubbed in the test.
add_executable(test_peri_gpio
    ${CMAKE_CURRENT_SOURCE_DIR}/test_peri_gpio.cpp
    "${UPSTREAM_DIR}/zynq/peri.cpp"
    "${UPSTREAM_DIR}/si5351/si5351.cpp"
    "${UPSTREAM_DIR}/si5351/i2c.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_pid_init_f32.cpp"
)
target_include_directories(test_peri_gpio PRIVATE ${KIWI_INCLUDE_DIRS})
# rx/CMSIS/arm_math.h takes its generic path only for KIWISDR builds
target_compile_definitions(test_peri_gpio PRIVATE KIWI KIWISDR)
add_test(NAME peri_gpio COMMAND test_peri_gpio)

# The RX sample clock anchor is in the HF bitstream only, and peri.cpp decides
# from the loaded signature once per process whether to ask the driver for it,
# so the VHF case (the default above) needs its own executable to be checked
# against an HF signature.
add_executable(test_peri_stamp_hf
    ${CMAKE_CURRENT_SOURCE_DIR}/test_peri_gpio.cpp
    "${UPSTREAM_DIR}/zynq/peri.cpp"
    "${UPSTREAM_DIR}/si5351/si5351.cpp"
    "${UPSTREAM_DIR}/si5351/i2c.cpp"
    "${UPSTREAM_DIR}/rx/CMSIS/arm_pid_init_f32.cpp"
)
target_include_directories(test_peri_stamp_hf PRIVATE ${KIWI_INCLUDE_DIRS})
target_compile_definitions(test_peri_stamp_hf PRIVATE KIWI KIWISDR PERI_SIGNATURE=0xAA56020C)
add_test(NAME peri_stamp_hf COMMAND test_peri_stamp_hf)

add_executable(test_audio_rate
    ${CMAKE_CURRENT_SOURCE_DIR}/test_audio_rate.cpp
    "${UPSTREAM_DIR}/init/audio_rate.cpp"
)
target_include_directories(test_audio_rate PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME audio_rate COMMAND test_audio_rate)

# The RX sample clock anchor the FPGA latches at a PPS edge is carried forward to
# each IQ block by pure counter arithmetic; the receiver's GPS timestamps are only
# as good as that. Checked without a receiver because every failure mode (a 32-bit
# tick wrap, an RX chain reset, a full DMA FIFO, a reader that fell behind the
# ring) is a counter relation rather than a hardware signal.
add_executable(test_sample_clock
    ${CMAKE_CURRENT_SOURCE_DIR}/test_sample_clock.cpp
    "${UPSTREAM_DIR}/init/sample_clock.cpp"
)
target_include_directories(test_sample_clock PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME sample_clock COMMAND test_sample_clock)

add_executable(test_port_check
    ${CMAKE_CURRENT_SOURCE_DIR}/test_port_check.cpp
    "${UPSTREAM_DIR}/net/port_check.cpp"
)
target_include_directories(test_port_check PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME port_check COMMAND test_port_check)

add_executable(test_proxy
    ${CMAKE_CURRENT_SOURCE_DIR}/test_proxy.cpp
    "${UPSTREAM_DIR}/net/proxy.cpp"
)
target_include_directories(test_proxy PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME proxy COMMAND test_proxy)

add_executable(test_transport_util
    ${CMAKE_CURRENT_SOURCE_DIR}/test_transport_util.cpp
    "${UPSTREAM_DIR}/web/transport_util.cpp"
)
target_include_directories(test_transport_util PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME transport_util COMMAND test_transport_util)

add_executable(test_duc ${CMAKE_CURRENT_SOURCE_DIR}/test_duc.cpp
    "${UPSTREAM_DIR}/init/duc.cpp")
target_include_directories(test_duc PRIVATE
    ${KIWI_INCLUDE_DIRS}
    "${UPSTREAM_DIR}/init")
target_compile_definitions(test_duc PRIVATE KIWI KIWISDR DIR_CFG="/root/config")
add_test(NAME duc COMMAND test_duc)

add_executable(test_upnp ${CMAKE_CURRENT_SOURCE_DIR}/test_upnp.cpp
    "${UPSTREAM_DIR}/net/upnp.cpp")
target_include_directories(test_upnp PRIVATE
    ${KIWI_INCLUDE_DIRS}
    "${UPSTREAM_DIR}/net")
add_test(NAME upnp COMMAND test_upnp)

add_executable(test_cfg_zero ${CMAKE_CURRENT_SOURCE_DIR}/test_cfg_zero.cpp
    "${UPSTREAM_DIR}/init/cfg.cpp"
    "${UPSTREAM_DIR}/init/jsmn_ext.cpp"
    "${UPSTREAM_DIR}/support/str.cpp"
    "${UPSTREAM_DIR}/web/transport_util.cpp")
target_include_directories(test_cfg_zero PRIVATE
    ${KIWI_INCLUDE_DIRS}
    "${UPSTREAM_DIR}/init"
    "${UPSTREAM_DIR}/pkgs/jsmn"
    "${UPSTREAM_DIR}/pkgs/sha256")
target_compile_definitions(test_cfg_zero PRIVATE
    KIWI KIWISDR
    DIR_CFG="/root/config"
    DIR_SAMPLES="/media/mmcblk0p1/config/samples"
    CFG_PREFIX=""
    BUILD_DIR="${PROJECT_BINARY_DIR}")
add_test(NAME cfg_zero COMMAND test_cfg_zero)

add_executable(test_timing_ticks
    ${CMAKE_CURRENT_SOURCE_DIR}/test_timing_ticks.cpp
    "${UPSTREAM_DIR}/support/timing.cpp"
)
target_include_directories(test_timing_ticks PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME timing_ticks COMMAND test_timing_ticks)

# the GPS stamp every sound-stream IQ packet carries (rx/iq_stamp.h): a TDoA
# consumer reads only these fields, so their wire contract is worth pinning
# the GPS second the receiver names on a sample (gps/gps_time.h): gpsd reports
# Unix seconds, the PPS edges fall on the GPS week, and a stamp measured on the
# wrong grid still looks perfectly spaced
add_executable(test_gps_time
    ${CMAKE_CURRENT_SOURCE_DIR}/test_gps_time.cpp
)
target_include_directories(test_gps_time PRIVATE "${UPSTREAM_DIR}")
add_test(NAME gps_time COMMAND test_gps_time)

# The indices the satellite tables of gps.cpp hand out: a slot of Sats[], which
# is also the column of gps_t's az/el tables, and the minute row those tables are
# filed under. Both used to be handed out one before or past the end of the array
# they index, and both are used again as indices by the caller.
add_executable(test_gps_sat_table
    ${CMAKE_CURRENT_SOURCE_DIR}/test_gps_sat_table.cpp
)
target_include_directories(test_gps_sat_table PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME gps_sat_table COMMAND test_gps_sat_table)

# What the GNSS uart itself counted (/proc/tty/driver/xuartps), which is the only
# witness that separates a module that has stopped driving its TX line from a
# serial link too slow to carry what the module emits. Both are invisible to
# every consumer that only asks the daemon for a solution, and both were seen on
# the bench in successive boots.
add_executable(test_gps_link
    ${CMAKE_CURRENT_SOURCE_DIR}/test_gps_link.cpp
)
target_include_directories(test_gps_link PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME gps_link COMMAND test_gps_link)

add_executable(test_iq_stamp
    ${CMAKE_CURRENT_SOURCE_DIR}/test_iq_stamp.cpp
)
# the offer rule in the same header reads the sample clock state (init/sample_clock.h)
target_include_directories(test_iq_stamp PRIVATE ${KIWI_INCLUDE_DIRS})
add_test(NAME iq_stamp COMMAND test_iq_stamp)

add_executable(test_fst4w_reporter ${CMAKE_CURRENT_SOURCE_DIR}/test_fst4w_reporter.cpp
    "${UPSTREAM_DIR}/extensions/FT8/FST4WReporter.cpp")
target_include_directories(test_fst4w_reporter PRIVATE
    "${UPSTREAM_DIR}/extensions/FT8" ${CURL_INCLUDE_DIRS})
target_link_libraries(test_fst4w_reporter PRIVATE ${CURL_LIBRARIES} pthread)
add_test(NAME fst4w_reporter COMMAND test_fst4w_reporter)

add_executable(test_ft8_osd
    ${CMAKE_CURRENT_SOURCE_DIR}/test_ft8_osd.cpp
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib/ft8/osd.c"
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib/ft8/ldpc.c"
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib/ft8/crc.c"
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib/ft8/constants.c"
)
target_include_directories(test_ft8_osd PRIVATE
    "${UPSTREAM_DIR}/extensions/FT8/ft8_lib/ft8")
add_test(NAME ft8_osd COMMAND test_ft8_osd)

add_executable(test_cw_skimmer_replay
    ${CMAKE_CURRENT_SOURCE_DIR}/test_cw_skimmer_replay.cpp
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
add_executable(test_nr_spectral ${CMAKE_CURRENT_SOURCE_DIR}/test_nr_spectral.cpp
    "${UPSTREAM_DIR}/rx/Teensy/NR_spectral.cpp")
target_include_directories(test_nr_spectral PRIVATE ${KIWI_INCLUDE_DIRS} ${FFTW3_INCLUDE_DIRS})
target_link_libraries(test_nr_spectral PRIVATE libfftw3f.a m)
add_test(NAME nr_spectral COMMAND test_nr_spectral)

add_executable(test_rx_dsp ${CMAKE_CURRENT_SOURCE_DIR}/test_rx_dsp.cpp
    "${UPSTREAM_DIR}/rx/CuteSDR/fir.cpp"
    "${UPSTREAM_DIR}/rx/CuteSDR/iir.cpp"
    "${UPSTREAM_DIR}/rx/kiwi/lms.cpp")
target_include_directories(test_rx_dsp PRIVATE ${KIWI_INCLUDE_DIRS} ${FFTW3_INCLUDE_DIRS})
add_test(NAME rx_dsp COMMAND test_rx_dsp)

# the generated file is in this target so the test sees the scripts the server
# would actually write: the table in update_release.cpp names one symbol per
# packaging/apkovl/etc/init.d file, and an empty or missing one is an update that
# writes a broken startup script onto a card
add_executable(test_update_release ${CMAKE_CURRENT_SOURCE_DIR}/test_update_release.cpp
    "${UPSTREAM_DIR}/net/update_release.cpp"
    "${UPSTREAM_DIR}/init/jsmn_ext.cpp"
    "${PROJECT_BINARY_DIR}/web888_apkovl_services.cpp")
target_include_directories(test_update_release PRIVATE
    "${UPSTREAM_DIR}"
    "${UPSTREAM_DIR}/net"
    "${UPSTREAM_DIR}/init"
    "${UPSTREAM_DIR}/pkgs/jsmn"
)
add_test(NAME update_release COMMAND test_update_release)

add_executable(test_wspr_codec
    ${CMAKE_CURRENT_SOURCE_DIR}/test_wspr_codec.cpp
    "${UPSTREAM_DIR}/extensions/wspr/wspr_message.cpp"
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

add_executable(test_bayes_hsmm
    ${CMAKE_CURRENT_SOURCE_DIR}/test_bayes_hsmm.cpp
)
target_include_directories(test_bayes_hsmm PRIVATE "${UPSTREAM_DIR}")

# an ARM build root does not necessarily have python3 or node, so the tests
# driven by an interpreter are skipped rather than failing the configure
find_program(PYTHON3_COMMAND NAMES python3)
if(PYTHON3_COMMAND)
    add_test(
        NAME cw_skimmer_stream_corpus
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_cw_skimmer_stream.py"
            --replay $<TARGET_FILE:test_cw_skimmer_replay>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
    )

    # single-carrier Bayesian decoder regression on the checked-in CW corpus
    add_test(
        NAME bayes_hsmm_corpus
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_bayes_hsmm_corpus.py"
            --decoder $<TARGET_FILE:test_bayes_hsmm>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
            --max-cer 0.05
    )
    # packaging/mkapk.py has to write the archive the way apk-tools reads it:
    # section layout, datahash over the compressed member, per-file checksums.
    # There is no apk on the build host, so this is what stands between a
    # packaging change and a receiver that comes back with no receiver.
    add_test(
        NAME package_format
        COMMAND ${PYTHON3_COMMAND} "${UPSTREAM_DIR}/tests/test_package_format.py"
    )
    set_tests_properties(package_format PROPERTIES
        WORKING_DIRECTORY "${UPSTREAM_DIR}")

    add_test(
        NAME bayes_hsmm_stream
        COMMAND ${PYTHON3_COMMAND}
            "${UPSTREAM_DIR}/tests/score_bayes_hsmm_corpus.py"
            --decoder $<TARGET_FILE:test_bayes_hsmm>
            --corpus "${UPSTREAM_DIR}/tests/fixtures/cw"
            --stream
            --max-cer 0.10
    )
endif()

find_program(NODE_COMMAND NAMES node)
if(NODE_COMMAND)
    # browser-independent unit tests of the JavaScript shipped to clients
    foreach(js_test test_ctc test_acars_parser test_extension_frequency_offsets
                      test_ft8_fst4w_test test_update_channel_check
                      test_port_check_status test_auto_nat_status
                      test_duc_status test_gps_iq_clock
                      test_tdoa_dsp test_tdoa_stamps test_tdoa_collect
                      test_tdoa_panel test_tdoa_ui
                      test_device_check_branches test_audio_buffer test_audio_fft)
        add_test(
            NAME js_${js_test}
            COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/${js_test}.js
        )
        set_tests_properties(js_${js_test} PROPERTIES
            WORKING_DIRECTORY "${UPSTREAM_DIR}")
    endforeach()
endif()

# The reference-recording check needs the TDoA project's IQ files, which are not
# in this repository. It runs wherever TDOA_IQ_DIR points at them -- ctest passes
# its own environment to the test -- and reports SKIP elsewhere, so it is
# registered unconditionally. tools/test-native-browser.sh fetches the pinned
# corpus with tools/get-tdoa-reference-iq.sh before CTest, which is what makes CI
# run it; `ctest -L reference` selects it on its own, and a SKIP means the corpus
# is missing rather than that the check passed.
if(NODE_COMMAND)
add_test(
    NAME js_test_tdoa_reference_iq
    COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/test_tdoa_reference_iq.js
)
set_tests_properties(js_test_tdoa_reference_iq PROPERTIES
    WORKING_DIRECTORY "${UPSTREAM_DIR}"
    LABELS "reference"
    SKIP_REGULAR_EXPRESSION "SKIP:")
endif()

# tests/test_gps_link_config.js runs tools/gps-link-config.sh, the program that
# puts the GNSS receiver and the PS uart on the same line speed, against
# tests/fake_atgm336h.py: a pty model of the CASIC module on /dev/ttyPS1 that
# knows the $PCAS01 baud enum, the $PCAS03 sentence mask, the byte budget of the
# speed it is set to, and that its speed setting is volatile. The bench receiver
# has driven no bytes at all since the 2026-12-31 session, so the model is what
# pins the order of the change -- discover, move the receiver before the uart,
# verify by listening again, roll back, and write down the speed that was last
# heard. It needs python3 with pty/termios and reports SKIP without them.
if(NODE_COMMAND)
add_test(
    NAME js_test_gps_link_config
    COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/test_gps_link_config.js
)
set_tests_properties(js_test_gps_link_config PROPERTIES
    WORKING_DIRECTORY "${UPSTREAM_DIR}"
    SKIP_REGULAR_EXPRESSION "SKIP:")
endif()

# tests/test_package_paths.js pins the install paths of the web888-server package
# (packaging/build-apk.sh) against the paths the server compiles in
# (DIR_BIN/ACARSDEC_BIN in CMakeLists.txt, the dumphfdl exec in
# extensions/HFDL/HFDL.cpp) and against the start scripts the package carries.
# The two sides only ever meet on a receiver, so a drift between them is a
# receiver that starts and cannot decode; this is what catches it without one.
if(NODE_COMMAND)
add_test(
    NAME js_test_package_paths
    COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/test_package_paths.js
)
set_tests_properties(js_test_package_paths PROPERTIES
    WORKING_DIRECTORY "${UPSTREAM_DIR}")
endif()

# The device check drives a physical receiver, so it is not part of the default
# suite: CI has nothing on the other end of the URL. Configure with
# -DKIWI_DEVICE_TESTS=ON and it joins the run, reachable as `ctest -L device`.
option(KIWI_DEVICE_TESTS "register the checks that need a real receiver" OFF)
if(KIWI_DEVICE_TESTS AND NODE_COMMAND)
    add_test(
        NAME device_receiver
        COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/receiver_device_check.js
    )
    set_tests_properties(device_receiver PROPERTIES
        WORKING_DIRECTORY "${UPSTREAM_DIR}"
        LABELS "device"
        TIMEOUT 600
        RUN_SERIAL TRUE)
endif()

if(NATIVE_HARNESS AND NODE_COMMAND)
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
    add_test(
        NAME native_upload
        COMMAND ${NODE_COMMAND} ${UPSTREAM_DIR}/tests/native_upload_test.js
            --binary $<TARGET_FILE:websdr.bin>
    )
    set_tests_properties(native_mqtt native_update native_upload PROPERTIES RUN_SERIAL TRUE)
    set_tests_properties(native_update native_upload PROPERTIES TIMEOUT 300)
endif()
