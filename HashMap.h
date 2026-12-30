/********************************************************************************
    Eagle/EagleDB/EagleSQL -- HashMap.h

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

    HashMap - The original King. The first commit of EagleDB was this file.

        It's not actually a "HashMap" in the conventional sense... it's more what I call
        a one-level keyed chainmap. It stores a complex data type void * of variable size directly within itself.

        The design may look really bad to you, but believe me, I spent more time on this file than
        nearly anything else in this project. This is the result of pure performance analysis on what the CPU actually likes and what it can predict.

        This used to be used by a lot of things, but I split ChainMap for indexes because HashMap does run into some cache-trashing issues for really large datasets full of common values.
        ChainMap fixes that issue, but it is slower even when doing 1000x operations, just because it's not designed for complete out-of-order access like this hashmap.

        Everything in this hashmap is done in stages of accumulation and then use, and everything runs in L1.

        It is used as the primary Record storage. The live EagleTableRecord pointers live within a HashMap.

        It is also used by some calculations, but many have been replaced because of cache-thrashing when there are a ton of items with the same key (such as when this used to serve as the Bytes index).

        For everything else, it's A#1 in performance. 

**********************************************************************************/
#ifndef _HASH_MAP_H
#define _HASH_MAP_H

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


inline __attribute__((always_inline)) size_t hash_to_bucket_idx(size_t numBuckets, uint64_t hashValue)
{
    // Force power of two bucket sizes so we can use a mask here instead of mod
    return hashValue & (numBuckets-1);
}
/*
typedef struct
{
    size_t dataSize;
    void *data;
} FieldData;
*/

// Typedef for now

struct _HashItem_Struct;

struct _HashItem_Struct
{
    size_t dataSize;

    struct _HashItem_Struct *next;
    Multi64Hashes keyHashes; // Keep keyhashes between "next" and data, so they fit on related cache
    unsigned char data[];
};

typedef struct _HashItem_Struct HashItem;

#define HASHITEM_DATA_OFFSET    (offsetof(HashItem, data))


HashItem *hashitem_create(sized_ptr_t dataPtr);
HashItem *hashitem_create_with_hashes(sized_ptr_t dataPtr, const Multi64Hashes keyHashes);

void hashitem_destroy(HashItem *hashItem);

EagleDumpItem *hashitem_dump(HashItem *hashItem);
HashItem *hashitem_load(EagleDumpItem *dumpItem);

void calculate_multi_hashes(sized_ptr_t dataPtr, Multi64Hashes *out);
bool multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems);
size_t find_multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems, bool *outFoundIt);

void hashitem_calculate_hashes(HashItem *hashItem);
bool hashitem_is_same_hash(const HashItem *hashItem, const Multi64Hashes otherHash);

typedef struct _HashMap_Struct
{
    size_t numBuckets;

    pthread_mutex_t *mutex;

    HashItem **bucketTails;
    HashItem *buckets[];
} HashMap;

HashMap *hashmap_create(size_t numBuckets);

// destroy hashmap and all items within
void hashmap_destroy(HashMap *hashMap);
void hashmap_destroy_from_ptr(void *hashMapPtr);

// destroy only the hashmap container itself, leave items alone.
void hashmap_destroy_container_only(HashMap *hashMap);

EagleDumpItem *hashmap_dump(HashMap *hashMap);
HashMap *hashmap_load(EagleDumpItem *dumpItem, size_t numBuckets);

HashMap *hashmap_copy_and_expand_buckets(HashMap *oldHashMap, size_t newNumBuckets);

HashItem* hashmap_insert(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr);

void hashmap_insert_item(HashMap *hashMap, HashItem *thisItem);
void hashmap_insert_item_nolock(HashMap *hashMap, HashItem *thisItem);

HashItem *hashmap_find_item(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr);
HashItem *hashmap_find_item_by_key(HashMap *hashMap, sized_ptr_t keyPtr);
HashItem *hashmap_find_item_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes);
HashItem *hashmap_find_item_by_value(HashMap *hashMap, sized_ptr_t dataPtr);
HashItem *hashmap_find_item_by_fast_hash(HashMap *hashMap, uint64_t fastHashValue);

