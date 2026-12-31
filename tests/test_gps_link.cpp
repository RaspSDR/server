/*
 What the GNSS serial link is doing has to be reportable while gpsd holds the
 port, because taking the port to look at it is what breaks the thing being
 diagnosed (AGENTS.md). The kernel keeps the count: /proc/tty/driver/xuartps
 says how many bytes the uart received, and that is the only witness that
 separates "the module is not driving its TX line" from "the link cannot carry
 what the module emits" -- both of which look identical to every consumer that
 asks the daemon for a solution.

 The two bodies of text below are verbatim from web-888. The first is the dead
 module: rx:0 on ttyPS1 while tx advances because gpsd is writing to it, read
 five minutes into a boot in which the module never spoke, and corroborated by a
 direct read of /dev/ttyPS1 with gpsd stopped returning nothing either. The
 second is the same port at power-on in a boot where it did answer: 10190 bytes
 in about 11 s, which is the 9600-baud saturation of TODO T37 -- 960 B/s is all
 an 8N1 9600 link can carry, and that is the number any change to the configured
 rate has to be measured against.

 Pinned here: reading the right port (port 0 is the console, and reporting the
 operator's typing as the state of the GPS link would be worse than reporting
 nothing), never guessing when the counters are absent, dividing the byte
 difference by the interval that actually passed rather than by an assumed
 second, re-baselining rather than reporting negative traffic when the counter
 goes backwards, and the four words the link can be in.

 And the speed the link runs at, which is not a detail of the byte count but the
number it divides by. The image puts the link at whatever speed the module was just
heard at, so a reader holding only the bytes has to guess, and the guess it will
make is 9600 -- the speed the image used to be fixed at.
*/

#include "gps/gps_link.h"
#include "test_assert.h"

#include <string.h>

// web-888, 2026-12-31, module silent since power-on, gpsd holding the port
static const char* DEAD_MODULE =
    "serinfo:1.0 driver revision:\n"
    "0: uart:xuartps mmio:0xE0000000 irq:26 tx:17366 rx:0 RTS|CTS|DTR|DSR|CD\n"
    "1: uart:xuartps mmio:0xE0001000 irq:27 tx:69757 rx:0 RTS|CTS|DTR|DSR|CD\n";

// the same board at power-on in a boot where the module did answer
static const char* ANSWERING =
    "serinfo:1.0 driver revision:\n"
    "0: uart:xuartps mmio:0xE0000000 irq:26 tx:209 rx:0 RTS|CTS|DTR|DSR|CD\n"
    "1: uart:xuartps mmio:0xE0001000 irq:27 tx:1590 rx:10190 RTS|CTS|DTR|DSR|CD\n";

// /etc/conf.d/gpsd-rate exactly as the bench left it on 2026-12-31, after the
// boot-time probe heard the module at 115200. The image's gpsd start script
// sources this into -s, and the server reads the same file, so the published byte
// rate and the published denominator cannot disagree.
static const char* RATE_FILE =
    "# written by gps-link-config.sh at boot; the rate below is the\n"
    "# speed the receiver answered NMEA at, not a configured guess.\n"
    "# reason: heard at 115200\n"
    "GPSD_BAUD=115200\n";

static void expect_state(const gps_link_t& link, const char* word) {
    // by value, not by pointer: the words go into /status and into the GPS page's
    // colour choice, and a reader compares them as text
    REQUIRE(0 == strcmp(gps_link_state_name(&link), word));
}

static void expect_not_state(const gps_link_t& link, const char* word) {
    REQUIRE(0 != strcmp(gps_link_state_name(&link), word));
}

static void expect_counters(const char* text, int port, int found, long long rx, long long tx) {
    // a sentinel in both, so a partial write on a failed parse is visible
    long long got_rx = -12345, got_tx = -12345;
    int ok = gps_link_parse(text, port, &got_rx, &got_tx);

    REQUIRE((ok != 0) == found);
    if (!found) {
        REQUIRE(got_rx == -12345 && got_tx == -12345);
        return;
    }
    REQUIRE(got_rx == rx && got_tx == tx);
}

