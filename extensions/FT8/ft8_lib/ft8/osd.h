#ifndef _INCLUDE_OSD_H_
#define _INCLUDE_OSD_H_

#include <stdint.h>

#include "constants.h"

#ifdef __cplusplus
extern "C"
{
#endif

// codeword is 174 log-likelihoods.
// plain is a return value, 174 ints, to be 0 or 1.
// iters is how hard to try.
// ok == 87 means success.
int osd_decode(const float codeword[FTX_LDPC_N], int max_depth, uint8_t plain[FTX_LDPC_K], int* ok);

#ifdef __cplusplus
}
#endif

#endif // _INCLUDE_OSD_H_