void *hashmap_find_value_by_fast_hash(HashMap *hashMap, uint64_t fastHashValue);
void *hashmap_find_value_by_key(HashMap *hashMap, sized_ptr_t keyPtr);

HashItem **hashmap_find_items(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr, size_t *outNumFindItems);
HashItem **hashmap_find_items_by_value(HashMap *hashMap, sized_ptr_t dataPtr, size_t *outNumFindItems);
HashItem **hashmap_find_items_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFindItems);

void **hashmap_find_values_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues);
void **hashmap_find_values_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues);
void **hashmap_find_derefed_values_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues);
void **hashmap_find_derefed_values_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues);

HashItem **hashmap_get_all_items(HashMap *hashMap, size_t *outNumItems);

void **hashmap_get_all_values(HashMap *hashMap, size_t *outNumItems);
void *hashmap_get_all_derefed_values(HashMap *hashMap, size_t *outNumItems);

Multi64Hashes **hashmap_get_all_keyhashes(HashMap *hashMap, size_t *outNumKeyHashes);
uint64_t *hashmap_get_all_fasthashes(HashMap *hashMap, size_t *outNumFastHashes);


// Returns the old item for late free
HashItem *hashmap_swap_item_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, HashItem *newItem);
HashItem *hashmap_swap_item_by_fasthash(HashMap *hashMap, uint64_t fastHashValue, HashItem *newItem);
bool hashmap_swap_item_by_olditem(HashMap *hashMap, HashItem *oldItem, HashItem *newItem);

HashItem* hashmap_remove_by_hashes_and_value(HashMap *hashMap, Multi64Hashes keyHashes, bytes_t *value);
HashItem* hashmap_remove_by_fasthash(HashMap *hashMap, uint64_t fastHash);
HashItem** hashmap_remove_by_many_hashes_and_uint64_values(HashMap *hashMap, size_t bucketIdx, Multi64Hashes *keyHashes, size_t numKeyHashes, uint64_t_list uint64Values, size_t *outNumFoundChains);
HashItem* hashmap_remove(HashMap *hashMap, sized_ptr_t keyPtr, bytes_t *value);

uint64_t fnv1a_64(const void *data, size_t length);

#define FAST_HASH_FUNC fnv1a_64
//#define FAST_HASH_FUNC(_data, _length) (fnv1a_64((_data), (_length)))

uint64_t fnv1a_64_sptr(sized_ptr_t dataPtr);
#define FAST_HASH_FUNC_SPTR         fnv1a_64_sptr
//#define FAST_HASH_FUNC_SPTR(_sptr) (fnv1a_64_sptr((_sptr)) )


///////////////// SPLIT BUCKETS /////////////////
#define HASHMAP_MULTI64_DEFAULT_MAX_IN_BUCKET 16
#define HASHMAP_MULTI64_SPLITHASHES_DEFAULT_MAX_BUCKETS   4

typedef struct
{
    size_t bucketIdx;

    size_t        numHashes;
    size_t        maxHashes;
    Multi64Hashes *hashes;

} Multi64Hashes_ByBucket;


typedef struct
{
    size_t                   numSplitBuckets;

    Multi64Hashes_ByBucket * byBuckets;

} Multi64Hashes_SplitBuckets;


Multi64Hashes_SplitBuckets *       hashmap_splitbuckets_create( HashMap *hashMap, Multi64Hashes *allKeyHashes, size_t numKeyHashes);
void                               hashmap_splitbuckets_destroy( Multi64Hashes_SplitBuckets *splitBuckets );

void **               hashmap_splitbuckets_find_derefed_values_by_keyhashes(HashMap *hashMap, Multi64Hashes_SplitBuckets *splitBuckets, size_t *outNumFoundValues);


int cmp_uint64_t (const void *p1, const void *p2 );


#endif


// vim: set ts=4 st=4 sw=4 expandtab
