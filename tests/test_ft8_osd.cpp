// Round trip through the FT8 ordered-statistics decoder.
//
// osd_decode() sorts the 174 codeword positions by likelihood with qsort_r(),
// and the two widely used qsort_r() variants take the comparator and its
// argument in the opposite order. A swapped call cannot be caught by looking at
// the decode result alone: the sort is silently wrong, or the library calls
// through the argument as if it were the comparator and crashes.
#include "constants.h"
#include "crc.h"
#include "ldpc.h"
#include "osd.h"

#include <stdio.h>
#include <string.h>
#include "test_assert.h"

// a distinct magnitude per position, so that osd_decode() has to sort to find
// the 91 most trustworthy ones: the systematic bits 0..90 are all stronger than
// the 83 redundancy bits, but not in index order
static float magnitude(int at)
{
    return (at < FTX_LDPC_K) ? 900.0f + (at * 11) % FTX_LDPC_K
                             : 100.0f + (at * 13) % 700;
}

static unsigned lfsr = 0x5f3a9c17u;

static int next_bit()
{
    // a Galois LFSR, so every host sees the same payloads
    lfsr ^= lfsr >> 7;
    lfsr ^= lfsr << 9;
    lfsr ^= lfsr >> 13;

    return lfsr & 1;
}

// 91 bits of payload + CRC, in the one-bit-per-element form ldpc_encode() and
// osd_decode() use, with a CRC that ftx_check_crc() accepts
static void make_a91(uint8_t a91[FTX_LDPC_K])
{
    for (int i = 0; i < 77; i++) a91[i] = (uint8_t) next_bit();

    // the CRC is computed over the payload zero-extended from 77 to 82 bits
    for (int i = 77; i < 82; i++) a91[i] = 0;

    uint8_t crc[FTX_CRC_WIDTH];
    ftx_crc(a91, 82, crc);

    for (int i = 0; i < FTX_CRC_WIDTH; i++) a91[FTX_LDPC_K - FTX_CRC_WIDTH + i] = crc[i];

    REQUIRE(ftx_check_crc(a91));
}

int main()
{
    uint8_t a91[FTX_LDPC_K], codeword[FTX_LDPC_N], plain[FTX_LDPC_K];
    float ll[FTX_LDPC_N];

    for (int trial = 0; trial < 8; trial++)
    {
        make_a91(a91);
        ldpc_encode(a91, codeword);

        // the sign convention osd_decode() uses: a set bit has a positive
        // log-likelihood, and the magnitude says how much the decoder trusts it
        for (int i = 0; i < FTX_LDPC_N; i++)
            ll[i] = codeword[i] ? magnitude(i) : -magnitude(i);

        int depth = -1;
        REQUIRE(osd_decode(ll, 6, plain, &depth) == 1);
        REQUIRE(depth == 0);
        REQUIRE(memcmp(plain, a91, FTX_LDPC_K) == 0);
    }

    // a position reported with the opposite sign. osd_decode() tries single
    // bit flips over the last max_depth of the 91 positions it kept, and
    // reports the flip index, so for this fixture position 89 is the one it
    // finds at flip index 1.
    lfsr = 0x5f3a9c17u;
    make_a91(a91);
    ldpc_encode(a91, codeword);

    for (int i = 0; i < FTX_LDPC_N; i++) ll[i] = codeword[i] ? magnitude(i) : -magnitude(i);
    ll[89] = -ll[89];

    int depth = -1;
    REQUIRE(osd_decode(ll, 6, plain, &depth) == 1);
    REQUIRE(depth == 1);
    REQUIRE(memcmp(plain, a91, FTX_LDPC_K) == 0);

    // ... and 84 is one place earlier than that window, so it is not tried and
    // the codeword is rejected. Flipping it away is the whole extent of what
    // max_depth 6 can correct here.
    lfsr = 0x5f3a9c17u;
    make_a91(a91);
    ldpc_encode(a91, codeword);

    for (int i = 0; i < FTX_LDPC_N; i++) ll[i] = codeword[i] ? magnitude(i) : -magnitude(i);
    ll[84] = -ll[84];

    REQUIRE(osd_decode(ll, 6, plain, &depth) == 0);

    printf("ft8 osd: 8 clean decodes, 1 single-bit correction, 1 rejection\n");
    return 0;
}
