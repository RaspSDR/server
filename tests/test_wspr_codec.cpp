#include "wspr.h"

#include <stdio.h>
#include <string.h>

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

// base-27 callsign packing from the WSPR specification, implemented here
// independently of the decoder so that the two can be cross-checked
static int pack_call(const char* call, u4_t* call_28b)
{
    char c[6];
    int len = strlen(call);
    if (len > 6) return -1;

    for (int i = 0; i < 6 - len; i++) c[i] = ' ';
    for (int i = 0; i < len; i++) c[6 - len + i] = call[i];

    s4_t n;
    if (c[0] == ' ') n = 36;
    else if (c[0] >= '0' && c[0] <= '9') n = c[0] - '0';
    else if (c[0] >= 'A' && c[0] <= 'Z') n = c[0] - 'A' + 10;
    else return -1;

    n *= 36;
    if (c[1] == ' ') /* += 0 */;
    else if (c[1] >= '0' && c[1] <= '9') n += c[1] - '0';
    else if (c[1] >= 'A' && c[1] <= 'Z') n += c[1] - 'A' + 10;
    else return -1;

    n *= 10;
    if (c[2] >= '0' && c[2] <= '9') n += c[2] - '0';
    else return -1;

    for (int i = 3; i < 6; i++) {
        n *= 27;
        if (c[i] == ' ') /* += 0 */;
        else if (c[i] >= 'A' && c[i] <= 'Z') n += c[i] - 'A';
        else return -1;
    }

    if (n >= 262177560) return -1;
    *call_28b = n;
    return 0;
}

// pack the 28-bit call, 15-bit grid and 7-bit power fields into the 50 message bits
static void pack50(u4_t call_28b, u4_t grid_15b, u4_t pwr_7b, u1_t* d)
{
    u64_t stream = ((u64_t) call_28b << 28) | ((u64_t) grid_15b << 13) | ((u64_t) pwr_7b << 6);
    for (int i = 0; i < 7; i++) d[i] = (stream >> (48 - i * 8)) & 0xff;
}

static void test_call_round_trip()
{
    static const char* calls[] = {
        "K1ABC", "KI1ABC", "N7XYZ", "JA1ABC", "VK3XYZ", "G4ABC", "3A2ZZZ", "ZL2ABC"
    };

    for (unsigned c = 0; c < sizeof(calls) / sizeof(calls[0]); c++) {
        u4_t call_28b;
        REQUIRE(pack_call(calls[c], &call_28b) == 0);

        char call[LEN_CALL];
        REQUIRE(unpackcall(call_28b, call) == 1);
        REQUIRE(strcmp(call, calls[c]) == 0);
    }

    // pinned value for K1ABC, guarding both the symbol table and the field order
    u4_t k1abc;
    REQUIRE(pack_call("K1ABC", &k1abc) == 0);
    REQUIRE(k1abc == 259047992);

    // calls that do not fit the AANLLL shape, and values outside the 28-bit range, are rejected
    u4_t invalid;
    REQUIRE(pack_call("W1AW", &invalid) == -1);

    char call[LEN_CALL];
    REQUIRE(unpackcall(262177560, call) == 0);
    REQUIRE(call[0] == '\0');
}

static void test_unpack50()
{
    u4_t call_28b, grid_pwr_22b, grid_15b, pwr_7b;
    u1_t d[7];

    static const u4_t grids[] = { 0, 1, 32399, 12345 };
    static const u4_t pwrs[] = { 0, 1, 30, 126, 127 };

    for (unsigned g = 0; g < sizeof(grids) / sizeof(grids[0]); g++) {
        for (unsigned p = 0; p < sizeof(pwrs) / sizeof(pwrs[0]); p++) {
            pack50(259047992, grids[g], pwrs[p], d);
            unpack50(d, &call_28b, &grid_pwr_22b, &grid_15b, &pwr_7b);

            REQUIRE(call_28b == 259047992);
            REQUIRE(grid_15b == grids[g]);
            REQUIRE(pwr_7b == pwrs[p]);
            REQUIRE(grid_pwr_22b == (((grids[g] << 7) | pwrs[p])));
        }
    }

    // the 22-bit grid/power field straddles d[3]..d[6] with only 2 bits of d[6] used
    pack50(259047992, 32399, 127, d);
    REQUIRE((d[6] & 0x3f) == 0);
}

static void test_grid()
{
    static const char* alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

    for (u4_t grid_15b = 0; grid_15b < 32400; grid_15b++) {
        char grid[LEN_GRID];
        REQUIRE(unpackgrid(grid_15b, grid) == 1);
        REQUIRE(strlen(grid) == 4);

        // catches an index that runs off the end of the symbol table
        for (int i = 0; i < 4; i++)
            REQUIRE(strchr(alphabet, grid[i]) != NULL && grid[i] != ' ');
    }

    // same latitude, different longitude: the latitude characters must match
    char a[LEN_GRID], b[LEN_GRID];
    REQUIRE(unpackgrid(0, a) == 1);
    REQUIRE(unpackgrid(180, b) == 1);
    REQUIRE(a[1] == b[1] && a[3] == b[3]);

    char grid[LEN_GRID];
    REQUIRE(unpackgrid(32400, grid) == 0);
    REQUIRE(strcmp(grid, "XXXX") == 0);
    REQUIRE(unpackgrid(0x7fff, grid) == 0);
    REQUIRE(strcmp(grid, "XXXX") == 0);
}

static void test_prefix()
{
    char call[LEN_CALL];

    // one-character numeric and letter prefixes, and the two-digit range
    REQUIRE(unpackpfx(60005, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "K1ABC/5") == 0);

    REQUIRE(unpackpfx(60010, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "K1ABC/A") == 0);

    REQUIRE(unpackpfx(60036, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "K1ABC/10") == 0);

    REQUIRE(unpackpfx(60125, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "K1ABC/99") == 0);

    // out of range leaves the callsign untouched
    REQUIRE(unpackpfx(60126, strcpy(call, "K1ABC")) == 0);
    REQUIRE(strcmp(call, "K1ABC") == 0);

    // the caller passes grid_15b + 32768*(nadd-1), i.e. 0..97935. Only
    // < 60000 (prefix) and 60000..60125 (suffix) are decodable; everything
    // above 60125 must be rejected rather than truncated into a valid suffix.
    for (int32_t p = 0; p <= 97935; p++) {
        strcpy(call, "K1ABC");
        int expected = (p <= 60125);
        REQUIRE(unpackpfx(p, call) == expected);
        if (!expected) REQUIRE(strcmp(call, "K1ABC") == 0);
    }

    // 1 to 3 character prefixes are base-37 encoded, space is the 37th symbol
    REQUIRE(unpackpfx(10, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "00A/K1ABC") == 0);

    REQUIRE(unpackpfx(36, strcpy(call, "K1ABC")) == 1);
    REQUIRE(strcmp(call, "/K1ABC") == 0);

    // a full-length callsign plus the longest prefix must stay inside LEN_CALL
    REQUIRE(unpackpfx(10, strcpy(call, "KI1ABC")) == 1);
    REQUIRE(strlen(call) < LEN_CALL);
    REQUIRE(call[LEN_CALL - 1] == '\0');
}

int main()
{
    test_call_round_trip();
    test_unpack50();
    test_grid();
    test_prefix();

    puts("WSPR codec tests passed");
    return 0;
}