int main() {

// the port the image configures the receiver on, and not the console
REQUIRE(GPS_LINK_PORT == 1);

expect_counters(DEAD_MODULE, 1, 1, 0, 69757);
expect_counters(DEAD_MODULE, 0, 1, 0, 17366);

// the two ports are distinguishable by their counters, which is what the assert
// above is really checking: both read rx:0, so a parser that landed on the
// wrong line would still look right about the received bytes
expect_counters(ANSWERING, 1, 1, 10190, 1590);

// no line for that port at all
expect_counters(DEAD_MODULE, 2, 0, 0, 0);
expect_counters(DEAD_MODULE, -1, 0, 0, 0);

// the header line, and nothing else
expect_counters("serinfo:1.0 driver revision:\n", 1, 0, 0, 0);

// a line for the port with no counters on it: not answered from the next port's
expect_counters("1: uart:xuartps mmio:0xE0001000 irq:27 RTS|CTS|DTR|DSR|CD\n"
                "0: uart:xuartps mmio:0xE0000000 irq:26 tx:1 rx:2\n",
                1, 0, 0, 0);

// nothing to read
expect_counters(NULL, 1, 0, 0, 0);
expect_counters("", 1, 0, 0, 0);

// a driver that puts the counters in the other order, and a last line with no
// trailing newline
expect_counters("1: uart:xuartps mmio:0xE0001000 irq:27 rx:44 tx:99", 1, 1, 44, 99);

// counters that are not numbers
expect_counters("1: uart:xuartps tx:? rx:?\n", 1, 0, 0, 0);

// ---------------------------------------------------------------- the ceiling
// 8N1: a start bit, eight data bits, a stop bit. This is the arithmetic T37 is
// judged by, so it is stated once here rather than being written into a message.
REQUIRE(gps_link_ceiling(9600) == 960.0);
REQUIRE(gps_link_ceiling(115200) == 11520.0);

// The A/B that made the denominator necessary, measured on the bench minutes
// apart with the module emitting the same sentences: 2230 bytes in a 5 s window
// with the module at 9600, 2286 with it at 115200, both 60 checksummed sentences.
// One link and one load, read as 46 % of the first port and 3 % of the second.
double loaded_9600 = 2230.0 / 5.0, loaded_115200 = 2286.0 / 5.0;
REQUIRE(loaded_9600 / gps_link_ceiling(9600) > 0.45);
REQUIRE(loaded_115200 / gps_link_ceiling(115200) < 0.04);

// ------------------------------------------------------------ the denominator
REQUIRE(gps_link_parse_baud(RATE_FILE) == 115200);
REQUIRE(gps_link_parse_baud(NULL) == 0);
REQUIRE(gps_link_parse_baud("") == 0);

// a file with nothing usable in it is 0, which /status publishes as "none";
// falling back to 9600 here would be the assumption this field exists to remove
REQUIRE(gps_link_parse_baud("# nothing but the header\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_OPTIONS=\"-p -n\"\n") == 0);

// the header of that file names the key in prose, and /etc/conf.d/gpsd keeps a
// GPSD_BAUD_DEFAULT: neither is the assignment, so only a line starting with the
// key counts
REQUIRE(gps_link_parse_baud("# GPSD_BAUD=4800\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD_DEFAULT=9600\n") == 0);
REQUIRE(gps_link_parse_baud("export GPSD_BAUD_DEFAULT=9600\n") == 0);

// a value has to be a bare number in a serial-line range: something else means
// this is not a speed to divide by
REQUIRE(gps_link_parse_baud("GPSD_BAUD=\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=fast\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=9600 # the old default\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=9600extra\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=0\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=99\n") == 0);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=10000000\n") == 0);

// hand-edited on the target, or copied off a Windows box: leading blanks and CRLF
// still name the speed, and so does a last line with no newline
REQUIRE(gps_link_parse_baud("   GPSD_BAUD=57600\n") == 57600);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=38400\r\n") == 38400);
REQUIRE(gps_link_parse_baud("GPSD_BAUD=19200") == 19200);

// ---------------------------------------------------------------- the tracker
gps_link_t link;
gps_link_init(&link);

// the speed is not part of the counter's lifetime: it is read once, so a link that
// cannot be observed still has one
REQUIRE(link.baud == 0);
link.baud = gps_link_parse_baud(RATE_FILE);
gps_link_update(&link, 0, 69757, 1.0);
gps_link_unseen(&link);
expect_state(link, GPS_LINK_NO_COUNTER);
REQUIRE(link.baud == 115200);

// nothing has been read, which is not the same as nothing arriving
gps_link_init(&link);
REQUIRE(link.rx_bytes == -1 && link.rx_rate < 0.0);
expect_state(link, GPS_LINK_NO_COUNTER);

// the first read of the dead bench: the cumulative count says the module was
// never heard this boot, but there is no interval yet to call it silent
gps_link_update(&link, 0, 69757, 1.0);
REQUIRE(link.rx_bytes == 0);
REQUIRE(link.rx_rate < 0.0);
expect_state(link, GPS_LINK_MEASURING);

// now intervals: no movement, and it takes GPS_LINK_SILENT_READS of them before
// the link is called silent
// and a reading of no bytes is never called active, however short the run of
// them: it has not shown the link dead yet, but it has not shown it alive either
for (int i = 0; i < GPS_LINK_SILENT_READS - 1; i++) {
    gps_link_update(&link, 0, 69757, 1.0);
    expect_state(link, GPS_LINK_MEASURING);
    REQUIRE(link.rx_rate == 0.0);
}

gps_link_update(&link, 0, 69757, 1.0);
REQUIRE(link.stalled == GPS_LINK_SILENT_READS);
expect_state(link, GPS_LINK_SILENT);

// one received byte clears it: the link is alive even at a trickle
gps_link_update(&link, 1, 69757, 1.0);
REQUIRE(link.stalled == 0);
expect_state(link, GPS_LINK_ACTIVE);

// the saturated power-on: 10190 bytes measured over the ~10.9 s that first boot
// took to get them, which is within 5 % of the whole of a 9600 link
gps_link_init(&link);
gps_link_update(&link, 100, 1590, 1.0);
gps_link_update(&link, 10190, 1590, 10.9);
double rate = link.rx_rate;
REQUIRE(rate > 900.0 && rate < 960.0);
REQUIRE(rate / gps_link_ceiling(9600) > 0.95);
expect_state(link, GPS_LINK_ACTIVE);

// the interval is measured, not assumed: the same bytes over half the time is
// twice the rate, because a task that was delayed must not report the bytes it
// had time to receive as a slower link
gps_link_init(&link);
gps_link_update(&link, 100, 0, 1.0);
gps_link_update(&link, 200, 0, 1.0);
REQUIRE(link.rx_rate == 100.0);
gps_link_update(&link, 300, 0, 0.5);
REQUIRE(link.rx_rate == 200.0);

// an interval of no time cannot produce a rate at all
gps_link_update(&link, 400, 0, 0.0);
REQUIRE(link.rx_rate < 0.0);
gps_link_update(&link, 500, 0, -3.0);
REQUIRE(link.rx_rate < 0.0);

// a counter that goes backwards is the driver being reloaded or the board having
// rebooted into a fresh count, not negative traffic
gps_link_init(&link);
gps_link_update(&link, 5000, 0, 1.0);
gps_link_update(&link, 4000, 0, 1.0);
REQUIRE(link.rx_rate < 0.0);
REQUIRE(link.rx_bytes == 4000);
REQUIRE(link.stalled == 0);
gps_link_update(&link, 4100, 0, 1.0);
REQUIRE(link.rx_rate == 100.0);

// a read that failed says the link could not be observed, and does not age the
// silence counter of a link that was observed
gps_link_update(&link, 4100, 0, 1.0);
gps_link_update(&link, 4100, 0, 1.0);
REQUIRE(link.stalled == 2);
gps_link_unseen(&link);
expect_state(link, GPS_LINK_NO_COUNTER);
gps_link_update(&link, 7, 0, 1.0);
REQUIRE(link.stalled == 0);

// the words have to stay distinguishable in /status and on the GPS page
expect_state(link, GPS_LINK_MEASURING);
REQUIRE(DEAD_MODULE != NULL);
expect_not_state(link, GPS_LINK_NO_COUNTER);

    printf("gps serial link counter tests passed\n");
    return 0;
}
