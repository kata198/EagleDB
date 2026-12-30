/********************************************************************************
    Eagle/EagleDB/EagleSQL -- MultiHashMap.h

    Copyright (c) 2026 Timothy Savannah

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; version 2 of the License only.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program as LICENSE; if not, see <https://www.gnu.org/licenses/>

SPDX-License-Identifier: GPL-2.0-only

    MultiHashMap - A one-level hashed chainmap implementation, but instead of 1 hash it is an arbitrary list of hashes

        Use this for grouping/access against multiple keys.

        It loses a lot of the magic performance HashMap has, but is useful in certain scenarios.

**********************************************************************************/
#ifndef _MULTI_HASH_MAP_H
#define _MULTI_HASH_MAP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

#include "EagleTypes.h"

#include "EagleAlign.h"

#include "eagle_hash.h"

#include "EagleDump.h"

#include "HashMap.h"


struct _MultiHashItem_Struct;

struct _MultiHashItem_Struct
{
    size_t dataSize;

    struct _MultiHashItem_Struct *next;

    void *dataPtr;

    Multi64Hashes keyHashes[]; // Keep keyhashes between "next" and data, so they fit on related cache
};

typedef struct _MultiHashItem_Struct MultiHashItem;

MultiHashItem *multihash_item_create_with_hashes(void *dataPtr, Multi64Hashes *keyHashes, size_t numKeyHashes);

void multihash_item_destroy(MultiHashItem *hashItem);

typedef struct _MultiHashMap_Struct
{
    size_t numBuckets;
    size_t numKeyHashes;

    MultiHashItem **bucketTails;
    MultiHashItem *buckets[];
} MultiHashMap;

MultiHashMap *multihash_map_create(size_t numBuckets, size_t numKeyHashes);

void multihash_map_insert_item(MultiHashMap *hashMap, MultiHashItem *hashItem);

// destroy hashmap and all items within
void multihash_map_destroy(MultiHashMap *hashMap);

MultiHashItem *multihash_map_find_item_by_keyhashes(MultiHashMap *hashMap, Multi64Hashes *keyHashes);

void **multihash_map_get_all_pointers(MultiHashMap *hashMap, size_t *outNumItems);

#endif
// vim: set ts=4 st=4 sw=4 expandtab
