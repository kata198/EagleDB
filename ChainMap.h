/********************************************************************************
    Eagle/EagleDB/EagleSQL -- ChainMap.h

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

    ChainMap - An implementation of a two-level ChainMap where each bucket contains
                a list of HEAD nodes matching a given hash.

                Every member of the chain shares the same value/hash, so everything
                  is naturally grouped by value.

                This is heavier than the HashMap chainmap in all the fast cases and does not perform
                out of order nearly as well, but generally does a lot less work in
                the process, so results are better for some work types.

                Used for bytes indexes and various calculations throughout the db

**********************************************************************************/
#ifndef _CHAIN_MAP_H
#define _CHAIN_MAP_H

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

struct _ChainMap_ChainStart;

typedef struct _ChainMap_ChainStart
{

    struct _ChainMap_ChainStart *next;

    Multi64Hashes keyHashes;
    HashItem *head;
    HashItem *tail;

    size_t   numItemsInChain;

} ChainMap_ChainStart;

typedef struct _ChainMap_Struct
{
    size_t numBuckets;

    pthread_mutex_t *mutex;

    size_t totalNumItems;

    ChainMap_ChainStart *buckets[];
} ChainMap;

ChainMap *chainmap_create(size_t numBuckets);

// destroy hashmap and all items within
void chainmap_destroy(ChainMap *hashMap);
void chainmap_destroy_from_ptr(void *hashMapPtr);

// destroy only the hashmap container itself, leave items alone.
void chainmap_destroy_container_only(ChainMap *hashMap);

EagleDumpItem *chainmap_dump(ChainMap *hashMap);
ChainMap *chainmap_load(EagleDumpItem *dumpItem, size_t numBuckets);

ChainMap *chainmap_copy_and_expand_buckets(ChainMap *oldChainMap, size_t newNumBuckets);

HashItem* chainmap_insert(ChainMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr);

void chainmap_insert_item(ChainMap *hashMap, HashItem *thisItem);
void chainmap_insert_item_nolock(ChainMap *hashMap, HashItem *thisItem);

HashItem *chainmap_find_item(ChainMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr);
HashItem *chainmap_find_item_by_key(ChainMap *hashMap, sized_ptr_t keyPtr);
HashItem *chainmap_find_item_by_keyhashes(ChainMap *hashMap, Multi64Hashes keyHashes);
HashItem *chainmap_find_item_by_value(ChainMap *hashMap, sized_ptr_t dataPtr);
HashItem *chainmap_find_item_by_fast_hash(ChainMap *hashMap, uint64_t fastHashValue);

void *chainmap_find_value_by_fast_hash(ChainMap *hashMap, uint64_t fastHashValue);
void *chainmap_find_value_by_key(ChainMap *hashMap, sized_ptr_t keyPtr);

HashItem **chainmap_find_items(ChainMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr, size_t *outNumFindItems);
HashItem **chainmap_find_items_by_value(ChainMap *hashMap, sized_ptr_t dataPtr, size_t *outNumFindItems);
HashItem **chainmap_find_items_by_key(ChainMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFindItems);

void **chainmap_find_values_by_key(ChainMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues);
void **chainmap_find_values_by_keyhashes(ChainMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues);
void **chainmap_find_derefed_values_by_key(ChainMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues);
void **chainmap_find_derefed_values_by_keyhashes(ChainMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues);

HashItem **chainmap_get_all_items(ChainMap *hashMap, size_t *outNumItems);

void **chainmap_get_all_values(ChainMap *hashMap, size_t *outNumItems);
void *chainmap_get_all_derefed_values(ChainMap *hashMap, size_t *outNumItems);

Multi64Hashes **chainmap_get_all_keyhashes(ChainMap *hashMap, size_t *outNumKeyHashes);
uint64_t *chainmap_get_all_fasthashes(ChainMap *hashMap, size_t *outNumFastHashes);


// Returns the old item for late free
HashItem *chainmap_swap_item_by_keyhashes(ChainMap *hashMap, Multi64Hashes keyHashes, HashItem *newItem);
HashItem *chainmap_swap_item_by_fasthash(ChainMap *hashMap, uint64_t fastHashValue, HashItem *newItem);

HashItem* chainmap_remove_by_hashes_and_uint_value(ChainMap *hashMap, Multi64Hashes keyHashes, uint64_t dataValue);
HashItem* chainmap_remove_by_fasthash(ChainMap *hashMap, uint64_t fastHash);
HashItem** chainmap_remove_by_many_hashes_and_uint64_values(ChainMap *hashMap, size_t bucketIdx, Multi64Hashes *keyHashes, size_t numKeyHashes, uint64_t_list uint64Values, size_t *outNumFoundChains, size_t **outItemsPerChain);
HashItem* chainmap_remove(ChainMap *hashMap, sized_ptr_t keyPtr, bytes_t *value);

// TODO: Remove this splitbuckets junk, do it better.
// splitbuckets types come from HashMap.h
Multi64Hashes_SplitBuckets *       chainmap_splitbuckets_create( ChainMap *hashMap, Multi64Hashes *allKeyHashes, size_t numKeyHashes);
void                               chainmap_splitbuckets_destroy( Multi64Hashes_SplitBuckets *splitBuckets );

void **               chainmap_splitbuckets_find_derefed_values_by_keyhashes(ChainMap *hashMap, Multi64Hashes_SplitBuckets *splitBuckets, size_t *outNumFoundValues);

#endif


// vim: set ts=4 st=4 sw=4 expandtab
