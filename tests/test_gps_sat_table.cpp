/*
 The GPS page lists a row per satellite, and the number that picks the row is an
 index into three tables at once: the satellite slot table (Sats[]), and the
 azimuth and elevation columns of gps_t. The slot scan ran to the end of the table
 and stopped, and the entry was filled in at Sats[MAX_SATS] anyway because nothing
 distinguished "no free slot" from "the last slot" -- and that index was then
 handed to the caller to use again. One index over, the az/el row is the minute of
 the last timed solution, which is the -1 "not set yet" for every report an
 acquiring receiver makes, so those readings were filed one row before the array.

 Neither index can be reproduced from the receiver: the overflow needs more
 satellites in view than a bench can arrange, and the other needs the first
 reports before any fix. The rules are pinned here instead, over a small table
 with the same structure and a sentinel on each side of it.
*/

#include "gps/gps_.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>

// smaller than MAX_SATS so the full case is a loop rather than 156 registrations;
// the rule is the same at either size
#define N 8

// The sentinels are the point of the harness: writing outside the table used to
// happen silently, because the memory there is mapped and nothing downstream
// reads it back.
typedef struct {
    SATELLITE before;
    SATELLITE table[N];
    SATELLITE after;
} BOX;

static void box_reset(BOX* box) {
    // the state gps.cpp puts the table in at startup, and the state a free slot
    // is in: -1 for an int
    memset(box, 0xff, sizeof(*box));
}

static bool box_clean(const BOX* box) {
    return box->before.prn == SAT_SLOT_FREE && box->after.prn == SAT_SLOT_FREE;
}

int main() {
    printf("gps_sat: the indices the satellite tables hand out\n");

    BOX box;
    box_reset(&box);
    SATELLITE* table = box.table;

    // An empty table offers its first slot, and the same slot again once it names
    // this satellite: a satellite is registered once, not once per report.
    REQUIRE(gps_sat_claim(table, N, Navstar, 5) == 0);
    REQUIRE(gps_sat_claim(table, N, Navstar, 5) == 0);
    REQUIRE(table[0].prn == 5);
    REQUIRE(box_clean(&box));

    // The name the page shows is the constellation letter and the PRN.
    REQUIRE(strcmp(table[0].prn_s, "N5") == 0);
    REQUIRE(gps_sat_claim(table, N, GLONASS, 5) == 1);
    REQUIRE(strcmp(table[1].prn_s, "G5") == 0);

    // The same PRN under another constellation is a different satellite. PRNs
    // collide across constellations constantly: GLONASS numbers from 1 as well,
    // and its 5 is not the spacecraft Navstar calls 5.
    REQUIRE(table[1].prn == 5);
    REQUIRE(gps_sat_claim(table, N, BeiDou, 5) == 2);
    REQUIRE(strcmp(table[2].prn_s, "B5") == 0);

    // A freed slot is reused wherever it is, not only at the end: the table fills
    // from the front, so a scan that stopped at the first hole would report the
    // table full long before it is.
    box_reset(&box);
    for (int i = 0; i < N; i++)
        gps_sat_claim(table, N, Navstar, 100 + i);
    table[3].prn = SAT_SLOT_FREE;
    REQUIRE(gps_sat_claim(table, N, Navstar, 999) == 3);
    REQUIRE(table[3].prn == 999);

    // A full table answers that there is no slot, and writes nothing. This is the
    // defect. The old scan ran to MAX_SATS and stopped there, so the new
    // satellite was named at Sats[MAX_SATS]; the answer was returned as well, for
    // the caller to index the az/el columns with.
    box_reset(&box);
    for (int i = 0; i < N; i++)
        gps_sat_claim(table, N, Navstar, 100 + i);
    REQUIRE(gps_sat_claim(table, N, Navstar, 999) == SAT_SLOT_FREE);
    REQUIRE(box_clean(&box));
    REQUIRE(table[N - 1].prn == 100 + N - 1);

    // A constellation id this tree has no letter for is refused the same way,
    // before it can index the naming table past its end and put an arbitrary byte
    // in front of the PRN.
    REQUIRE(gps_sat_claim(table, N, SAT_TYPE_COUNT, 7) == SAT_SLOT_FREE); // NavIC/IRNSS
    REQUIRE(gps_sat_claim(table, N, SAT_TYPE_COUNT + 100, 7) == SAT_SLOT_FREE);
    REQUIRE(gps_sat_claim(table, N, -1, 7) == SAT_SLOT_FREE);
    REQUIRE(box_clean(&box));

    // and neither answer may be used as an index
    REQUIRE(!gps_sat_index_valid(SAT_SLOT_FREE, N));
    REQUIRE(!gps_sat_index_valid(N, N)); // what the old scan returned
    REQUIRE(gps_sat_index_valid(0, N));
    REQUIRE(gps_sat_index_valid(N - 1, N));

    // the constellation ids are asked, not cast: SAT_TYPE_COUNT is exactly how
    // many letters and PRN bases there are for
    REQUIRE(SAT_TYPE_COUNT == 7);
    REQUIRE(gps_sat_type_valid(0, SAT_TYPE_COUNT));
    REQUIRE(gps_sat_type_valid(SAT_TYPE_COUNT - 1, SAT_TYPE_COUNT));
    REQUIRE(!gps_sat_type_valid(SAT_TYPE_COUNT, SAT_TYPE_COUNT));
    REQUIRE(!gps_sat_type_valid(-1, SAT_TYPE_COUNT));
    REQUIRE(sizeof(sat_s) / sizeof(sat_s[0]) == sizeof(sat_base) / sizeof(sat_base[0]));

    // The az/el row is the minute a timed solution named, and -1 until there has
    // been one: a report with no fix carries no time, which is the ordinary state
    // of a receiver that is acquiring. az[-1] and el[-1] are not missing rows,
    // they are the last row of the table that sits in front, so the reading is
    // filed where nothing reads it back and a real row is overwritten.
    REQUIRE(!gps_azel_row_valid(-1, AZEL_NSAMP));
    REQUIRE(gps_azel_row_valid(0, AZEL_NSAMP));
    REQUIRE(gps_azel_row_valid(AZEL_NSAMP - 1, AZEL_NSAMP));
    REQUIRE(!gps_azel_row_valid(AZEL_NSAMP, AZEL_NSAMP));

    // the columns are as wide as the slot table, so one n is right for both
    REQUIRE(MAX_SATS == (int)(sizeof(((gps_t*)NULL)->az[0]) / sizeof(int)));

    printf("PASS gps_sat\n");
    return 0;
}
