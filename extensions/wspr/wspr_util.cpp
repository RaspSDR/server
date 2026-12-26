/*
 This file is part of program wsprd, a detector/demodulator/decoder
 for the Weak Signal Propagation Reporter (WSPR) mode.
 
 File name: wspr_util.c

 Copyright 2001-2015, Joe Taylor, K1JT
 
 Most of the code is based on work by Steven Franke, K9AN, which
 in turn was based on earlier work by K1JT.
 
 Copyright 2014-2015, Steven Franke, K9AN
 
 License: GNU GPL v3
 
 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.
 
 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.
 
 You should have received a copy of the GNU General Public License
 along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "types.h"
#include "mem.h"
#include "wspr.h"
#include "nhash.h"

#include <stdio.h>
#include <unistd.h>
#include <ctype.h>
#include <math.h>
#include <strings.h>
#include <sys/time.h>

void deinterleave(unsigned char *sym)
{
    unsigned char tmp[NSYM_162];
    unsigned char p, i, j;
    
    p = 0;
    i = 0;
    while (p < NSYM_162) {
        j = ((i * 0x80200802ULL) & 0x0884422110ULL) * 0x0101010101ULL >> 32;
        if (j < NSYM_162) {
            tmp[p] = sym[j];
            p = p+1;
        }
        i = i+1;
    }

    //real_printf("symbols: ");
    for (i = 0; i < NSYM_162; i++) {
        sym[i] = tmp[i];
        //real_printf("%02x ", sym[i]); fflush(stdout);
    }
    //real_printf("\n");
}

#define WSPR_HASH_ENTRY_SIZE 16

typedef struct {
	u2_t hash;
	union {
		char call[LEN_CALL];
		char pad[WSPR_HASH_ENTRY_SIZE - sizeof(u2_t)];
	};
} hashtab_t;

static hashtab_t *ht;
static int htsize;

static void hash_update(char *call)
{
	int i;
	u2_t hash = nhash(call, strlen(call), (uint32_t) 146);
	
	static bool hash_init;
	if (!hash_init) {
        assert(sizeof(hashtab_t) == WSPR_HASH_ENTRY_SIZE);
        assert(LEN_CALL <= (WSPR_HASH_ENTRY_SIZE - sizeof(u2_t)));
        htsize = 16;
        ht = (hashtab_t *) kiwi_icalloc("hash_update", htsize, sizeof(hashtab_t));
        assert(ht != NULL);
	    hash_init = true;
	}

	for (i=0; i < htsize; i++) {
		if (ht[i].call[0] == '\0') {
			wspr_gprintf("W-HASH %d 0x%04x upd new %s\n", i, hash, call);
			ht[i].hash = hash;
			strcpy(ht[i].call, call);
			break;
		}
		if (ht[i].hash == hash) {
			if (strcmp(ht[i].call, call) == 0) {
				wspr_gprintf("W-HASH %d 0x%04x upd hit %s\n", i, hash, call);
			} else {
				wspr_gprintf("W-HASH %d 0x%04x upd COLLISION %s %s\n", i, hash, ht[i].call, call);
				strcpy(ht[i].call, call);
			}
			break;
		}
	}
	
	if (i == htsize) {
		wspr_gprintf("W-HASH expand %d -> %d\n", htsize, htsize*2);
		htsize *= 2;
		SAN_ASSERT(htsize > 0, ht = (hashtab_t *) kiwi_irealloc("hash_update", ht, sizeof(hashtab_t) * htsize));
		memset(ht + htsize/2, 0, sizeof(hashtab_t) * htsize/2);
		wspr_gprintf("W-HASH %d 0x%04x exp new %s\n", htsize/2, hash, call);
		ht[htsize/2].hash = hash;
		strcpy(ht[htsize/2].call, call);
	}
}

static char *hash_lookup(int hash)
{
	int i;
	
	for (i=0; i < htsize; i++) {
		if (ht[i].call[0] == '\0')
			break;
		if (ht[i].hash == hash) {
			wspr_gprintf("W-HASH %d 0x%04x lookup %s\n", i, hash, ht[i].call);
			return ht[i].call;
		}
	}
	
	wspr_gprintf("W-HASH 0x%04x lookup FAIL\n", hash);
	return NULL;
}

int unpk_(u1_t *decdata, char *call_loc_pow, char *callsign, char *grid, int *dBm)
{
	int rtn = 0;
    u4_t call_28b, grid_pwr_22b, grid_15b, pwr_7b;
    int n3, ndbm, nadd;
    
    memset(call_loc_pow, 0, LEN_C_L_P);

    unpack50(decdata, &call_28b, &grid_pwr_22b, &grid_15b, &pwr_7b);
    if (!unpackcall(call_28b, callsign)) return -1;
    if (!unpackgrid(grid_15b, grid)) return -2;

	// ntype -64..63, but this is NOT twos complement (just biasing)
    int ntype = pwr_7b - 64;

    /*
     Based on the value of ntype, decide whether this is a Type 1, 2, or 3 message.
     
     * Type 1: 6 digit call, grid, power - ntype is positive and is a member
     of the set {0,3,7,10,13,17,20...60}
     
     * Type 2: extended callsign, power - ntype is positive but not
     a member of the set of allowed powers
     
     * Type 3: hash, 6 digit grid, power - ntype is negative.
     */

    if ((ntype >= 0) && (ntype <= 62)) {
        int nu = ntype%10;
        if (nu == 0 || nu == 3 || nu == 7) {
            *dBm = ndbm = ntype;
        	kiwi_snprintf_ptr(call_loc_pow, LEN_C_L_P, "%s %s %2d", callsign, grid, ndbm);
			hash_update(callsign);
            rtn = 1;
        } else {
            nadd = nu;
            if( nu > 3 ) nadd=nu-3;
            if( nu > 7 ) nadd=nu-7;
            // Nggggggg gggggggg
            n3 = grid_15b + 32768*(nadd-1);		// 32768 = 0x8000, (nadd-1) = 0..2
            if (!unpackpfx(n3, callsign)) return -3;
            
            grid[0] = '\0';		// no grid info for TYPE2

            *dBm = ndbm = ntype-nadd;
        	kiwi_snprintf_ptr(call_loc_pow, LEN_C_L_P, "%s no_grid %2d", callsign, ndbm);

            int nu = ndbm%10;
            if (nu == 0 || nu == 3 || nu == 7 || nu == 10) { // make sure power is OK
				hash_update(callsign);
            } else return -4;
            rtn = 2;
        }
    } else

    if (ntype < 0) {
        *dBm = ndbm = -(ntype+1);

        memset(grid, 0, LEN_GRID);
        // this because the grid6 L1L2N1N2L3L4 was packed as L2N1N2L3L4L1 to be
        // compatible with the AANLLL required by pack_call() / unpackcall()
        kiwi_snprintf_ptr(grid, LEN_GRID, "%c%.5s", callsign[5], callsign);

        int nu = ndbm%10;
        if ((nu != 0 && nu != 3 && nu != 7 && nu != 10) ||
            !isalpha(grid[0]) || !isalpha(grid[1]) ||
            !isdigit(grid[2]) || !isdigit(grid[3])) {
               // not testing 4'th and 5'th chars because of this case: <PA0SKT/2> JO33 40
               // grid is only 4 chars even though this is a hashed callsign...
               //         isalpha(grid[4]) && isalpha(grid[5]) ) ) {
        	return -5;
        }
        
        // get hashed callsign
        // wspr_t:callsign shouldn't contain HTML-confusing angle brackets
        char *callp = hash_lookup((grid_pwr_22b-ntype-64) / 128);
        kiwi_snprintf_ptr(callsign, LEN_CALL, "%s", callp? callp : "...");
        kiwi_snprintf_ptr(call_loc_pow, LEN_C_L_P, "<%s> %s %2d", callsign, grid, ndbm);
        
        // I don't know what to do with these... They show up as "A000AA" grids.
        if (ntype == -64) return -6;
        rtn = 3;
    } else {
    	return -7;
    }
    return rtn;
}

int snr_comp(const void *elem1, const void *elem2)
{
	const wspr_pk_t *e1 = (const wspr_pk_t*) elem1, *e2 = (const wspr_pk_t*) elem2;
	int r = (e1->snr0 < e2->snr0)? 1 : ((e1->snr0 > e2->snr0)? -1:0);	// NB: comparison reversed to sort in descending order
	return r;
}

int freq_comp(const void *elem1, const void *elem2)
{
	const wspr_pk_t *e1 = (const wspr_pk_t*) elem1, *e2 = (const wspr_pk_t*) elem2;
	int r = (e1->freq0 < e2->freq0)? -1 : ((e1->freq0 > e2->freq0)? 1:0);
	return r;
}

void set_reporter_grid(char *grid)
{
	grid_to_latLon(grid, &wspr_c.r_loc);
	if (wspr_c.r_loc.lat != 999.0)
		latLon_deg_to_rad(wspr_c.r_loc);
}
