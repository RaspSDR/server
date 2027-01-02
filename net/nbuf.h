/*
--------------------------------------------------------------------------------
This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Library General Public
License as published by the Free Software Foundation; either
version 2 of the License, or (at your option) any later version.
This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Library General Public License for more details.
You should have received a copy of the GNU Library General Public
License along with this library; if not, write to the
Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
Boston, MA  02110-1301, USA.
--------------------------------------------------------------------------------
*/

// Copyright (c) 2016-2021 John Seamons, ZL4VO/KF6VO

#pragma once

#include "types.h"
#include "coroutines.h" // lock_t

//#define NBUF_DEBUG

struct web_connection;

typedef struct nbuf_st {
#ifdef NBUF_DEBUG
    u4_t magic;
#endif
    struct web_connection* mc;
    char* buf;
    u2_t len, ttl, id;
    bool done, expecting_done, dequeued, isFree;
#if NBUF_DEBUG
    u4_t magic_b;
#endif
    struct nbuf_st *next, *prev;
#if NBUF_DEBUG
    u4_t magic_e;
#endif
} nbuf_t;

typedef struct {
    struct web_connection* mc;
    lock_t lock;
#if NBUF_DEBUG
    u4_t magic_b;
#endif
    nbuf_t *q, *q_head;
#if NBUF_DEBUG
    u4_t magic_e;
#endif
    u2_t cnt, ttl;
    bool ovfl, dbug;
} ndesc_t;

void ndesc_init(ndesc_t* nd, struct web_connection* mc);
void ndesc_register(ndesc_t* nd);

void nbuf_init();
void nbuf_stat();
bool nbuf_allocq(ndesc_t* nd, char* s, int sl);
nbuf_t* nbuf_dequeue(ndesc_t* nd);
int nbuf_queued(ndesc_t* nd);
void nbuf_cleanup(ndesc_t* nd);
