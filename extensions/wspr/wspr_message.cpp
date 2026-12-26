/*
 The WSPR message codec (162-bit message -> callsign, grid, power).
 Split out of wspr_util.cpp so the codec can be unit tested without the
 receiver runtime. Functions here are pure and have no runtime dependencies.
*/

#include "types.h"
#include "wspr.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

// call_28b bits 27-0 = first 28 bits of *d (big-endian)
// ......d0 ......d1 ......d2 ......d3
// 22222222 11111111 11000000 0000....
// 76543210 98765432 10987654 3210....

// grid_pwr_22b bits 21-0 = 22 subsequent bits
// ......d3 ......d4 ......d5 ......d6
// ....2211 11111111 00000000 00......
// ....1098 76543210 98765432 10......
//     gggg gggggggg gggppppp pp		g: 15-bit grid, p: 7-bit pwr

// grid_pwr_22b
// dddd dddddddd dddddddd dd
// 3333 44444444 55555555 66
// 2211 11111111 00000000 00
// 1098 76543210 98765432 10
//    +        +        +  +  d[6] >> 6
//    +        +        +---  d[5] << 2
//    +        +------------  d[4] << 10
//    +---------------------  (d[3] & 0xf) << 18
// gggg gggggggg ggg          >> 7
//                  ppppp pp  & 0x7f

void unpack50(u1_t *d, u4_t *call_28b, u4_t *grid_pwr_22b, u4_t *grid_15b, u4_t *pwr_7b)
{
    *call_28b = (d[0]<<20) | (d[1]<<12) | (d[2]<<4) | (d[3]>>4);
    *grid_pwr_22b = ((d[3]&0xf)<<18) | (d[4]<<10) | (d[5]<<2) | (d[6]>>6);  // yes, d[6] >> 6!
	*grid_15b = *grid_pwr_22b >> 7;
	*pwr_7b = *grid_pwr_22b & 0x7f;
    wspr_gprintf("unpack50 %d|%d|%d|%d 0x%08x\n", d[0], d[1], d[2], d[3], *call_28b);
}

static const char *c = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ ";		// 37 characters

// The "call" arguments of the unpack* functions are always LEN_CALL buffers (see wspr.h).
// Append at most n characters of src, stopping at its terminator, and never write past that buffer.
static void cat_call(char *call, const char *src, int n)
{
    int used = strlen(call);
    int room = LEN_CALL - 1 - used;

    if (room <= 0)
        return;

    if (n > room)
        n = room;

    int len = 0;
    while (len < n && src[len] != '\0')
        len++;

    memcpy(&call[used], src, len);
    call[used + len] = '\0';
}

// valid call: AANLLL, A = alpha-numeric, N = numeric, L = letter or space
int unpackcall(u4_t call_28b, char *call)
{
    int i;
    char tmp[7];
    
    memset(call, 0, LEN_CALL);
    
    if (call_28b < 262177560) {		// = 37*36*10*27*27*27 = 0xfa08318 (28-bits)
        tmp[5] = c[call_28b%27+10];	// letter, space
        call_28b /= 27;
        tmp[4] = c[call_28b%27+10];	// letter, space
        call_28b /= 27;
        tmp[3] = c[call_28b%27+10];	// letter, space
        call_28b /= 27;
        tmp[2] = c[call_28b%10];	// number
        call_28b /= 10;
        tmp[1] = c[call_28b%36];	// letter, number
        call_28b /= 36;
        tmp[0] = c[call_28b];		// letter, number, space
        tmp[6] = '\0';

		// remove leading whitespace
        for (i=0; i<5; i++) {
            if (tmp[i] != ' ')
                break;
        }
        char *first = &tmp[i];
        for (i=0; i<6; i++) {
            char ch = first[i];
            call[i] = (ch == '\0')? ' ' : ch;
        }
        call[6] = '\0';
        
		// remove trailing whitespace
        for (i=0; i<6; i++) {
            if (call[i] == ' ') {
                call[i] = '\0';
            }
        }
    } else {
    	return 0;
    }
    return 1;
}

int unpackgrid(u4_t grid_15b, char *grid)
{
    int dlat, dlong;
    
    memset(grid, 0, LEN_GRID);

    if (grid_15b < 32400) {		// = 0x7e90 (15-bits)
        dlat = (grid_15b%180)-90;
        dlong = (grid_15b/180)*2 - 180 + 2;
        if (dlong < -180)
            dlong = dlong+360;
        if (dlong > 180)
            dlong = dlong+360;
        int nlong = 60.0*(180.0-dlong)/5.0;
        int n1 = nlong/240;
        int n2 = (nlong - 240*n1)/24;
        //int n3 = nlong -40*n1 - 24*n2;
        grid[0] = c[10+n1];
        grid[2] = c[n2];

        int nlat = 60.0*(dlat+90)/2.5;
        n1 = nlat/240;
        n2 = (nlat-240*n1)/24;
        //n3 = nlong - 240*n1 - 24*n2;
        grid[1] = c[10+n1];
        grid[3] = c[n2];
    } else {
        strcpy(grid,"XXXX");
        return 0;
    }
    return 1;
}

int unpackpfx(int32_t nprefix, char *call)
{
    char pfx[4]={'\0'}, tmpcall[7];
    int i;
    // nprefix reaches 97935 at the caller, so nc must stay wider than char:
    // a truncated nc aliases values above 60125 back into the valid suffix range.
    int32_t nc, n;
    
    strcpy(tmpcall,call);
    if( nprefix < 60000 ) {		// < 0xea60
        // add a prefix of 1 to 3 characters
        n=nprefix;
        for (i=2; i>=0; i--) {
            nc = n%37;		// letter, number, space
            if( (nc >= 0) & (nc <= 9) ) {
                pfx[i] = nc + '0';
            }
            else if( (nc >= 10) & (nc <= 35) ) {
                pfx[i] = nc-10 + 'A';
            }
            else {
                pfx[i] = ' ';
            }
            n = n/37;
        }

        char * p = strrchr(pfx,' ');
        strcpy(call, p ? p + 1 : pfx);
        cat_call(call,"/",1);
        cat_call(call,tmpcall,6);
        
    } else {
        // add a suffix of 1 or 2 characters
        nc=nprefix-60000;
        if( (nc >= 0) & (nc <= 9) ) {
            pfx[0] = nc + '0';
            strcpy(call,tmpcall);
            cat_call(call,"/",1);
            cat_call(call,pfx,1);
        }
        else if( (nc >= 10) & (nc <= 35) ) {
            pfx[0] = nc-10 + 'A';
            strcpy(call,tmpcall);
            cat_call(call,"/",1);
            cat_call(call,pfx,1);
        }
        else if( (nc >= 36) & (nc <= 125) ) {
            pfx[0]=(nc-26)/10 + '0';
            pfx[1]=(nc-26)%10 + '0';
            strcpy(call,tmpcall);
            cat_call(call,"/",1);
            cat_call(call,pfx,2);
        }
        else {
            return 0;
        }
    }
    return 1;
}
